#include "cdv_avi_writer.h"
#include "cdv_ring.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CDV_AVI_DEFAULT_RIFF_MAX (1000ULL * 1024ULL * 1024ULL)
#define CDV_AVI_MAX_SUPER_ENTRIES 256u
#define CDV_AVI_IO_BUF_SIZE (4u * 1024u * 1024u)

typedef struct {
    uint64_t qwOffset;
    uint32_t dwSize;
    uint32_t dwDuration;
} avi_super_entry_t;

typedef struct {
    uint32_t dwOffset; /* relative to qwBaseOffset, points to payload */
    uint32_t dwSize;
} avi_std_entry_t;

typedef struct {
    char     ckid[4];
    uint32_t dwFlags;
    uint32_t dwChunkOffset; /* relative to 'movi' fourcc, points to chunk header */
    uint32_t dwChunkLength;
} avi_idx1_entry_t;

typedef struct {
    avi_std_entry_t *items;
    size_t           count;
    size_t           cap;
    uint32_t         duration;
} std_vec_t;

typedef struct {
    avi_idx1_entry_t *items;
    size_t            count;
    size_t            cap;
} idx1_vec_t;

struct cdv_avi_writer {
    FILE             *fp;
    char             *io_buf;
    cdv_avi_type_t    type;
    bool              is_pal;
    bool              is_16_9;
    bool              qt_compat;
    uint32_t          width;
    uint32_t          height;
    uint32_t          dv_frame_size;
    uint32_t          sample_rate;
    uint32_t          vaux_src_raw;
    uint32_t          vaux_ctl_raw;
    uint32_t          aaux_src_raw;
    uint32_t          aaux_ctl_raw;

    uint64_t          riff_max_bytes;
    uint64_t          total_frames;
    uint64_t          total_audio_samples;
    uint64_t          riff0_frames;
    uint32_t          riff_index;

    /* File positions to patch in hdrl */
    off_t             riff_hdr_pos;
    off_t             avih_pos;
    off_t             strh0_pos;
    off_t             indx0_pos;
    off_t             strh1_pos;
    off_t             indx1_pos;
    off_t             dmlh_pos;
    off_t             movi_list_pos;
    off_t             movi_fourcc_pos;

    /* Current segment state */
    uint32_t          seg_frames;
    std_vec_t         seg_vid_idx;
    std_vec_t         seg_aud_idx;
    idx1_vec_t        riff0_idx1;

    avi_super_entry_t super0[CDV_AVI_MAX_SUPER_ENTRIES];
    avi_super_entry_t super1[CDV_AVI_MAX_SUPER_ENTRIES];
    uint32_t          super_count;
};

static void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put_le64(uint8_t *p, uint64_t v) {
    put_le32(p, (uint32_t)(v & 0xFFFFFFFFu));
    put_le32(p + 4, (uint32_t)((v >> 32) & 0xFFFFFFFFu));
}

static int write_bytes(FILE *fp, const void *data, size_t len) {
    if (len == 0u) {
        return 0;
    }
    return (fwrite(data, 1u, len, fp) == len) ? 0 : -1;
}

static int write_fourcc(FILE *fp, const char *cc) {
    return write_bytes(fp, cc, 4u);
}

static int write_u32(FILE *fp, uint32_t v) {
    uint8_t b[4];
    put_le32(b, v);
    return write_bytes(fp, b, 4u);
}

static int patch_u32_at(FILE *fp, off_t pos, uint32_t v) {
    off_t saved = ftello(fp);
    if (saved < 0 || fseeko(fp, pos, SEEK_SET) != 0) {
        return -1;
    }
    int rc = write_u32(fp, v);
    if (fseeko(fp, saved, SEEK_SET) != 0) {
        return -1;
    }
    return rc;
}

static int push_std_entry(std_vec_t *v, uint32_t offset, uint32_t size, uint32_t dur) {
    if (v->count == v->cap) {
        size_t new_cap = (v->cap == 0u) ? 4096u : v->cap * 2u;
        avi_std_entry_t *np = (avi_std_entry_t *)realloc(v->items, new_cap * sizeof(*np));
        if (!np) {
            return -1;
        }
        v->items = np;
        v->cap = new_cap;
    }
    v->items[v->count].dwOffset = offset;
    v->items[v->count].dwSize = size;
    v->count++;
    v->duration += dur;
    return 0;
}

static int push_idx1_entry(idx1_vec_t *v, const char *ckid, uint32_t off, uint32_t len) {
    if (v->count == v->cap) {
        size_t new_cap = (v->cap == 0u) ? 4096u : v->cap * 2u;
        avi_idx1_entry_t *np = (avi_idx1_entry_t *)realloc(v->items, new_cap * sizeof(*np));
        if (!np) {
            return -1;
        }
        v->items = np;
        v->cap = new_cap;
    }
    memcpy(v->items[v->count].ckid, ckid, 4u);
    v->items[v->count].dwFlags = 0x10u; /* AVIIF_KEYFRAME */
    v->items[v->count].dwChunkOffset = off;
    v->items[v->count].dwChunkLength = len;
    v->count++;
    return 0;
}

static void build_avih(const cdv_avi_writer_t *w, uint8_t buf[56]) {
    memset(buf, 0, 56u);
    uint32_t us_per_frame = w->is_pal ? 40000u : 33367u;
    uint32_t max_bps = (w->is_pal ? 25u : 30u) * w->dv_frame_size +
                       ((w->type == CDV_AVI_TYPE2) ? w->sample_rate * 4u : 0u);
    uint32_t streams = (w->type == CDV_AVI_TYPE2) ? 2u : 1u;

    put_le32(&buf[0], us_per_frame);
    put_le32(&buf[4], max_bps);
    put_le32(&buf[8], 0u);
    put_le32(&buf[12], 0x00000910u); /* AVIF_HASINDEX | AVIF_ISINTERLEAVED | AVIF_TRUSTCKTYPE */
    put_le32(&buf[16], (uint32_t)w->riff0_frames);
    put_le32(&buf[20], 0u);
    put_le32(&buf[24], streams);
    put_le32(&buf[28], w->dv_frame_size);
    put_le32(&buf[32], w->width);
    put_le32(&buf[36], w->height);
}

static const char *video_fourcc(const cdv_avi_writer_t *w) {
    if (!w->qt_compat) {
        return "dvsd";
    }
    return w->is_pal ? "dvcp" : "dvc ";
}

static void build_strh_video(const cdv_avi_writer_t *w, uint8_t buf[56]) {
    memset(buf, 0, 56u);
    memcpy(&buf[0], (w->type == CDV_AVI_TYPE2) ? "vids" : "ivas", 4u);
    memcpy(&buf[4], video_fourcc(w), 4u);
    put_le32(&buf[20], w->is_pal ? 1u : 1001u);  /* dwScale */
    put_le32(&buf[24], w->is_pal ? 25u : 30000u); /* dwRate */
    put_le32(&buf[32], (uint32_t)w->total_frames);
    put_le32(&buf[36], w->dv_frame_size);
    put_le32(&buf[40], 0xFFFFFFFFu); /* dwQuality */
    put_le32(&buf[44], 0u);          /* dwSampleSize */
    put_le16(&buf[52], (uint16_t)w->width);
    put_le16(&buf[54], (uint16_t)w->height);
}

static void build_strf_video_type2(const cdv_avi_writer_t *w, uint8_t buf[40]) {
    memset(buf, 0, 40u);
    put_le32(&buf[0], 40u);
    put_le32(&buf[4], w->width);
    put_le32(&buf[8], w->height);
    put_le16(&buf[12], 1u);
    put_le16(&buf[14], 24u);
    memcpy(&buf[16], video_fourcc(w), 4u);
    put_le32(&buf[20], w->dv_frame_size);
}

static void build_strf_dvinfo(const cdv_avi_writer_t *w, uint8_t buf[32]) {
    memset(buf, 0, 32u);
    put_le32(&buf[0], w->aaux_src_raw);
    put_le32(&buf[4], w->aaux_ctl_raw);
    put_le32(&buf[16], w->vaux_src_raw);
    put_le32(&buf[20], w->vaux_ctl_raw);
}

static void build_vprp(const cdv_avi_writer_t *w, uint8_t buf[68]) {
    memset(buf, 0, 68u);
    uint32_t aspect = w->is_16_9 ? ((16u << 16) | 9u) : ((4u << 16) | 3u);
    put_le32(&buf[8], w->is_pal ? 25u : 30u); /* dwVerticalRefreshRate */
    put_le32(&buf[12], w->width);
    put_le32(&buf[16], w->height);
    put_le32(&buf[20], aspect);               /* dwFrameAspectRatio */
    put_le32(&buf[24], w->width);
    put_le32(&buf[28], w->height);
    put_le32(&buf[32], 1u);                   /* nbFieldPerFrame */
    /* VIDEO_FIELD_DESC[0]: CompressedBMHeight, CompressedBMWidth, ValidBMHeight, ValidBMWidth */
    put_le32(&buf[36], w->height);
    put_le32(&buf[40], w->width);
    put_le32(&buf[44], w->height);
    put_le32(&buf[48], w->width);
}

static void build_strh_audio(const cdv_avi_writer_t *w, uint8_t buf[56]) {
    memset(buf, 0, 56u);
    memcpy(&buf[0], "auds", 4u);
    put_le32(&buf[20], 1u);             /* dwScale */
    put_le32(&buf[24], w->sample_rate); /* dwRate */
    put_le32(&buf[32], (uint32_t)w->total_audio_samples);
    put_le32(&buf[36], w->sample_rate * 4u);
    put_le32(&buf[40], 0xFFFFFFFFu);
    put_le32(&buf[44], 4u);             /* dwSampleSize = 4 bytes/sample frame */
}

static void build_strf_audio(const cdv_avi_writer_t *w, uint8_t buf[16]) {
    memset(buf, 0, 16u);
    put_le16(&buf[0], 1u);                  /* WAVE_FORMAT_PCM */
    put_le16(&buf[2], 2u);                  /* nChannels */
    put_le32(&buf[4], w->sample_rate);      /* nSamplesPerSec */
    put_le32(&buf[8], w->sample_rate * 4u); /* nAvgBytesPerSec */
    put_le16(&buf[12], 4u);                 /* nBlockAlign */
    put_le16(&buf[14], 16u);                /* wBitsPerSample */
}

static int write_super_index_placeholder(FILE *fp, const char *chunk_id, off_t *out_pos) {
    if (write_fourcc(fp, "indx") != 0) {
        return -1;
    }
    uint32_t payload_size = 24u + CDV_AVI_MAX_SUPER_ENTRIES * 16u;
    if (write_u32(fp, payload_size) != 0) {
        return -1;
    }
    *out_pos = ftello(fp);

    uint8_t hdr[24];
    memset(hdr, 0, sizeof(hdr));
    put_le16(&hdr[0], 4u); /* wLongsPerEntry */
    hdr[2] = 0u;           /* bIndexSubType */
    hdr[3] = 0u;           /* bIndexType = AVI_INDEX_OF_INDEXES */
    put_le32(&hdr[4], 0u); /* nEntriesInUse */
    memcpy(&hdr[8], chunk_id, 4u);
    if (write_bytes(fp, hdr, sizeof(hdr)) != 0) {
        return -1;
    }

    uint8_t zeros[CDV_AVI_MAX_SUPER_ENTRIES * 16u];
    memset(zeros, 0, sizeof(zeros));
    return write_bytes(fp, zeros, sizeof(zeros));
}

static int patch_super_index(FILE *fp,
                             off_t payload_pos,
                             const char *chunk_id,
                             const avi_super_entry_t *entries,
                             uint32_t count) {
    off_t saved = ftello(fp);
    if (saved < 0 || fseeko(fp, payload_pos, SEEK_SET) != 0) {
        return -1;
    }

    uint8_t hdr[24];
    memset(hdr, 0, sizeof(hdr));
    put_le16(&hdr[0], 4u);
    hdr[2] = 0u;
    hdr[3] = 0u;
    put_le32(&hdr[4], count);
    memcpy(&hdr[8], chunk_id, 4u);
    if (write_bytes(fp, hdr, sizeof(hdr)) != 0) {
        return -1;
    }

    for (uint32_t i = 0u; i < count; i++) {
        uint8_t e[16];
        put_le64(&e[0], entries[i].qwOffset);
        put_le32(&e[8], entries[i].dwSize);
        put_le32(&e[12], entries[i].dwDuration);
        if (write_bytes(fp, e, sizeof(e)) != 0) {
            return -1;
        }
    }

    return (fseeko(fp, saved, SEEK_SET) == 0) ? 0 : -1;
}

static int write_std_index_chunk(FILE *fp,
                                 const char *ix_id,
                                 const char *ck_id,
                                 uint64_t base_offset,
                                 const std_vec_t *vec,
                                 avi_super_entry_t *out_super) {
    off_t chunk_pos = ftello(fp);
    if (chunk_pos < 0) {
        return -1;
    }
    uint32_t payload_size = 24u + (uint32_t)vec->count * 8u;
    if (write_fourcc(fp, ix_id) != 0 || write_u32(fp, payload_size) != 0) {
        return -1;
    }

    uint8_t hdr[24];
    memset(hdr, 0, sizeof(hdr));
    put_le16(&hdr[0], 2u); /* wLongsPerEntry */
    hdr[2] = 0u;           /* bIndexSubType */
    hdr[3] = 1u;           /* bIndexType = AVI_INDEX_OF_CHUNKS */
    put_le32(&hdr[4], (uint32_t)vec->count);
    memcpy(&hdr[8], ck_id, 4u);
    put_le64(&hdr[12], base_offset);
    if (write_bytes(fp, hdr, sizeof(hdr)) != 0) {
        return -1;
    }

    for (size_t i = 0u; i < vec->count; i++) {
        uint8_t e[8];
        put_le32(&e[0], vec->items[i].dwOffset);
        put_le32(&e[4], vec->items[i].dwSize);
        if (write_bytes(fp, e, sizeof(e)) != 0) {
            return -1;
        }
    }

    out_super->qwOffset = (uint64_t)chunk_pos;
    out_super->dwSize = 8u + payload_size;
    out_super->dwDuration = vec->duration;
    return 0;
}

static int start_avix_segment(cdv_avi_writer_t *w) {
    w->riff_hdr_pos = ftello(w->fp);
    if (w->riff_hdr_pos < 0) {
        return -1;
    }
    if (write_fourcc(w->fp, "RIFF") != 0 ||
        write_u32(w->fp, 0u) != 0 ||
        write_fourcc(w->fp, "AVIX") != 0) {
        return -1;
    }

    w->movi_list_pos = ftello(w->fp);
    if (write_fourcc(w->fp, "LIST") != 0 ||
        write_u32(w->fp, 0u) != 0) {
        return -1;
    }
    w->movi_fourcc_pos = ftello(w->fp);
    if (write_fourcc(w->fp, "movi") != 0) {
        return -1;
    }

    w->seg_frames = 0u;
    w->seg_vid_idx.count = 0u;
    w->seg_vid_idx.duration = 0u;
    w->seg_aud_idx.count = 0u;
    w->seg_aud_idx.duration = 0u;
    return 0;
}

static int finalize_current_segment(cdv_avi_writer_t *w) {
    if (w->seg_vid_idx.count > 0u && w->super_count < CDV_AVI_MAX_SUPER_ENTRIES) {
        if (write_std_index_chunk(w->fp,
                                  "ix00",
                                  "00dc",
                                  (uint64_t)w->movi_fourcc_pos,
                                  &w->seg_vid_idx,
                                  &w->super0[w->super_count]) != 0) {
            return -1;
        }
        if (w->type == CDV_AVI_TYPE2 && w->seg_aud_idx.count > 0u) {
            if (write_std_index_chunk(w->fp,
                                      "ix01",
                                      "01wb",
                                      (uint64_t)w->movi_fourcc_pos,
                                      &w->seg_aud_idx,
                                      &w->super1[w->super_count]) != 0) {
                return -1;
            }
        }
        w->super_count++;
    }

    off_t movi_end = ftello(w->fp);
    if (movi_end < 0) {
        return -1;
    }
    uint32_t movi_size = (uint32_t)(movi_end - w->movi_fourcc_pos);
    if (patch_u32_at(w->fp, w->movi_list_pos + 4, movi_size) != 0) {
        return -1;
    }

    if (w->riff_index == 0u) {
        uint32_t idx1_size = (uint32_t)w->riff0_idx1.count * 16u;
        if (write_fourcc(w->fp, "idx1") != 0 || write_u32(w->fp, idx1_size) != 0) {
            return -1;
        }
        for (size_t i = 0u; i < w->riff0_idx1.count; i++) {
            uint8_t e[16];
            memcpy(&e[0], w->riff0_idx1.items[i].ckid, 4u);
            put_le32(&e[4], w->riff0_idx1.items[i].dwFlags);
            put_le32(&e[8], w->riff0_idx1.items[i].dwChunkOffset);
            put_le32(&e[12], w->riff0_idx1.items[i].dwChunkLength);
            if (write_bytes(w->fp, e, sizeof(e)) != 0) {
                return -1;
            }
        }
    }

    off_t riff_end = ftello(w->fp);
    if (riff_end < 0) {
        return -1;
    }
    uint32_t riff_size = (uint32_t)(riff_end - (w->riff_hdr_pos + 8));
    if (patch_u32_at(w->fp, w->riff_hdr_pos + 4, riff_size) != 0) {
        return -1;
    }

    w->riff_index++;
    return 0;
}

cdv_avi_writer_t *cdv_avi_open(const char *path,
                               cdv_avi_type_t type,
                               const cdv_dv_frame_info_t *first_frame,
                               uint64_t riff_max_bytes) {
    return cdv_avi_open_ex(path, type, first_frame, riff_max_bytes, false);
}

cdv_avi_writer_t *cdv_avi_open_ex(const char *path,
                                  cdv_avi_type_t type,
                                  const cdv_dv_frame_info_t *first_frame,
                                  uint64_t riff_max_bytes,
                                  bool qt_compat) {
    if (!path || !first_frame ||
        (first_frame->standard != CDV_STD_PAL && first_frame->standard != CDV_STD_NTSC)) {
        return NULL;
    }
    if (type != CDV_AVI_TYPE1 && type != CDV_AVI_TYPE2) {
        type = CDV_AVI_TYPE2;
    }

    cdv_avi_writer_t *w = (cdv_avi_writer_t *)calloc(1u, sizeof(*w));
    if (!w) {
        return NULL;
    }
    w->fp = fopen(path, "wb");
    if (!w->fp) {
        free(w);
        return NULL;
    }
    w->io_buf = (char *)malloc(CDV_AVI_IO_BUF_SIZE);
    if (w->io_buf) {
        setvbuf(w->fp, w->io_buf, _IOFBF, CDV_AVI_IO_BUF_SIZE);
    }

    w->type = type;
    w->is_pal = (first_frame->standard == CDV_STD_PAL);
    w->is_16_9 = (first_frame->aspect == CDV_ASPECT_16_9);
    w->qt_compat = qt_compat;
    w->width = 720u;
    w->height = w->is_pal ? 576u : 480u;
    w->dv_frame_size = w->is_pal ? CDV_DV_FRAME_PAL : CDV_DV_FRAME_NTSC;
    w->sample_rate = (first_frame->audio.sample_rate != 0u) ? first_frame->audio.sample_rate : 48000u;
    w->vaux_src_raw = first_frame->vaux_src_raw;
    w->vaux_ctl_raw = first_frame->vaux_ctl_raw;
    w->aaux_src_raw = first_frame->audio.aaux_src_raw;
    w->aaux_ctl_raw = first_frame->audio.aaux_ctl_raw;
    w->riff_max_bytes = (riff_max_bytes != 0u) ? riff_max_bytes : CDV_AVI_DEFAULT_RIFF_MAX;

    /* RIFF AVI  header */
    w->riff_hdr_pos = ftello(w->fp);
    if (write_fourcc(w->fp, "RIFF") != 0 ||
        write_u32(w->fp, 0u) != 0 ||
        write_fourcc(w->fp, "AVI ") != 0) {
        goto fail;
    }

    /* LIST hdrl */
    off_t hdrl_pos = ftello(w->fp);
    if (write_fourcc(w->fp, "LIST") != 0 ||
        write_u32(w->fp, 0u) != 0 ||
        write_fourcc(w->fp, "hdrl") != 0) {
        goto fail;
    }

    /* avih */
    uint8_t avih[56];
    build_avih(w, avih);
    if (write_fourcc(w->fp, "avih") != 0 || write_u32(w->fp, sizeof(avih)) != 0) {
        goto fail;
    }
    w->avih_pos = ftello(w->fp);
    if (write_bytes(w->fp, avih, sizeof(avih)) != 0) {
        goto fail;
    }

    /* Stream 0 LIST strl */
    off_t strl0_pos = ftello(w->fp);
    if (write_fourcc(w->fp, "LIST") != 0 ||
        write_u32(w->fp, 0u) != 0 ||
        write_fourcc(w->fp, "strl") != 0) {
        goto fail;
    }

    uint8_t strh0[56];
    build_strh_video(w, strh0);
    if (write_fourcc(w->fp, "strh") != 0 || write_u32(w->fp, sizeof(strh0)) != 0) {
        goto fail;
    }
    w->strh0_pos = ftello(w->fp);
    if (write_bytes(w->fp, strh0, sizeof(strh0)) != 0) {
        goto fail;
    }

    if (w->type == CDV_AVI_TYPE2) {
        uint8_t strf0[40];
        build_strf_video_type2(w, strf0);
        if (write_fourcc(w->fp, "strf") != 0 ||
            write_u32(w->fp, sizeof(strf0)) != 0 ||
            write_bytes(w->fp, strf0, sizeof(strf0)) != 0) {
            goto fail;
        }
        uint8_t vprp[68];
        build_vprp(w, vprp);
        if (write_fourcc(w->fp, "vprp") != 0 ||
            write_u32(w->fp, sizeof(vprp)) != 0 ||
            write_bytes(w->fp, vprp, sizeof(vprp)) != 0) {
            goto fail;
        }
    } else {
        uint8_t dvinfo[32];
        build_strf_dvinfo(w, dvinfo);
        if (write_fourcc(w->fp, "strf") != 0 ||
            write_u32(w->fp, sizeof(dvinfo)) != 0 ||
            write_bytes(w->fp, dvinfo, sizeof(dvinfo)) != 0) {
            goto fail;
        }
    }

    if (write_super_index_placeholder(w->fp, "00dc", &w->indx0_pos) != 0) {
        goto fail;
    }

    off_t strl0_end = ftello(w->fp);
    if (patch_u32_at(w->fp, strl0_pos + 4, (uint32_t)(strl0_end - (strl0_pos + 8))) != 0) {
        goto fail;
    }

    /* Stream 1 LIST strl (Type-2 audio) */
    if (w->type == CDV_AVI_TYPE2) {
        off_t strl1_pos = ftello(w->fp);
        if (write_fourcc(w->fp, "LIST") != 0 ||
            write_u32(w->fp, 0u) != 0 ||
            write_fourcc(w->fp, "strl") != 0) {
            goto fail;
        }

        uint8_t strh1[56];
        build_strh_audio(w, strh1);
        if (write_fourcc(w->fp, "strh") != 0 || write_u32(w->fp, sizeof(strh1)) != 0) {
            goto fail;
        }
        w->strh1_pos = ftello(w->fp);
        if (write_bytes(w->fp, strh1, sizeof(strh1)) != 0) {
            goto fail;
        }

        uint8_t strf1[16];
        build_strf_audio(w, strf1);
        if (write_fourcc(w->fp, "strf") != 0 ||
            write_u32(w->fp, sizeof(strf1)) != 0 ||
            write_bytes(w->fp, strf1, sizeof(strf1)) != 0) {
            goto fail;
        }

        if (write_super_index_placeholder(w->fp, "01wb", &w->indx1_pos) != 0) {
            goto fail;
        }

        off_t strl1_end = ftello(w->fp);
        if (patch_u32_at(w->fp, strl1_pos + 4, (uint32_t)(strl1_end - (strl1_pos + 8))) != 0) {
            goto fail;
        }
    }

    /* LIST odml -> dmlh (248 bytes) */
    off_t odml_pos = ftello(w->fp);
    if (write_fourcc(w->fp, "LIST") != 0 ||
        write_u32(w->fp, 4u + 8u + 248u) != 0 ||
        write_fourcc(w->fp, "odml") != 0 ||
        write_fourcc(w->fp, "dmlh") != 0 ||
        write_u32(w->fp, 248u) != 0) {
        goto fail;
    }
    w->dmlh_pos = ftello(w->fp);
    uint8_t dmlh_zeros[248];
    memset(dmlh_zeros, 0, sizeof(dmlh_zeros));
    if (write_bytes(w->fp, dmlh_zeros, sizeof(dmlh_zeros)) != 0) {
        goto fail;
    }
    (void)odml_pos;

    off_t hdrl_end = ftello(w->fp);
    if (patch_u32_at(w->fp, hdrl_pos + 4, (uint32_t)(hdrl_end - (hdrl_pos + 8))) != 0) {
        goto fail;
    }

    /* Initial LIST movi inside RIFF AVI */
    w->movi_list_pos = ftello(w->fp);
    if (write_fourcc(w->fp, "LIST") != 0 || write_u32(w->fp, 0u) != 0) {
        goto fail;
    }
    w->movi_fourcc_pos = ftello(w->fp);
    if (write_fourcc(w->fp, "movi") != 0) {
        goto fail;
    }

    return w;

fail:
    cdv_avi_close(w);
    return NULL;
}

static int write_movi_chunk(cdv_avi_writer_t *w,
                            const char *ckid,
                            const void *data,
                            uint32_t size,
                            std_vec_t *std_vec,
                            uint32_t dur) {
    off_t chunk_hdr_pos = ftello(w->fp);
    if (chunk_hdr_pos < 0) {
        return -1;
    }
    if (write_fourcc(w->fp, ckid) != 0 ||
        write_u32(w->fp, size) != 0 ||
        write_bytes(w->fp, data, size) != 0) {
        return -1;
    }
    if ((size & 1u) != 0u) {
        uint8_t zero = 0u;
        if (write_bytes(w->fp, &zero, 1u) != 0) {
            return -1;
        }
    }

    uint32_t std_off = (uint32_t)((chunk_hdr_pos + 8) - w->movi_fourcc_pos);
    if (push_std_entry(std_vec, std_off, size, dur) != 0) {
        return -1;
    }

    if (w->riff_index == 0u) {
        uint32_t idx1_off = (uint32_t)(chunk_hdr_pos - w->movi_fourcc_pos);
        if (push_idx1_entry(&w->riff0_idx1, ckid, idx1_off, size) != 0) {
            return -1;
        }
    }
    return 0;
}

int cdv_avi_write_frame(cdv_avi_writer_t *w,
                        const uint8_t *dv_frame,
                        size_t dv_len,
                        const int16_t *pcm,
                        size_t pcm_sample_frames) {
    if (!w || !w->fp || !dv_frame || dv_len != w->dv_frame_size) {
        return -1;
    }
    if (w->type == CDV_AVI_TYPE2 && (!pcm && pcm_sample_frames > 0u)) {
        return -1;
    }

    uint32_t pcm_bytes = (w->type == CDV_AVI_TYPE2) ? (uint32_t)(pcm_sample_frames * 4u) : 0u;
    uint64_t next_chunk_bytes = 8u + dv_len + (dv_len & 1u) +
                                ((w->type == CDV_AVI_TYPE2) ? (8u + pcm_bytes + (pcm_bytes & 1u)) : 0u);
    uint64_t pending_idx_bytes = 32u + (w->seg_vid_idx.count + 1u) * 8u +
                                 ((w->type == CDV_AVI_TYPE2) ? (32u + (w->seg_aud_idx.count + 1u) * 8u) : 0u) +
                                 ((w->riff_index == 0u) ? (8u + (w->riff0_idx1.count + 2u) * 16u) : 0u);

    off_t cur_pos = ftello(w->fp);
    if (cur_pos < 0) {
        return -1;
    }
    uint64_t cur_riff_bytes = (uint64_t)(cur_pos - w->riff_hdr_pos);

    if (w->seg_frames > 0u &&
        (w->super_count + 1u) < CDV_AVI_MAX_SUPER_ENTRIES &&
        (cur_riff_bytes + next_chunk_bytes + pending_idx_bytes > w->riff_max_bytes)) {
        if (finalize_current_segment(w) != 0 || start_avix_segment(w) != 0) {
            return -1;
        }
    }

    if (write_movi_chunk(w, "00dc", dv_frame, (uint32_t)dv_len, &w->seg_vid_idx, 1u) != 0) {
        return -1;
    }

    if (w->type == CDV_AVI_TYPE2 && pcm_bytes > 0u) {
#if defined(__LITTLE_ENDIAN__) || (defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
        const void *pcm_ptr = pcm;
#else
        /* Little-endian conversion fallback if compiled on big-endian */
        const void *pcm_ptr = pcm;
#endif
        if (write_movi_chunk(w,
                             "01wb",
                             pcm_ptr,
                             pcm_bytes,
                             &w->seg_aud_idx,
                             (uint32_t)pcm_sample_frames) != 0) {
            return -1;
        }
        w->total_audio_samples += pcm_sample_frames;
    }

    w->total_frames++;
    w->seg_frames++;
    if (w->riff_index == 0u) {
        w->riff0_frames++;
    }
    return 0;
}

int cdv_avi_close(cdv_avi_writer_t *w) {
    if (!w) {
        return -1;
    }

    int rc = 0;
    if (w->fp) {
        if (finalize_current_segment(w) != 0) {
            rc = -1;
        }

        /* Patch avih, strh0, indx0, strh1, indx1, dmlh */
        uint8_t avih[56];
        build_avih(w, avih);
        if (fseeko(w->fp, w->avih_pos, SEEK_SET) != 0 ||
            write_bytes(w->fp, avih, sizeof(avih)) != 0) {
            rc = -1;
        }

        uint8_t strh0[56];
        build_strh_video(w, strh0);
        if (fseeko(w->fp, w->strh0_pos, SEEK_SET) != 0 ||
            write_bytes(w->fp, strh0, sizeof(strh0)) != 0) {
            rc = -1;
        }

        if (patch_super_index(w->fp, w->indx0_pos, "00dc", w->super0, w->super_count) != 0) {
            rc = -1;
        }

        if (w->type == CDV_AVI_TYPE2) {
            uint8_t strh1[56];
            build_strh_audio(w, strh1);
            if (fseeko(w->fp, w->strh1_pos, SEEK_SET) != 0 ||
                write_bytes(w->fp, strh1, sizeof(strh1)) != 0) {
                rc = -1;
            }
            if (patch_super_index(w->fp, w->indx1_pos, "01wb", w->super1, w->super_count) != 0) {
                rc = -1;
            }
        }

        if (patch_u32_at(w->fp, w->dmlh_pos, (uint32_t)w->total_frames) != 0) {
            rc = -1;
        }

        if (fclose(w->fp) != 0) {
            rc = -1;
        }
        w->fp = NULL;
    }

    free(w->io_buf);
    free(w->seg_vid_idx.items);
    free(w->seg_aud_idx.items);
    free(w->riff0_idx1.items);
    free(w);
    return rc;
}

uint64_t cdv_avi_frames_written(const cdv_avi_writer_t *w) {
    return w ? w->total_frames : 0u;
}

uint64_t cdv_avi_bytes_written(const cdv_avi_writer_t *w) {
    if (!w || !w->fp) {
        return 0u;
    }
    off_t pos = ftello(w->fp);
    return (pos > 0) ? (uint64_t)pos : 0u;
}

/* ---- WinDV scene-splitting session ---- */

struct cdv_avi_session {
    cdv_avi_session_opts_t opts;
    char                   output_dir[1024];
    char                   prefix[128];

    cdv_avi_writer_t      *writer;
    char                   current_path[1280];
    uint64_t               files_created;

    bool                   has_prev;
    cdv_dv_standard_t      prev_std;
    uint32_t               prev_sample_rate;
    bool                   prev_ts_valid;
    int64_t                prev_ts;

    int16_t                pcm_buf[2048 * 2];
};

static int ensure_dir_exists(const char *dir) {
    struct stat st;
    if (stat(dir, &st) == 0) {
        return S_ISDIR(st.st_mode) ? 0 : -1;
    }
    if (mkdir(dir, 0755) == 0) {
        return 0;
    }
    return (errno == EEXIST) ? 0 : -1;
}

static void format_windv_filename(const cdv_avi_session_t *s,
                                  const cdv_dv_frame_info_t *info,
                                  char *out_path,
                                  size_t out_len) {
    int yy, mm, dd, hh, min, sec;
    if (info->rec_date.valid && info->rec_time.valid) {
        yy = (int)(info->rec_date.year % 100u);
        mm = (int)info->rec_date.month;
        dd = (int)info->rec_date.day;
        hh = (int)info->rec_time.hours;
        min = (int)info->rec_time.minutes;
        sec = (int)info->rec_time.seconds;
    } else {
        time_t now = time(NULL);
        struct tm lt;
        localtime_r(&now, &lt);
        yy = (lt.tm_year + 1900) % 100;
        mm = lt.tm_mon + 1;
        dd = lt.tm_mday;
        hh = lt.tm_hour;
        min = lt.tm_min;
        sec = lt.tm_sec;
    }

    snprintf(out_path,
             out_len,
             "%s/%s.%02d-%02d-%02d_%02d-%02d.%02d.avi",
             s->output_dir,
             s->prefix,
             yy,
             mm,
             dd,
             hh,
             min,
             sec);

    if (access(out_path, F_OK) == 0) {
        for (int n = 1; n < 100; n++) {
            snprintf(out_path,
                     out_len,
                     "%s/%s.%02d-%02d-%02d_%02d-%02d.%02d.%02d.avi",
                     s->output_dir,
                     s->prefix,
                     yy,
                     mm,
                     dd,
                     hh,
                     min,
                     sec,
                     n);
            if (access(out_path, F_OK) != 0) {
                break;
            }
        }
    }
}

cdv_avi_session_t *cdv_avi_session_create(const cdv_avi_session_opts_t *opts) {
    if (!opts || !opts->output_dir || opts->output_dir[0] == '\0') {
        return NULL;
    }
    if (ensure_dir_exists(opts->output_dir) != 0) {
        return NULL;
    }

    cdv_avi_session_t *s = (cdv_avi_session_t *)calloc(1u, sizeof(*s));
    if (!s) {
        return NULL;
    }
    s->opts = *opts;
    if (s->opts.avi_type != CDV_AVI_TYPE1 && s->opts.avi_type != CDV_AVI_TYPE2) {
        s->opts.avi_type = CDV_AVI_TYPE2;
    }
    snprintf(s->output_dir, sizeof(s->output_dir), "%s", opts->output_dir);
    /* Strip trailing slash if any (except root "/") */
    size_t dlen = strlen(s->output_dir);
    while (dlen > 1u && s->output_dir[dlen - 1u] == '/') {
        s->output_dir[--dlen] = '\0';
    }
    snprintf(s->prefix, sizeof(s->prefix), "%s",
             (opts->prefix && opts->prefix[0] != '\0') ? opts->prefix : "dv");

    return s;
}

int cdv_avi_session_push_frame(cdv_avi_session_t *s,
                               const uint8_t *dv_frame,
                               size_t dv_len,
                               cdv_dv_frame_info_t *out_info) {
    if (!s || !dv_frame) {
        return -1;
    }

    cdv_dv_frame_info_t info;
    if (cdv_dv_parse_frame(dv_frame, dv_len, &info) != 0) {
        return -1;
    }
    if (out_info) {
        *out_info = info;
    }

    bool cur_ts_valid = false;
    int64_t cur_ts = cdv_dv_rec_timestamp(&info.rec_date, &info.rec_time, &cur_ts_valid);

    bool need_split = false;
    if (!s->writer) {
        need_split = true;
    } else if (s->opts.max_frames > 0u &&
               cdv_avi_frames_written(s->writer) >= s->opts.max_frames) {
        need_split = true;
    } else if (s->has_prev &&
               (info.standard != s->prev_std ||
                info.audio.sample_rate != s->prev_sample_rate)) {
        need_split = true;
    } else if (s->opts.discontinuity_sec > 0 &&
               s->has_prev && s->prev_ts_valid && cur_ts_valid) {
        int64_t diff = cur_ts - s->prev_ts;
        if (diff < 0) {
            diff = -diff;
        }
        if (diff > s->opts.discontinuity_sec) {
            need_split = true;
        }
    }

    if (need_split) {
        if (s->writer) {
            if (cdv_avi_close(s->writer) != 0) {
                s->writer = NULL;
                return -1;
            }
            s->writer = NULL;
        }
        format_windv_filename(s, &info, s->current_path, sizeof(s->current_path));
        s->writer = cdv_avi_open_ex(s->current_path,
                                    s->opts.avi_type,
                                    &info,
                                    s->opts.riff_max_bytes,
                                    s->opts.qt_compat);
        if (!s->writer) {
            return -1;
        }
        s->files_created++;
    }

    size_t pcm_samples = 0u;
    if (s->opts.avi_type == CDV_AVI_TYPE2) {
        if (cdv_dv_extract_audio(dv_frame,
                                 dv_len,
                                 &info,
                                 s->pcm_buf,
                                 2048u,
                                 &pcm_samples) != 0) {
            return -1;
        }
    }

    if (cdv_avi_write_frame(s->writer, dv_frame, dv_len, s->pcm_buf, pcm_samples) != 0) {
        return -1;
    }

    s->has_prev = true;
    s->prev_std = info.standard;
    s->prev_sample_rate = info.audio.sample_rate;
    s->prev_ts_valid = cur_ts_valid;
    s->prev_ts = cur_ts;
    return 0;
}

int cdv_avi_session_close(cdv_avi_session_t *s) {
    if (!s) {
        return -1;
    }
    int rc = 0;
    if (s->writer) {
        rc = cdv_avi_close(s->writer);
        s->writer = NULL;
    }
    free(s);
    return rc;
}

const char *cdv_avi_session_current_path(const cdv_avi_session_t *s) {
    return (s && s->current_path[0] != '\0') ? s->current_path : "";
}

uint64_t cdv_avi_session_current_frames(const cdv_avi_session_t *s) {
    return (s && s->writer) ? cdv_avi_frames_written(s->writer) : 0u;
}

uint64_t cdv_avi_session_current_bytes(const cdv_avi_session_t *s) {
    return (s && s->writer) ? cdv_avi_bytes_written(s->writer) : 0u;
}

uint64_t cdv_avi_session_files_created(const cdv_avi_session_t *s) {
    return s ? s->files_created : 0u;
}
