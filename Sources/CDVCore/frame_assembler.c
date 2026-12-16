#include "cdv_assembler.h"
#include <mach/mach_time.h>
#include <string.h>

static bool is_valid_dif_header(const uint8_t *d, uint32_t len) {
    if (len != CDV_DV_FRAME_PAL && len != CDV_DV_FRAME_NTSC) {
        return false;
    }
    uint8_t sct = (d[0] >> 5) & 0x07u;
    uint8_t dseq = (d[1] >> 4) & 0x0Fu;
    uint8_t dbn = d[2];
    if (sct != 0u || dseq != 0u || dbn != 0u) {
        return false;
    }
    bool dsf_pal = (d[3] & 0x80u) != 0u;
    bool len_pal = (len == CDV_DV_FRAME_PAL);
    return dsf_pal == len_pal;
}

static void reset_frame_state(cdv_asm_t *as) {
    as->cur_slot = NULL;
    as->cur_len = 0u;
    as->frame_corrupt = false;
    as->frame_overflow = false;
    as->frame_ring_full = false;
}

static void stat_inc(_Atomic uint64_t *counter) {
    atomic_fetch_add_explicit(counter, 1u, memory_order_relaxed);
}

static void finalize_frame(cdv_asm_t *as) {
    if (as->cur_len == 0u && !as->frame_corrupt && !as->frame_overflow && !as->frame_ring_full) {
        reset_frame_state(as);
        return;
    }

    if (as->frame_ring_full) {
        if (as->stats) {
            stat_inc(&as->stats->drop_ring_full);
        }
        reset_frame_state(as);
        return;
    }

    if (as->frame_corrupt) {
        if (as->stats) {
            stat_inc(&as->stats->drop_corrupt);
        }
        reset_frame_state(as);
        return;
    }

    if (as->frame_overflow) {
        if (as->stats) {
            stat_inc(&as->stats->drop_overflow);
        }
        reset_frame_state(as);
        return;
    }

    if (!as->cur_slot) {
        reset_frame_state(as);
        return;
    }

    uint8_t *buf = as->cur_slot->data;
    uint32_t flen = as->cur_len;

    /* Simple resync fallback if junk preceded a valid DV frame on an 80-byte DIF boundary */
    if (flen != CDV_DV_FRAME_PAL && flen != CDV_DV_FRAME_NTSC && flen > CDV_DV_FRAME_NTSC) {
        for (uint32_t off = CDV_DIF_BLOCK; off + CDV_DV_FRAME_NTSC <= flen; off += CDV_DIF_BLOCK) {
            uint32_t rem = flen - off;
            if (is_valid_dif_header(&buf[off], rem)) {
                memmove(buf, buf + off, rem);
                flen = rem;
                break;
            }
        }
    }

    if (flen != CDV_DV_FRAME_PAL && flen != CDV_DV_FRAME_NTSC) {
        if (as->stats) {
            stat_inc(&as->stats->drop_bad_size);
        }
        reset_frame_state(as);
        return;
    }

    if (!is_valid_dif_header(buf, flen)) {
        if (as->stats) {
            stat_inc(&as->stats->drop_corrupt);
        }
        reset_frame_state(as);
        return;
    }

    as->cur_slot->size = flen;
    as->cur_slot->flags = (flen == CDV_DV_FRAME_PAL) ? CDV_FRAME_FLAG_PAL : CDV_FRAME_FLAG_NTSC;
    as->cur_slot->seq = as->next_seq++;
    as->cur_slot->host_time = mach_absolute_time();

    cdv_ring_commit_write(as->ring);

    if (as->stats) {
        stat_inc(&as->stats->frames_ok);
        if (flen == CDV_DV_FRAME_PAL) {
            stat_inc(&as->stats->frames_pal);
        } else {
            stat_inc(&as->stats->frames_ntsc);
        }
    }

    reset_frame_state(as);
}

void cdv_asm_init(cdv_asm_t *as, cdv_ring_t *ring, cdv_stats_t *stats) {
    if (!as) {
        return;
    }
    memset(as, 0, sizeof(*as));
    as->ring = ring;
    as->stats = stats;
    if (stats) {
        memset(stats, 0, sizeof(*stats));
    }
}

void cdv_asm_packet_ex(cdv_asm_t *as, const uint8_t *pkt, uint32_t len, int32_t fr_status) {
    if (!as) {
        return;
    }

    if (as->stats) {
        stat_inc(&as->stats->packets);
    }

    if (len == 0u || !pkt) {
        if (as->stats) {
            stat_inc(&as->stats->packets_empty);
        }
        uint32_t tidx = atomic_load_explicit(&as->trace_count, memory_order_relaxed);
        if (tidx < CDV_TRACE_CAPACITY) {
            uint32_t slot = atomic_fetch_add_explicit(&as->trace_count, 1u, memory_order_relaxed);
            if (slot < CDV_TRACE_CAPACITY) {
                as->trace[slot].len = 0u;
                as->trace[slot].hl = 0u;
                as->trace[slot].bmhi = 0u;
                as->trace[slot].fr_status = fr_status;
            }
        }
        return;
    }

    uint8_t hl = pkt[0];
    uint8_t bmhi = (len >= 2u) ? pkt[1] : 0u;

    uint32_t tidx = atomic_load_explicit(&as->trace_count, memory_order_relaxed);
    if (tidx < CDV_TRACE_CAPACITY) {
        uint32_t slot = atomic_fetch_add_explicit(&as->trace_count, 1u, memory_order_relaxed);
        if (slot < CDV_TRACE_CAPACITY) {
            as->trace[slot].len = len;
            as->trace[slot].hl = hl;
            as->trace[slot].bmhi = bmhi;
            as->trace[slot].fr_status = fr_status;
        }
    }

    if (hl < 2u || hl > len) {
        if (as->stats) {
            stat_inc(&as->stats->bad_headers);
        }
        return;
    }

    uint8_t fid = bmhi & CDV_UVC_HDR_FID;
    if (as->have_fid && fid != as->cur_fid) {
        if (as->stats) {
            stat_inc(&as->stats->fid_toggles);
        }
        if (as->cur_len > 0u || as->frame_corrupt || as->frame_overflow || as->frame_ring_full) {
            finalize_frame(as);
        }
    }
    as->have_fid = true;
    as->cur_fid = fid;

    if (bmhi & CDV_UVC_HDR_ERR) {
        if (as->stats) {
            stat_inc(&as->stats->uvc_err_bits);
        }
        as->frame_corrupt = true;
    }

    uint32_t plen = len - hl;
    if (plen > 0u) {
        if (as->stats) {
            atomic_fetch_add_explicit(&as->stats->bytes_payload, plen, memory_order_relaxed);
        }
        if (!as->cur_slot && !as->frame_ring_full) {
            as->cur_slot = cdv_ring_acquire_write(as->ring);
            if (!as->cur_slot) {
                as->frame_ring_full = true;
            }
        }
        uint8_t *dst = as->frame_ring_full ? as->scratch : as->cur_slot->data;
        if (as->cur_len + plen > CDV_DV_FRAME_MAX) {
            as->frame_overflow = true;
            uint32_t avail = CDV_DV_FRAME_MAX - as->cur_len;
            if (avail > 0u) {
                memcpy(dst + as->cur_len, pkt + hl, avail);
                as->cur_len = CDV_DV_FRAME_MAX;
            }
        } else {
            memcpy(dst + as->cur_len, pkt + hl, plen);
            as->cur_len += plen;
        }
    }

    if (bmhi & CDV_UVC_HDR_EOF) {
        if (as->cur_len > 0u || as->frame_corrupt || as->frame_overflow || as->frame_ring_full) {
            finalize_frame(as);
        }
    }
}

void cdv_asm_packet(cdv_asm_t *as, const uint8_t *pkt, uint32_t len) {
    cdv_asm_packet_ex(as, pkt, len, 0);
}

void cdv_asm_flush(cdv_asm_t *as) {
    if (!as) {
        return;
    }
    if (as->cur_len > 0u || as->frame_corrupt || as->frame_overflow || as->frame_ring_full) {
        finalize_frame(as);
    }
}

void cdv_stats_read(const cdv_stats_t *st, cdv_stats_snapshot_t *out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!st) {
        return;
    }
    out->frames_ok = atomic_load_explicit(&st->frames_ok, memory_order_relaxed);
    out->frames_pal = atomic_load_explicit(&st->frames_pal, memory_order_relaxed);
    out->frames_ntsc = atomic_load_explicit(&st->frames_ntsc, memory_order_relaxed);
    out->drop_ring_full = atomic_load_explicit(&st->drop_ring_full, memory_order_relaxed);
    out->drop_bad_size = atomic_load_explicit(&st->drop_bad_size, memory_order_relaxed);
    out->drop_corrupt = atomic_load_explicit(&st->drop_corrupt, memory_order_relaxed);
    out->drop_overflow = atomic_load_explicit(&st->drop_overflow, memory_order_relaxed);
    out->packet_errors = atomic_load_explicit(&st->packet_errors, memory_order_relaxed);
    out->uvc_err_bits = atomic_load_explicit(&st->uvc_err_bits, memory_order_relaxed);
}
