#ifndef CDV_AVI_READER_H
#define CDV_AVI_READER_H

#include "cdv_avi_writer.h"
#include "cdv_dv_parser.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool                is_avi;
    cdv_avi_type_t      avi_type;
    cdv_dv_frame_info_t first_frame;
    uint64_t            total_frames;
    uint64_t            file_size_bytes;
    double              duration_sec;
    bool                has_separate_pcm;
    uint32_t            avi_audio_sample_rate;
    uint16_t            avi_audio_channels;
    uint16_t            avi_audio_bits;
} cdv_media_probe_t;

typedef struct cdv_media_reader cdv_media_reader_t;

int cdv_media_probe(const char *path, cdv_media_probe_t *out);

cdv_media_reader_t *cdv_media_reader_open(const char *path, cdv_media_probe_t *out_probe);

/* Read next DV frame (and PCM audio if available).
 * Returns 1 = frame read, 0 = EOF, -1 = error. */
int cdv_media_reader_next_frame(cdv_media_reader_t *r,
                                uint8_t *dv_buf,
                                size_t dv_buf_cap,
                                size_t *out_dv_len,
                                int16_t *pcm_buf,
                                size_t pcm_max_frames,
                                size_t *out_pcm_frames,
                                cdv_dv_frame_info_t *out_info);

void cdv_media_reader_close(cdv_media_reader_t *r);

#ifdef __cplusplus
}
#endif

#endif /* CDV_AVI_READER_H */
