#ifndef CDV_AVI_WRITER_H
#define CDV_AVI_WRITER_H

#include "cdv_dv_parser.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CDV_AVI_TYPE1 = 1,
    CDV_AVI_TYPE2 = 2
} cdv_avi_type_t;

typedef struct cdv_avi_writer cdv_avi_writer_t;

/* Low-level OpenDML 1.02 AVI writer (supports >2-4 GB via RIFF AVIX + indx/ix00/ix01 + idx1).
 * riff_max_bytes == 0 defaults to 1000 MiB per RIFF chunk. */
cdv_avi_writer_t *cdv_avi_open(const char *path,
                               cdv_avi_type_t type,
                               const cdv_dv_frame_info_t *first_frame,
                               uint64_t riff_max_bytes);

cdv_avi_writer_t *cdv_avi_open_ex(const char *path,
                                  cdv_avi_type_t type,
                                  const cdv_dv_frame_info_t *first_frame,
                                  uint64_t riff_max_bytes,
                                  bool qt_compat);

int cdv_avi_write_frame(cdv_avi_writer_t *w,
                        const uint8_t *dv_frame,
                        size_t dv_len,
                        const int16_t *pcm,
                        size_t pcm_sample_frames);

int cdv_avi_close(cdv_avi_writer_t *w);

uint64_t cdv_avi_frames_written(const cdv_avi_writer_t *w);
uint64_t cdv_avi_bytes_written(const cdv_avi_writer_t *w);

/* High-level WinDV-style scene splitting session manager */
typedef struct {
    const char    *output_dir;
    const char    *prefix;           /* default "dv" */
    cdv_avi_type_t avi_type;         /* default CDV_AVI_TYPE2 */
    int64_t        discontinuity_sec;/* default 1; 0 disables scene splitting */
    uint64_t       max_frames;       /* default 0 (unlimited) */
    uint64_t       riff_max_bytes;   /* default 0 (1000 MiB) */
    bool           qt_compat;        /* true: dvcp/dvc  for QuickTime/AVFoundation; false: dvsd */
} cdv_avi_session_opts_t;

typedef struct cdv_avi_session cdv_avi_session_t;

cdv_avi_session_t *cdv_avi_session_create(const cdv_avi_session_opts_t *opts);

int cdv_avi_session_push_frame(cdv_avi_session_t *s,
                               const uint8_t *dv_frame,
                               size_t dv_len,
                               cdv_dv_frame_info_t *out_info);

int cdv_avi_session_close(cdv_avi_session_t *s);

const char *cdv_avi_session_current_path(const cdv_avi_session_t *s);
uint64_t cdv_avi_session_current_frames(const cdv_avi_session_t *s);
uint64_t cdv_avi_session_current_bytes(const cdv_avi_session_t *s);
uint64_t cdv_avi_session_files_created(const cdv_avi_session_t *s);

#ifdef __cplusplus
}
#endif

#endif /* CDV_AVI_WRITER_H */
