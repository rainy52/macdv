#include "cdv_dv_parser.h"
#include "cdv_ring.h"
#include <string.h>
#include <time.h>

#define DV_DIF_SEQ_SIZE    12000u
#define DV_DIF_SEQ_PAL     12u
#define DV_DIF_SEQ_NTSC    10u

/* IEC 61834-2 §4.6.2 audio unshuffle tables */
static const uint8_t dv_unshuffle_525[5][9] = {
    {  0u, 15u, 30u, 10u, 25u, 40u,  5u, 20u, 35u },
    {  3u, 18u, 33u, 13u, 28u, 43u,  8u, 23u, 38u },
    {  6u, 21u, 36u,  1u, 16u, 31u, 11u, 26u, 41u },
    {  9u, 24u, 39u,  4u, 19u, 34u, 14u, 29u, 44u },
    { 12u, 27u, 42u,  7u, 22u, 37u,  2u, 17u, 32u }
};

static const uint8_t dv_unshuffle_625[6][9] = {
    {  0u, 18u, 36u, 13u, 31u, 49u,  8u, 26u, 44u },
    {  3u, 21u, 39u, 16u, 34u, 52u, 11u, 29u, 47u },
    {  6u, 24u, 42u,  1u, 19u, 37u, 14u, 32u, 50u },
    {  9u, 27u, 45u,  4u, 22u, 40u, 17u, 35u, 53u },
    { 12u, 30u, 48u,  7u, 25u, 43u,  2u, 20u, 38u },
    { 15u, 33u, 51u, 10u, 28u, 46u,  5u, 23u, 41u }
};

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static bool bcd_to_u8(uint8_t bcd, uint8_t *out) {
    uint8_t hi = (bcd >> 4) & 0x0Fu;
    uint8_t lo = bcd & 0x0Fu;
    if (hi > 9u || lo > 9u) {
        return false;
    }
    *out = (uint8_t)(hi * 10u + lo);
    return true;
}

static void parse_pack_timecode(const uint8_t *p, uint8_t max_fps, cdv_dv_timecode_t *tc) {
    uint8_t f = 0, s = 0, m = 0, h = 0;
    if (!bcd_to_u8(p[1] & 0x3Fu, &f) ||
        !bcd_to_u8(p[2] & 0x7Fu, &s) ||
        !bcd_to_u8(p[3] & 0x7Fu, &m) ||
        !bcd_to_u8(p[4] & 0x3Fu, &h)) {
        return;
    }
    if (f >= max_fps || s >= 60u || m >= 60u || h >= 24u) {
        return;
    }
    tc->frames = f;
    tc->drop_frame = (p[1] & 0x40u) != 0u;
    tc->seconds = s;
    tc->minutes = m;
    tc->hours = h;
    tc->valid = true;
}

static void parse_pack_recdate(const uint8_t *p, cdv_dv_recdate_t *rd) {
    uint8_t day = 0, month = 0, yy = 0;
    if (!bcd_to_u8(p[2] & 0x3Fu, &day) ||
        !bcd_to_u8(p[3] & 0x1Fu, &month) ||
        !bcd_to_u8(p[4], &yy)) {
        return;
    }
    if (day < 1u || day > 31u || month < 1u || month > 12u) {
        return;
    }
    rd->day = day;
    rd->month = month;
    rd->year = (uint16_t)((yy >= 80u) ? (1900u + yy) : (2000u + yy));
    rd->valid = true;
}

static void parse_pack_rectime(const uint8_t *p, uint8_t max_fps, cdv_dv_rectime_t *rt) {
    uint8_t s = 0, m = 0, h = 0, f = 0;
    if (!bcd_to_u8(p[2] & 0x7Fu, &s) ||
        !bcd_to_u8(p[3] & 0x7Fu, &m) ||
        !bcd_to_u8(p[4] & 0x3Fu, &h)) {
        return;
    }
    if (s >= 60u || m >= 60u || h >= 24u) {
        return;
    }
    if (!bcd_to_u8(p[1] & 0x3Fu, &f) || f >= max_fps) {
        f = 0u;
    }
    rt->frames = f;
    rt->seconds = s;
    rt->minutes = m;
    rt->hours = h;
    rt->valid = true;
}

static void parse_pack_aaux_src(const uint8_t *p, bool is_pal, cdv_dv_audio_info_t *au) {
    uint8_t af_size = p[1] & 0x3Fu;
    bool locked = (p[1] & 0x80u) != 0u;
    uint8_t qu = p[4] & 0x07u;
    uint8_t smp = (p[4] >> 3) & 0x07u;

    uint32_t rate = 0;
    uint16_t base = 0;
    uint16_t max_spf = 0;

    switch (smp) {
    case 0u:
        rate = 48000u;
        base = is_pal ? 1896u : 1580u;
        max_spf = is_pal ? 1944u : 1620u;
        break;
    case 1u:
        rate = 44100u;
        base = is_pal ? 1742u : 1452u;
        max_spf = is_pal ? 1786u : 1489u;
        break;
    case 2u:
        rate = 32000u;
        base = is_pal ? 1264u : 1053u;
        max_spf = is_pal ? 1296u : 1080u;
        break;
    default:
        return;
    }

    if (qu > 1u) {
        return;
    }

    uint16_t spf = (uint16_t)(base + af_size);
    if (spf > max_spf) {
        spf = max_spf;
    }

    au->valid = true;
    au->sample_rate = rate;
    au->quantization_bits = (qu == 0u) ? 16u : 12u;
    au->channels = (qu == 1u) ? 4u : 2u;
    au->samples_per_frame = spf;
    au->locked = locked;
    au->aaux_src_raw = read_le32(&p[1]);
}

int cdv_dv_parse_frame(const uint8_t *frame, size_t len, cdv_dv_frame_info_t *out) {
    if (!frame || !out) {
        return -1;
    }
    if (len != CDV_DV_FRAME_PAL && len != CDV_DV_FRAME_NTSC) {
        return -1;
    }

    /* Validate DIF header block 0 */
    uint8_t sct = (frame[0] >> 5) & 0x07u;
    uint8_t dseq = (frame[1] >> 4) & 0x0Fu;
    uint8_t dbn = frame[2];
    if (sct != 0u || dseq != 0u || dbn != 0u) {
        return -1;
    }

    bool dsf_pal = (frame[3] & 0x80u) != 0u;
    bool len_pal = (len == CDV_DV_FRAME_PAL);
    if (dsf_pal != len_pal) {
        return -1;
    }

    memset(out, 0, sizeof(*out));
    out->standard = len_pal ? CDV_STD_PAL : CDV_STD_NTSC;
    out->width = 720u;
    out->height = len_pal ? 576u : 480u;
    out->aspect = CDV_ASPECT_UNKNOWN;
    out->interlaced = true; /* MiniDV standard is interlaced (BFF) by default */

    uint8_t num_seq = len_pal ? DV_DIF_SEQ_PAL : DV_DIF_SEQ_NTSC;
    uint8_t max_fps = len_pal ? 25u : 30u;

    cdv_dv_recdate_t sub_recdate = {0};
    cdv_dv_rectime_t sub_rectime = {0};

    for (uint8_t d = 0u; d < num_seq; d++) {
        const uint8_t *seq = frame + (size_t)d * DV_DIF_SEQ_SIZE;

        /* Subcode blocks 1 and 2 */
        for (uint8_t b = 1u; b <= 2u; b++) {
            const uint8_t *blk = seq + (size_t)b * CDV_DIF_BLOCK;
            for (uint8_t s = 0u; s < 6u; s++) {
                const uint8_t *p = blk + 3u + (size_t)s * 8u + 3u;
                switch (p[0]) {
                case 0x13u:
                    if (!out->timecode.valid) {
                        parse_pack_timecode(p, max_fps, &out->timecode);
                    }
                    break;
                case 0x62u:
                    if (!sub_recdate.valid) {
                        parse_pack_recdate(p, &sub_recdate);
                    }
                    break;
                case 0x63u:
                    if (!sub_rectime.valid) {
                        parse_pack_rectime(p, max_fps, &sub_rectime);
                    }
                    break;
                default:
                    break;
                }
            }
        }

        /* VAUX blocks 3, 4, 5 */
        for (uint8_t b = 3u; b <= 5u; b++) {
            const uint8_t *blk = seq + (size_t)b * CDV_DIF_BLOCK;
            for (uint8_t k = 0u; k < 15u; k++) {
                const uint8_t *p = blk + 3u + (size_t)k * 5u;
                switch (p[0]) {
                case 0x60u:
                    if (out->vaux_src_raw == 0u) {
                        out->vaux_src_raw = read_le32(&p[1]);
                    }
                    break;
                case 0x61u:
                    if (out->aspect == CDV_ASPECT_UNKNOWN) {
                        uint8_t disp = p[2] & 0x07u;
                        out->aspect = (disp == 2u || disp == 7u) ? CDV_ASPECT_16_9 : CDV_ASPECT_4_3;
                        out->interlaced = (p[3] & 0x10u) != 0u;
                        out->vaux_ctl_raw = read_le32(&p[1]);
                    }
                    break;
                case 0x62u:
                    if (!out->rec_date.valid) {
                        parse_pack_recdate(p, &out->rec_date);
                    }
                    break;
                case 0x63u:
                    if (!out->rec_time.valid) {
                        parse_pack_rectime(p, max_fps, &out->rec_time);
                    }
                    break;
                default:
                    break;
                }
            }
        }

        /* AAUX in audio blocks 6 + 16*a, a = 0..8 */
        for (uint8_t a = 0u; a < 9u; a++) {
            const uint8_t *blk = seq + (size_t)(6u + 16u * a) * CDV_DIF_BLOCK;
            const uint8_t *p = blk + 3u;
            if (p[0] == 0x50u && !out->audio.valid) {
                parse_pack_aaux_src(p, len_pal, &out->audio);
            } else if (p[0] == 0x51u && out->audio.aaux_ctl_raw == 0u) {
                out->audio.aaux_ctl_raw = read_le32(&p[1]);
            }
        }
    }

    if (!out->rec_date.valid && sub_recdate.valid) {
        out->rec_date = sub_recdate;
    }
    if (!out->rec_time.valid && sub_rectime.valid) {
        out->rec_time = sub_rectime;
    }
    if (out->aspect == CDV_ASPECT_UNKNOWN) {
        out->aspect = CDV_ASPECT_4_3;
    }
    if (!out->audio.valid) {
        out->audio.sample_rate = 48000u;
        out->audio.quantization_bits = 16u;
        out->audio.channels = 2u;
        out->audio.samples_per_frame = len_pal ? 1920u : 1600u;
    }

    return 0;
}

int16_t cdv_dv_audio_12to16(uint16_t sample) {
    sample &= 0x0FFFu;
    if (sample == 0x0800u) {
        return 0;
    }
    uint16_t top = (sample >> 8) & 0x0Fu;
    if (top < 0x2u) {
        return (int16_t)sample;
    } else if (top > 0xDu) {
        return (int16_t)(sample | 0xF000u);
    } else if (top < 0x8u) {
        uint16_t sh = (uint16_t)(top - 1u);
        return (int16_t)((sample - (256u * sh)) << sh);
    } else {
        int32_t s = (int32_t)(int16_t)(sample | 0xF000u);
        uint16_t sh = (uint16_t)(0xEu - top);
        return (int16_t)(((s + (int32_t)(256u * sh) + 1) << sh) - 1);
    }
}

int cdv_dv_extract_audio(const uint8_t *frame,
                         size_t len,
                         const cdv_dv_frame_info_t *info,
                         int16_t *pcm_out,
                         size_t max_sample_frames,
                         size_t *out_sample_frames) {
    if (!frame || !pcm_out || !out_sample_frames) {
        return -1;
    }

    cdv_dv_frame_info_t local_info;
    const cdv_dv_frame_info_t *fi = info;
    if (!fi) {
        if (cdv_dv_parse_frame(frame, len, &local_info) != 0) {
            return -1;
        }
        fi = &local_info;
    }

    if (fi->standard != CDV_STD_PAL && fi->standard != CDV_STD_NTSC) {
        return -1;
    }

    size_t samples = (size_t)fi->audio.samples_per_frame;
    if (samples > max_sample_frames) {
        return -1;
    }

    memset(pcm_out, 0, samples * 2u * sizeof(int16_t));
    *out_sample_frames = samples;

    if (!fi->audio.valid) {
        return 0;
    }

    bool is_pal = (fi->standard == CDV_STD_PAL);
    uint8_t num_seq = is_pal ? DV_DIF_SEQ_PAL : DV_DIF_SEQ_NTSC;
    uint8_t n_half = (uint8_t)(num_seq / 2u);
    uint16_t stride = is_pal ? 54u : 45u;

    if (fi->audio.quantization_bits == 16u) {
        for (uint8_t d = 0u; d < num_seq; d++) {
            const uint8_t *seq = frame + (size_t)d * DV_DIF_SEQ_SIZE;
            uint8_t ch = (d < n_half) ? 0u : 1u;
            uint8_t ds = (uint8_t)(d % n_half);
            for (uint8_t b = 0u; b < 9u; b++) {
                const uint8_t *payload = seq + (size_t)(6u + 16u * b) * CDV_DIF_BLOCK + 8u;
                uint16_t base = is_pal ? dv_unshuffle_625[ds][b] : dv_unshuffle_525[ds][b];
                for (uint16_t k = 0u; k < 36u; k++) {
                    size_t idx = (size_t)base + (size_t)k * (size_t)stride;
                    if (idx < samples) {
                        uint16_t raw = ((uint16_t)payload[2u * k] << 8) |
                                       (uint16_t)payload[2u * k + 1u];
                        pcm_out[idx * 2u + ch] = (raw == 0x8000u) ? 0 : (int16_t)raw;
                    }
                }
            }
        }
    } else if (fi->audio.quantization_bits == 12u) {
        /* First half of DIF sequences holds stereo pair 1 (CH1 & CH2) */
        for (uint8_t d = 0u; d < n_half; d++) {
            const uint8_t *seq = frame + (size_t)d * DV_DIF_SEQ_SIZE;
            for (uint8_t b = 0u; b < 9u; b++) {
                const uint8_t *payload = seq + (size_t)(6u + 16u * b) * CDV_DIF_BLOCK + 8u;
                uint16_t base = is_pal ? dv_unshuffle_625[d][b] : dv_unshuffle_525[d][b];
                for (uint16_t k = 0u; k < 24u; k++) {
                    const uint8_t *p = payload + (size_t)k * 3u;
                    uint16_t a = ((uint16_t)p[0] << 4) | (uint16_t)((p[2] >> 4) & 0x0Fu);
                    uint16_t b12 = ((uint16_t)p[1] << 4) | (uint16_t)(p[2] & 0x0Fu);
                    size_t idx = (size_t)base + (size_t)k * (size_t)stride;
                    if (idx < samples) {
                        pcm_out[idx * 2u + 0u] = cdv_dv_audio_12to16(a);
                        pcm_out[idx * 2u + 1u] = cdv_dv_audio_12to16(b12);
                    }
                }
            }
        }
    } else {
        return -1;
    }

    return 0;
}

int64_t cdv_dv_rec_timestamp(const cdv_dv_recdate_t *d,
                             const cdv_dv_rectime_t *t,
                             bool *valid) {
    if (!d || !t || !d->valid || !t->valid) {
        if (valid) {
            *valid = false;
        }
        return 0;
    }

    struct tm tm_val;
    memset(&tm_val, 0, sizeof(tm_val));
    tm_val.tm_year = (int)d->year - 1900;
    tm_val.tm_mon = (int)d->month - 1;
    tm_val.tm_mday = (int)d->day;
    tm_val.tm_hour = (int)t->hours;
    tm_val.tm_min = (int)t->minutes;
    tm_val.tm_sec = (int)t->seconds;
    tm_val.tm_isdst = 0;

    time_t ts = timegm(&tm_val);
    if (ts == (time_t)-1) {
        if (valid) {
            *valid = false;
        }
        return 0;
    }
    if (valid) {
        *valid = true;
    }
    return (int64_t)ts;
}
