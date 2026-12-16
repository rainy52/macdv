#include "cdv_avi_reader.h"
#include "cdv_ring.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define CDV_READER_IO_BUF (4u * 1024u * 1024u)
#define CDV_READER_MAX_PCM 4096u

struct cdv_media_reader {
    FILE              *fp;
    char              *io_buf;
    cdv_media_probe_t  probe;
    bool               eof_reached;

    /* Raw .dv */
    size_t             dv_frame_size;

    /* AVI traversal */
    off_t              file_size;
    off_t              riff_end;
    off_t              movi_end;
    off_t              rec_end;
    bool               in_movi;

    /* Pending audio if 01wb preceded 00dc */
    bool               has_pending_audio;
    size_t             pending_pcm_frames;
    int16_t            pending_pcm[CDV_READER_MAX_PCM * 2u];
};

static uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8);
}

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static bool read_exact(FILE *fp, void *dst, size_t len) {
    if (len == 0u) {
        return true;
    }
    return fread(dst, 1u, len, fp) == len;
}

static bool skip_padded(FILE *fp, uint32_t size) {
    off_t skip = (off_t)size + (off_t)(size & 1u);
    if (skip == 0) {
        return true;
    }
    return fseeko(fp, skip, SEEK_CUR) == 0;
}

static bool is_video_chunk_id(const char id[4]) {
    /* Standard AVI video chunks: 00dc, 00db, or stream 0 uncompressed/compressed */
    return (id[0] == '0' && id[1] == '0' &&
            ((id[2] == 'd' && (id[3] == 'c' || id[3] == 'b')) ||
             (id[2] == '_' && id[3] == '_')));
}

static bool is_audio_chunk_id(const char id[4]) {
    return (id[0] == '0' && id[1] == '1' && id[2] == 'w' && id[3] == 'b');
}

static int parse_hdrl(cdv_media_reader_t *r, off_t hdrl_end, uint64_t *out_avih_frames,
                      uint64_t *out_strh0_len, uint64_t *out_dmlh_frames) {
    uint8_t chdr[8];
    while (ftello(r->fp) + 8 <= hdrl_end) {
        if (!read_exact(r->fp, chdr, 8u)) {
            return -1;
        }
        uint32_t sz = read_le32(&chdr[4]);
        off_t data_pos = ftello(r->fp);
        off_t next_pos = data_pos + (off_t)sz + (off_t)(sz & 1u);

        if (memcmp(chdr, "avih", 4u) == 0 && sz >= 40u) {
            uint8_t avih[56];
            size_t to_read = (sz < sizeof(avih)) ? sz : sizeof(avih);
            if (!read_exact(r->fp, avih, to_read)) {
                return -1;
            }
            *out_avih_frames = read_le32(&avih[16]);
            uint32_t streams = read_le32(&avih[24]);
            r->probe.avi_type = (streams >= 2u) ? CDV_AVI_TYPE2 : CDV_AVI_TYPE1;
        } else if (memcmp(chdr, "LIST", 4u) == 0 && sz >= 4u) {
            char ltype[4];
            if (!read_exact(r->fp, ltype, 4u)) {
                return -1;
            }
            if (memcmp(ltype, "strl", 4u) == 0) {
                bool is_vid = false;
                bool is_aud = false;
                while (ftello(r->fp) + 8 <= next_pos) {
                    uint8_t sh[8];
                    if (!read_exact(r->fp, sh, 8u)) {
                        return -1;
                    }
                    uint32_t ssz = read_le32(&sh[4]);
                    off_t snext = ftello(r->fp) + (off_t)ssz + (off_t)(ssz & 1u);
                    if (memcmp(sh, "strh", 4u) == 0 && ssz >= 36u) {
                        uint8_t strh[56];
                        size_t sr = (ssz < sizeof(strh)) ? ssz : sizeof(strh);
                        if (!read_exact(r->fp, strh, sr)) {
                            return -1;
                        }
                        if (memcmp(strh, "vids", 4u) == 0 || memcmp(strh, "ivas", 4u) == 0) {
                            is_vid = true;
                            if (memcmp(strh, "ivas", 4u) == 0) {
                                r->probe.avi_type = CDV_AVI_TYPE1;
                            }
                            *out_strh0_len = read_le32(&strh[32]);
                        } else if (memcmp(strh, "auds", 4u) == 0) {
                            is_aud = true;
                            r->probe.has_separate_pcm = true;
                        }
                    } else if (memcmp(sh, "strf", 4u) == 0 && is_aud && ssz >= 16u) {
                        uint8_t wf[16];
                        if (!read_exact(r->fp, wf, 16u)) {
                            return -1;
                        }
                        uint16_t fmt = read_le16(&wf[0]);
                        if (fmt == 1u) {
                            r->probe.avi_audio_channels = read_le16(&wf[2]);
                            r->probe.avi_audio_sample_rate = read_le32(&wf[4]);
                            r->probe.avi_audio_bits = read_le16(&wf[14]);
                        }
                    }
                    (void)is_vid;
                    if (fseeko(r->fp, snext, SEEK_SET) != 0) {
                        return -1;
                    }
                }
            } else if (memcmp(ltype, "odml", 4u) == 0) {
                while (ftello(r->fp) + 8 <= next_pos) {
                    uint8_t oh[8];
                    if (!read_exact(r->fp, oh, 8u)) {
                        return -1;
                    }
                    uint32_t osz = read_le32(&oh[4]);
                    off_t onext = ftello(r->fp) + (off_t)osz + (off_t)(osz & 1u);
                    if (memcmp(oh, "dmlh", 4u) == 0 && osz >= 4u) {
                        uint8_t dmlh[4];
                        if (!read_exact(r->fp, dmlh, 4u)) {
                            return -1;
                        }
                        *out_dmlh_frames = read_le32(dmlh);
                    }
                    if (fseeko(r->fp, onext, SEEK_SET) != 0) {
                        return -1;
                    }
                }
            }
        }

        if (fseeko(r->fp, next_pos, SEEK_SET) != 0) {
            return -1;
        }
    }
    return 0;
}

static int advance_to_next_movi_chunk(cdv_media_reader_t *r) {
    /* Ensures file pointer is positioned inside an active LIST movi (or LIST rec inside movi) */
    for (;;) {
        if (r->rec_end > 0 && ftello(r->fp) + 8 > r->rec_end) {
            if (fseeko(r->fp, r->rec_end, SEEK_SET) != 0) {
                return -1;
            }
            r->rec_end = 0;
        }

        if (r->in_movi) {
            if (ftello(r->fp) + 8 <= r->movi_end) {
                return 1;
            }
            if (fseeko(r->fp, r->movi_end, SEEK_SET) != 0) {
                return -1;
            }
            r->in_movi = false;
        }

        /* Scan inside current RIFF for LIST movi */
        while (ftello(r->fp) + 8 <= r->riff_end) {
            uint8_t hdr[8];
            if (!read_exact(r->fp, hdr, 8u)) {
                return 0;
            }
            uint32_t sz = read_le32(&hdr[4]);
            off_t data_pos = ftello(r->fp);
            off_t next_pos = data_pos + (off_t)sz + (off_t)(sz & 1u);

            if (memcmp(hdr, "LIST", 4u) == 0 && sz >= 4u) {
                char ltype[4];
                if (!read_exact(r->fp, ltype, 4u)) {
                    return 0;
                }
                if (memcmp(ltype, "movi", 4u) == 0) {
                    r->movi_end = next_pos;
                    if (r->movi_end > r->riff_end) {
                        r->movi_end = r->riff_end;
                    }
                    r->in_movi = true;
                    r->rec_end = 0;
                    return 1;
                }
            }
            if (fseeko(r->fp, next_pos, SEEK_SET) != 0) {
                return 0;
            }
        }

        /* Move to next RIFF (AVIX) */
        if (fseeko(r->fp, r->riff_end, SEEK_SET) != 0) {
            return 0;
        }
        if (ftello(r->fp) + 12 > r->file_size) {
            r->eof_reached = true;
            return 0;
        }
        uint8_t rhdr[12];
        if (!read_exact(r->fp, rhdr, 12u)) {
            r->eof_reached = true;
            return 0;
        }
        if (memcmp(rhdr, "RIFF", 4u) != 0) {
            r->eof_reached = true;
            return 0;
        }
        uint32_t rsz = read_le32(&rhdr[4]);
        off_t rend = (ftello(r->fp) - 4) + (off_t)rsz + (off_t)(rsz & 1u);
        if (rend > r->file_size) {
            rend = r->file_size;
        }
        r->riff_end = rend;
    }
}

static int open_avi(cdv_media_reader_t *r) {
    uint8_t rhdr[12];
    if (fseeko(r->fp, 0, SEEK_SET) != 0 || !read_exact(r->fp, rhdr, 12u)) {
        return -1;
    }
    uint32_t rsz = read_le32(&rhdr[4]);
    r->riff_end = 8 + (off_t)rsz + (off_t)(rsz & 1u);
    if (r->riff_end > r->file_size) {
        r->riff_end = r->file_size;
    }

    uint64_t avih_frames = 0u, strh0_len = 0u, dmlh_frames = 0u;
    off_t first_movi_data_pos = -1;
    off_t first_movi_end = 0;

    while (ftello(r->fp) + 8 <= r->riff_end) {
        uint8_t chdr[8];
        if (!read_exact(r->fp, chdr, 8u)) {
            break;
        }
        uint32_t sz = read_le32(&chdr[4]);
        off_t data_pos = ftello(r->fp);
        off_t next_pos = data_pos + (off_t)sz + (off_t)(sz & 1u);

        if (memcmp(chdr, "LIST", 4u) == 0 && sz >= 4u) {
            char ltype[4];
            if (!read_exact(r->fp, ltype, 4u)) {
                break;
            }
            if (memcmp(ltype, "hdrl", 4u) == 0) {
                (void)parse_hdrl(r, next_pos, &avih_frames, &strh0_len, &dmlh_frames);
            } else if (memcmp(ltype, "movi", 4u) == 0) {
                first_movi_data_pos = ftello(r->fp);
                first_movi_end = next_pos;
                if (first_movi_end > r->riff_end) {
                    first_movi_end = r->riff_end;
                }
                break;
            }
        }
        if (fseeko(r->fp, next_pos, SEEK_SET) != 0) {
            break;
        }
    }

    if (first_movi_data_pos < 0) {
        return -1;
    }

    r->probe.total_frames = (dmlh_frames > 0u) ? dmlh_frames :
                            ((strh0_len > 0u) ? strh0_len : avih_frames);

    /* Position at start of first movi and peek first DV frame for metadata */
    if (fseeko(r->fp, first_movi_data_pos, SEEK_SET) != 0) {
        return -1;
    }
    r->movi_end = first_movi_end;
    r->in_movi = true;

    uint8_t *tmp_dv = (uint8_t *)malloc(CDV_DV_FRAME_PAL);
    int16_t *tmp_pcm = (int16_t *)malloc(CDV_READER_MAX_PCM * 2u * sizeof(int16_t));
    if (tmp_dv && tmp_pcm) {
        size_t dv_len = 0u, pcm_len = 0u;
        cdv_dv_frame_info_t info;
        if (cdv_media_reader_next_frame(r,
                                        tmp_dv, CDV_DV_FRAME_PAL, &dv_len,
                                        tmp_pcm, CDV_READER_MAX_PCM, &pcm_len,
                                        &info) == 1) {
            r->probe.first_frame = info;
        }
    }
    free(tmp_dv);
    free(tmp_pcm);

    /* Reset back to start of first movi for clean streaming */
    if (fseeko(r->fp, first_movi_data_pos, SEEK_SET) != 0) {
        return -1;
    }
    r->riff_end = 8 + (off_t)rsz + (off_t)(rsz & 1u);
    if (r->riff_end > r->file_size) {
        r->riff_end = r->file_size;
    }
    r->movi_end = first_movi_end;
    r->rec_end = 0;
    r->in_movi = true;
    r->eof_reached = false;
    r->has_pending_audio = false;
    r->pending_pcm_frames = 0u;

    if (r->probe.first_frame.standard == CDV_STD_PAL ||
        r->probe.first_frame.standard == CDV_STD_NTSC) {
        double fps = (r->probe.first_frame.standard == CDV_STD_PAL) ? 25.0 : (30000.0 / 1001.0);
        r->probe.duration_sec = (double)r->probe.total_frames / fps;
    }
    return 0;
}

static int open_raw_dv(cdv_media_reader_t *r) {
    uint8_t *tmp = (uint8_t *)malloc(CDV_DV_FRAME_PAL);
    if (!tmp) {
        return -1;
    }
    if (fseeko(r->fp, 0, SEEK_SET) != 0 || fread(tmp, 1u, 4u, r->fp) != 4u) {
        free(tmp);
        return -1;
    }
    bool pal = (tmp[3] & 0x80u) != 0u;
    size_t fsz = pal ? CDV_DV_FRAME_PAL : CDV_DV_FRAME_NTSC;
    if (fseeko(r->fp, 0, SEEK_SET) != 0 || fread(tmp, 1u, fsz, r->fp) != fsz) {
        free(tmp);
        return -1;
    }
    cdv_dv_frame_info_t info;
    if (cdv_dv_parse_frame(tmp, fsz, &info) != 0) {
        free(tmp);
        return -1;
    }
    free(tmp);

    r->dv_frame_size = fsz;
    r->probe.first_frame = info;
    r->probe.total_frames = (uint64_t)(r->file_size / (off_t)fsz);
    double fps = pal ? 25.0 : (30000.0 / 1001.0);
    r->probe.duration_sec = (double)r->probe.total_frames / fps;

    return (fseeko(r->fp, 0, SEEK_SET) == 0) ? 0 : -1;
}

cdv_media_reader_t *cdv_media_reader_open(const char *path, cdv_media_probe_t *out_probe) {
    if (!path) {
        return NULL;
    }
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 12) {
        return NULL;
    }

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return NULL;
    }

    cdv_media_reader_t *r = (cdv_media_reader_t *)calloc(1u, sizeof(*r));
    if (!r) {
        fclose(fp);
        return NULL;
    }
    r->fp = fp;
    r->file_size = st.st_size;
    r->probe.file_size_bytes = (uint64_t)st.st_size;
    r->io_buf = (char *)malloc(CDV_READER_IO_BUF);
    if (r->io_buf) {
        setvbuf(r->fp, r->io_buf, _IOFBF, CDV_READER_IO_BUF);
    }

    uint8_t magic[12];
    if (!read_exact(r->fp, magic, 12u)) {
        cdv_media_reader_close(r);
        return NULL;
    }

    int rc;
    if (memcmp(&magic[0], "RIFF", 4u) == 0 && memcmp(&magic[8], "AVI ", 4u) == 0) {
        r->probe.is_avi = true;
        r->probe.avi_type = CDV_AVI_TYPE2;
        rc = open_avi(r);
    } else {
        r->probe.is_avi = false;
        rc = open_raw_dv(r);
    }

    if (rc != 0) {
        cdv_media_reader_close(r);
        return NULL;
    }

    if (out_probe) {
        *out_probe = r->probe;
    }
    return r;
}

int cdv_media_reader_next_frame(cdv_media_reader_t *r,
                                uint8_t *dv_buf,
                                size_t dv_buf_cap,
                                size_t *out_dv_len,
                                int16_t *pcm_buf,
                                size_t pcm_max_frames,
                                size_t *out_pcm_frames,
                                cdv_dv_frame_info_t *out_info) {
    if (!r || !dv_buf || !out_dv_len) {
        return -1;
    }
    if (r->eof_reached) {
        return 0;
    }

    if (!r->probe.is_avi) {
        if (dv_buf_cap < r->dv_frame_size) {
            return -1;
        }
        size_t got = fread(dv_buf, 1u, r->dv_frame_size, r->fp);
        if (got < r->dv_frame_size) {
            r->eof_reached = true;
            return 0;
        }
        *out_dv_len = r->dv_frame_size;

        cdv_dv_frame_info_t info;
        if (cdv_dv_parse_frame(dv_buf, r->dv_frame_size, &info) != 0) {
            return -1;
        }
        if (out_info) {
            *out_info = info;
        }
        if (pcm_buf && out_pcm_frames) {
            size_t pf = 0u;
            if (cdv_dv_extract_audio(dv_buf, r->dv_frame_size, &info, pcm_buf, pcm_max_frames, &pf) != 0) {
                pf = 0u;
            }
            *out_pcm_frames = pf;
        }
        return 1;
    }

    /* AVI chunk traversal */
    for (;;) {
        int adv = advance_to_next_movi_chunk(r);
        if (adv <= 0) {
            return adv;
        }

        uint8_t chdr[8];
        if (!read_exact(r->fp, chdr, 8u)) {
            r->eof_reached = true;
            return 0;
        }
        char ckid[4];
        memcpy(ckid, chdr, 4u);
        uint32_t sz = read_le32(&chdr[4]);

        if (memcmp(ckid, "LIST", 4u) == 0 && sz >= 4u) {
            char ltype[4];
            if (!read_exact(r->fp, ltype, 4u)) {
                return 0;
            }
            if (memcmp(ltype, "rec ", 4u) == 0) {
                r->rec_end = (ftello(r->fp) - 4) + (off_t)sz + (off_t)(sz & 1u);
                continue;
            }
            if (!skip_padded(r->fp, sz - 4u)) {
                return 0;
            }
            continue;
        }

        if (is_audio_chunk_id(ckid)) {
            if (sz > 0u && sz <= CDV_READER_MAX_PCM * 4u) {
                size_t frames = sz / 4u;
                if (read_exact(r->fp, r->pending_pcm, sz)) {
                    r->pending_pcm_frames = frames;
                    r->has_pending_audio = true;
                    if ((sz & 1u) != 0u) {
                        uint8_t pad;
                        (void)fread(&pad, 1u, 1u, r->fp);
                    }
                    continue;
                }
                return 0;
            }
            if (!skip_padded(r->fp, sz)) {
                return 0;
            }
            continue;
        }

        if (is_video_chunk_id(ckid) &&
            (sz == CDV_DV_FRAME_PAL || sz == CDV_DV_FRAME_NTSC)) {
            if (dv_buf_cap < sz) {
                return -1;
            }
            if (!read_exact(r->fp, dv_buf, sz)) {
                r->eof_reached = true;
                return 0;
            }
            if ((sz & 1u) != 0u) {
                uint8_t pad;
                (void)fread(&pad, 1u, 1u, r->fp);
            }

            cdv_dv_frame_info_t info;
            if (cdv_dv_parse_frame(dv_buf, sz, &info) != 0) {
                continue; /* skip malformed video chunk */
            }
            *out_dv_len = sz;
            if (out_info) {
                *out_info = info;
            }

            if (pcm_buf && out_pcm_frames) {
                if (r->has_pending_audio) {
                    size_t copy_n = (r->pending_pcm_frames <= pcm_max_frames)
                                        ? r->pending_pcm_frames
                                        : pcm_max_frames;
                    memcpy(pcm_buf, r->pending_pcm, copy_n * 4u);
                    *out_pcm_frames = copy_n;
                    r->has_pending_audio = false;
                    r->pending_pcm_frames = 0u;
                } else {
                    /* Peek next chunk in case 01wb follows 00dc directly */
                    bool got_next_pcm = false;
                    off_t saved = ftello(r->fp);
                    off_t limit = (r->rec_end > 0) ? r->rec_end : r->movi_end;
                    if (saved >= 0 && saved + 8 <= limit) {
                        uint8_t nhdr[8];
                        if (read_exact(r->fp, nhdr, 8u)) {
                            char nid[4];
                            memcpy(nid, nhdr, 4u);
                            uint32_t nsz = read_le32(&nhdr[4]);
                            if (is_audio_chunk_id(nid) && nsz > 0u && nsz <= pcm_max_frames * 4u) {
                                if (read_exact(r->fp, pcm_buf, nsz)) {
                                    *out_pcm_frames = nsz / 4u;
                                    if ((nsz & 1u) != 0u) {
                                        uint8_t pad;
                                        (void)fread(&pad, 1u, 1u, r->fp);
                                    }
                                    got_next_pcm = true;
                                }
                            } else {
                                (void)fseeko(r->fp, saved, SEEK_SET);
                            }
                        }
                    }
                    if (!got_next_pcm) {
                        size_t pf = 0u;
                        if (cdv_dv_extract_audio(dv_buf, sz, &info, pcm_buf, pcm_max_frames, &pf) != 0) {
                            pf = 0u;
                        }
                        *out_pcm_frames = pf;
                    }
                }
            }
            return 1;
        }

        if (!skip_padded(r->fp, sz)) {
            r->eof_reached = true;
            return 0;
        }
    }
}

void cdv_media_reader_close(cdv_media_reader_t *r) {
    if (!r) {
        return;
    }
    if (r->fp) {
        fclose(r->fp);
        r->fp = NULL;
    }
    free(r->io_buf);
    free(r);
}

int cdv_media_probe(const char *path, cdv_media_probe_t *out) {
    if (!path || !out) {
        return -1;
    }
    cdv_media_reader_t *r = cdv_media_reader_open(path, out);
    if (!r) {
        return -1;
    }
    cdv_media_reader_close(r);
    return (out->first_frame.standard == CDV_STD_PAL ||
            out->first_frame.standard == CDV_STD_NTSC) ? 0 : -1;
}
