#ifndef CDV_RING_H
#define CDV_RING_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CDV_DIF_BLOCK       80u
#define CDV_DV_FRAME_NTSC   120000u
#define CDV_DV_FRAME_PAL    144000u
#define CDV_DV_FRAME_MAX    CDV_DV_FRAME_PAL

#define CDV_FRAME_FLAG_PAL  (1u << 0)
#define CDV_FRAME_FLAG_NTSC (1u << 1)

typedef struct {
    uint32_t size;
    uint32_t flags;
    uint64_t seq;
    uint64_t host_time; /* mach_absolute_time() */
    uint8_t  data[CDV_DV_FRAME_MAX];
} cdv_frame_slot_t;

typedef struct cdv_ring cdv_ring_t;

cdv_ring_t *cdv_ring_create(uint32_t capacity);
void cdv_ring_destroy(cdv_ring_t *ring);

uint32_t cdv_ring_capacity(const cdv_ring_t *ring);
uint32_t cdv_ring_fill(const cdv_ring_t *ring);

/* Producer (single thread) */
cdv_frame_slot_t *cdv_ring_acquire_write(cdv_ring_t *ring);
void cdv_ring_commit_write(cdv_ring_t *ring);

/* Consumer (single thread) */
const cdv_frame_slot_t *cdv_ring_peek_read(cdv_ring_t *ring);
void cdv_ring_release_read(cdv_ring_t *ring);

/* Pointer to frame bytes in slot (Swift-friendly accessor) */
const uint8_t *cdv_slot_data(const cdv_frame_slot_t *slot);

#ifdef __cplusplus
}
#endif

#endif /* CDV_RING_H */
