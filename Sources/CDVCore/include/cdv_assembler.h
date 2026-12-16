#ifndef CDV_ASSEMBLER_H
#define CDV_ASSEMBLER_H

#include "cdv_ring.h"
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* UVC payload header bits (bmHeaderInfo) */
#define CDV_UVC_HDR_FID (1u << 0)
#define CDV_UVC_HDR_EOF (1u << 1)
#define CDV_UVC_HDR_PTS (1u << 2)
#define CDV_UVC_HDR_SCR (1u << 3)
#define CDV_UVC_HDR_RES (1u << 4)
#define CDV_UVC_HDR_STI (1u << 5)
#define CDV_UVC_HDR_ERR (1u << 6)
#define CDV_UVC_HDR_EOH (1u << 7)

#define CDV_TRACE_CAPACITY 256u

typedef struct {
    _Atomic uint64_t packets;
    _Atomic uint64_t packets_empty;
    _Atomic uint64_t packet_errors;
    _Atomic uint64_t uvc_err_bits;
    _Atomic uint64_t bad_headers;
    _Atomic uint64_t fid_toggles;
    _Atomic uint64_t bytes_payload;
    _Atomic uint64_t frames_ok;
    _Atomic uint64_t frames_pal;
    _Atomic uint64_t frames_ntsc;
    _Atomic uint64_t drop_ring_full;
    _Atomic uint64_t drop_bad_size;
    _Atomic uint64_t drop_corrupt;
    _Atomic uint64_t drop_overflow;
    _Atomic uint64_t isoch_submit_errors;
    _Atomic uint64_t isoch_resyncs;
} cdv_stats_t;

typedef struct {
    uint64_t frames_ok;
    uint64_t frames_pal;
    uint64_t frames_ntsc;
    uint64_t drop_ring_full;
    uint64_t drop_bad_size;
    uint64_t drop_corrupt;
    uint64_t drop_overflow;
    uint64_t packet_errors;
    uint64_t uvc_err_bits;
} cdv_stats_snapshot_t;

void cdv_stats_read(const cdv_stats_t *st, cdv_stats_snapshot_t *out);

typedef struct {
    uint32_t len;
    uint8_t  hl;
    uint8_t  bmhi;
    int32_t  fr_status;
} cdv_trace_entry_t;

typedef struct {
    cdv_ring_t        *ring;
    cdv_stats_t       *stats;

    cdv_frame_slot_t  *cur_slot;
    uint32_t           cur_len;
    uint64_t           next_seq;
    bool               have_fid;
    uint8_t            cur_fid;
    bool               frame_corrupt;
    bool               frame_overflow;
    bool               frame_ring_full;

    /* Fallback buffer when ring is full so FID/EOF tracking stays intact without drops corrupting stats */
    uint8_t            scratch[CDV_DV_FRAME_MAX];

    /* Preallocated trace ring for --verbose */
    cdv_trace_entry_t  trace[CDV_TRACE_CAPACITY];
    _Atomic uint32_t   trace_count;
} cdv_asm_t;

void cdv_asm_init(cdv_asm_t *as, cdv_ring_t *ring, cdv_stats_t *stats);
void cdv_asm_packet_ex(cdv_asm_t *as, const uint8_t *pkt, uint32_t len, int32_t fr_status);
void cdv_asm_packet(cdv_asm_t *as, const uint8_t *pkt, uint32_t len);
void cdv_asm_flush(cdv_asm_t *as);

#ifdef __cplusplus
}
#endif

#endif /* CDV_ASSEMBLER_H */
