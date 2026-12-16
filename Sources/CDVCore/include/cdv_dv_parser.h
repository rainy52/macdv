#ifndef CDV_DV_PARSER_H
#define CDV_DV_PARSER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CDV_STD_UNKNOWN = 0,
    CDV_STD_PAL = 1,
    CDV_STD_NTSC = 2
} cdv_dv_standard_t;

typedef enum {
    CDV_ASPECT_UNKNOWN = 0,
    CDV_ASPECT_4_3 = 1,
    CDV_ASPECT_16_9 = 2
} cdv_dv_aspect_t;

typedef struct {
    uint8_t hours;
    uint8_t minutes;
    uint8_t seconds;
    uint8_t frames;
    bool    drop_frame;
    bool    valid;
} cdv_dv_timecode_t;

typedef struct {
    uint16_t year;
    uint8_t  month;
    uint8_t  day;
    bool     valid;
} cdv_dv_recdate_t;

typedef struct {
    uint8_t hours;
    uint8_t minutes;
    uint8_t seconds;
    uint8_t frames;
    bool    valid;
} cdv_dv_rectime_t;

typedef struct {
    bool     valid;
    uint32_t sample_rate;       /* 48000, 44100, 32000 */
    uint8_t  quantization_bits; /* 16 or 12 */
    uint8_t  channels;          /* 2 (16-bit) or 4 (12-bit); extracted PCM is 2ch */
    uint16_t samples_per_frame;
    bool     locked;
    uint32_t aaux_src_raw;      /* 4 bytes p[1..4] of pack 0x50 for Type-1 DVINFO */
    uint32_t aaux_ctl_raw;      /* 4 bytes p[1..4] of pack 0x51 for Type-1 DVINFO */
} cdv_dv_audio_info_t;

typedef struct {
    cdv_dv_standard_t   standard;
    cdv_dv_aspect_t     aspect;
    bool                interlaced;
    uint16_t            width;
    uint16_t            height;
    cdv_dv_timecode_t   timecode;
    cdv_dv_recdate_t    rec_date;
    cdv_dv_rectime_t    rec_time;
    cdv_dv_audio_info_t audio;
    uint32_t            vaux_src_raw; /* 4 bytes p[1..4] of pack 0x60 for Type-1 DVINFO */
    uint32_t            vaux_ctl_raw; /* 4 bytes p[1..4] of pack 0x61 for Type-1 DVINFO */
} cdv_dv_frame_info_t;

/* Parse DIF headers, Subcode, VAUX, and AAUX from a single DV frame (144000 or 120000 bytes). */
int cdv_dv_parse_frame(const uint8_t *frame, size_t len, cdv_dv_frame_info_t *out);

/* Extract and unshuffle 2-channel 16-bit signed LE PCM from a DV frame.
 * pcm_out must have space for at least max_sample_frames * 2 int16_t values. */
int cdv_dv_extract_audio(const uint8_t *frame,
                         size_t len,
                         const cdv_dv_frame_info_t *info,
                         int16_t *pcm_out,
                         size_t max_sample_frames,
                         size_t *out_sample_frames);

/* Decode a 12-bit nonlinear DV audio sample to 16-bit linear PCM (IEC 61834). */
int16_t cdv_dv_audio_12to16(uint16_t sample12);

/* Convert valid RecDate + RecTime to UTC epoch seconds (via timegm) for discontinuity calculation. */
int64_t cdv_dv_rec_timestamp(const cdv_dv_recdate_t *d,
                             const cdv_dv_rectime_t *t,
                             bool *valid);

#ifdef __cplusplus
}
#endif

#endif /* CDV_DV_PARSER_H */
