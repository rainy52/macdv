#include "cdv_ring.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define CDV_CACHE_LINE 128u
#define CDV_RING_DEFAULT_CAP 125u
#define CDV_RING_MIN_CAP 2u
#define CDV_RING_MAX_CAP 250u

struct cdv_ring {
    uint32_t capacity;
    _Alignas(CDV_CACHE_LINE) _Atomic uint64_t head;
    _Alignas(CDV_CACHE_LINE) _Atomic uint64_t tail;
    _Alignas(CDV_CACHE_LINE) cdv_frame_slot_t slots[];
};

cdv_ring_t *cdv_ring_create(uint32_t capacity) {
    if (capacity == 0u) {
        capacity = CDV_RING_DEFAULT_CAP;
    } else if (capacity < CDV_RING_MIN_CAP) {
        capacity = CDV_RING_MIN_CAP;
    } else if (capacity > CDV_RING_MAX_CAP) {
        capacity = CDV_RING_MAX_CAP;
    }

    size_t total_size = sizeof(struct cdv_ring) + (size_t)capacity * sizeof(cdv_frame_slot_t);
    void *mem = NULL;
    if (posix_memalign(&mem, CDV_CACHE_LINE, total_size) != 0 || !mem) {
        return NULL;
    }
    memset(mem, 0, total_size);

    cdv_ring_t *ring = (cdv_ring_t *)mem;
    ring->capacity = capacity;
    atomic_init(&ring->head, 0u);
    atomic_init(&ring->tail, 0u);
    return ring;
}

void cdv_ring_destroy(cdv_ring_t *ring) {
    free(ring);
}

uint32_t cdv_ring_capacity(const cdv_ring_t *ring) {
    return ring ? ring->capacity : 0u;
}

uint32_t cdv_ring_fill(const cdv_ring_t *ring) {
    if (!ring) {
        return 0u;
    }
    uint64_t h = atomic_load_explicit(&ring->head, memory_order_acquire);
    uint64_t t = atomic_load_explicit(&ring->tail, memory_order_acquire);
    if (h <= t) {
        return 0u;
    }
    uint64_t diff = h - t;
    return (diff > ring->capacity) ? ring->capacity : (uint32_t)diff;
}

cdv_frame_slot_t *cdv_ring_acquire_write(cdv_ring_t *ring) {
    if (!ring) {
        return NULL;
    }
    uint64_t h = atomic_load_explicit(&ring->head, memory_order_relaxed);
    uint64_t t = atomic_load_explicit(&ring->tail, memory_order_acquire);
    if (h - t >= ring->capacity) {
        return NULL;
    }
    return &ring->slots[h % ring->capacity];
}

void cdv_ring_commit_write(cdv_ring_t *ring) {
    if (!ring) {
        return;
    }
    uint64_t h = atomic_load_explicit(&ring->head, memory_order_relaxed);
    atomic_store_explicit(&ring->head, h + 1u, memory_order_release);
}

const cdv_frame_slot_t *cdv_ring_peek_read(cdv_ring_t *ring) {
    if (!ring) {
        return NULL;
    }
    uint64_t t = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    uint64_t h = atomic_load_explicit(&ring->head, memory_order_acquire);
    if (t == h) {
        return NULL;
    }
    return &ring->slots[t % ring->capacity];
}

void cdv_ring_release_read(cdv_ring_t *ring) {
    if (!ring) {
        return;
    }
    uint64_t t = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    atomic_store_explicit(&ring->tail, t + 1u, memory_order_release);
}

const uint8_t *cdv_slot_data(const cdv_frame_slot_t *slot) {
    return slot ? slot->data : NULL;
}
