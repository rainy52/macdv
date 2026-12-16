#include "cdv_core.h"

#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static _Atomic bool g_interrupted = false;

static void signal_handler(int sig) {
    (void)sig;
    atomic_store_explicit(&g_interrupted, true, memory_order_release);
}

static const char *short_speed(uint8_t s) {
    switch (s) {
    case 0u: return "Low";
    case 1u: return "Full";
    case 2u: return "High";
    case 3u: return "Super";
    case 4u: return "Super+";
    default: return "?";
    }
}

static void print_help(const char *prog) {
    printf("MacDV CLI (Stage 4) — USB UVC MiniDV capture, OpenDML AVI & MP4 converter\n\n");
    printf("Usage:\n");
    printf("  %s --list\n", prog);
    printf("  %s --inspect [--device SEL] [--raw]\n", prog);
    printf("  %s --probe [--device SEL] [--alt N] [--no-seize] [--verbose]\n", prog);
    printf("  %s --dump <file.dv> [--device SEL] [--frames N | --seconds S]\n", prog);
    printf("              [--alt N] [--no-seize] [--ring N] [--transfers N] [--verbose]\n");
    printf("  %s --avi <dir> [--prefix NAME] [--type 1|2] [--discontinuity SEC]\n", prog);
    printf("              [--max-frames N] [--qt-compat] [--device SEL] [--frames N | --seconds S]\n");
    printf("              [--alt N] [--no-seize] [--ring N] [--transfers N] [--verbose]\n");
    printf("  %s --convert <file_or_dir> [-r|--recursive] [--out <file_or_dir>]\n", prog);
    printf("              [--preset \"NAME\"] [--deinterlace auto|bob|standard|off]\n");
    printf("              [--codec auto|hevc|h264] [--aspect auto|4:3|16:9|original]\n");
    printf("              [--bitrate MBPS] [--audio-bitrate KBPS] [--on-exists skip|overwrite|rename]\n");
    printf("  %s --list-presets\n", prog);
    printf("  %s --repack-avi <file.dv> [--out-dir DIR] [--prefix NAME] [--type 1|2]\n", prog);
    printf("              [--discontinuity SEC] [--max-frames N] [--qt-compat]\n");
    printf("  %s --analyze <file.dv>\n", prog);
    printf("  %s --selftest\n", prog);
    printf("  %s --help\n\n", prog);
    printf("Device selector (SEL):\n");
    printf("  Index from --list (e.g. 0), VID:PID in hex (e.g. 04da:231b), or 0xLOCATIONID\n");
    printf("  Default: first device exposing UVC VS_FORMAT_DV.\n\n");
    printf("Examples:\n");
    printf("  %s --list\n", prog);
    printf("  %s --inspect --raw\n", prog);
    printf("  %s --analyze ~/Desktop/test.dv\n", prog);
    printf("  %s --avi ~/Desktop/macdv_test --prefix tape --discontinuity 1 --seconds 30 --verbose\n", prog);
    printf("  %s --convert ~/Desktop/macdv_test --recursive --preset \"Auto (Smart Recommended)\"\n", prog);
}

static int resolve_device_selector(const char *sel, uint32_t *out_loc) {
    if (!sel || sel[0] == '\0') {
        *out_loc = 0u;
        return 0;
    }

    cdv_usb_device_info_t devs[64];
    int n = cdv_usb_list(devs, 64);
    if (n < 0) {
        fprintf(stderr, "Error: failed to enumerate USB devices\n");
        return -1;
    }

    /* 0xLOCATIONID */
    if ((sel[0] == '0' && (sel[1] == 'x' || sel[1] == 'X'))) {
        char *endp = NULL;
        unsigned long loc = strtoul(sel, &endp, 16);
        if (endp && *endp == '\0' && loc != 0ul) {
            *out_loc = (uint32_t)loc;
            return 0;
        }
    }

    /* VVVV:PPPP */
    const char *colon = strchr(sel, ':');
    if (colon) {
        unsigned int vid = 0, pid = 0;
        if (sscanf(sel, "%x:%x", &vid, &pid) == 2) {
            for (int i = 0; i < n; i++) {
                if (devs[i].vid == (uint16_t)vid && devs[i].pid == (uint16_t)pid) {
                    *out_loc = devs[i].location_id;
                    return 0;
                }
            }
            fprintf(stderr, "Error: device %04X:%04X not found\n", vid, pid);
            return -1;
        }
    }

    /* Decimal index from --list */
    char *endp = NULL;
    long idx = strtol(sel, &endp, 10);
    if (endp && *endp == '\0' && idx >= 0 && idx < n) {
        *out_loc = devs[idx].location_id;
        return 0;
    }

    fprintf(stderr, "Error: invalid or unmatched --device selector '%s'\n", sel);
    return -1;
}

static int cmd_list(void) {
    cdv_usb_device_info_t devs[64];
    int n = cdv_usb_list(devs, 64);
    if (n < 0) {
        fprintf(stderr, "Error: failed to enumerate USB devices via IOKit\n");
        return 1;
    }
    if (n == 0) {
        printf("USB-устройства не найдены.\n");
        return 0;
    }

    int dv_count = 0;
    printf("%-3s  %-9s  %-10s  %-6s  %-20s  %-26s  %s\n",
           "Idx", "VID:PID", "Location", "Speed", "Vendor", "Product", "Tags");
    printf("---  ---------  ----------  ------  --------------------  --------------------------  ----------\n");
    for (int i = 0; i < n; i++) {
        const cdv_usb_device_info_t *d = &devs[i];
        char tags[32] = "";
        if (d->has_vs && d->has_dv) {
            snprintf(tags, sizeof(tags), "[UVC-VS] [DV]");
            dv_count++;
        } else if (d->has_vs) {
            snprintf(tags, sizeof(tags), "[UVC-VS]");
        }
        printf("%-3d  %04X:%04X  0x%08X  %-6s  %-20.20s  %-26.26s  %s\n",
               i,
               d->vid,
               d->pid,
               d->location_id,
               short_speed(d->speed),
               d->vendor[0] ? d->vendor : "-",
               d->product[0] ? d->product : "-",
               tags);
    }

    if (dv_count == 0) {
        printf("\nDV-устройства (UVC VS_FORMAT_DV) не найдены.\n");
    } else {
        printf("\nНайдено DV-устройств: %d\n", dv_count);
    }
    return 0;
}

static int cmd_probe(const cdv_capture_opts_t *opts) {
    char err[512] = {0};
    cdv_capture_t *cap = cdv_capture_open(opts, err, sizeof(err));
    if (!cap) {
        fprintf(stderr, "Probe failed: %s\n", err[0] ? err : "unknown error");
        return 1;
    }

    const cdv_probe_t *p = cdv_capture_negotiated(cap);
    printf("Probe/Commit succeeded:\n");
    printf("  VS Interface         : %u\n", p->vs_interface_number);
    printf("  Selected AltSetting  : %u\n", p->selected_alt);
    printf("  PipeRef / EP Addr    : %u / 0x%02X\n", p->selected_pipe_ref, p->selected_ep_addr);
    printf("  Bytes per interval   : %u (bInterval=%u, frameListTime=%u us)\n",
           p->ep_bytes_per_interval, p->ep_interval, p->us_in_frame);
    printf("  Probe Length         : %u bytes\n", p->probe_length);
    printf("  bFormatIndex         : %u\n", p->bFormatIndex);
    printf("  bFrameIndex          : %u\n", p->bFrameIndex);
    printf("  dwFrameInterval      : %u (100ns units)\n", p->dwFrameInterval);
    printf("  dwMaxVideoFrameSize  : %u bytes\n", p->dwMaxVideoFrameSize);
    printf("  dwMaxPayloadTransfer : %u bytes\n", p->dwMaxPayloadTransferSize);

    cdv_capture_close(cap);
    return 0;
}

static double monotonic_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static int cmd_dump(const char *path,
                    const cdv_capture_opts_t *opts,
                    uint64_t max_frames,
                    double max_seconds) {
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        fprintf(stderr, "Error: cannot open output file '%s': %s\n", path, strerror(errno));
        return 1;
    }

    static char io_buf[4u * 1024u * 1024u];
    setvbuf(fp, io_buf, _IOFBF, sizeof(io_buf));

    char err[512] = {0};
    cdv_capture_t *cap = cdv_capture_open(opts, err, sizeof(err));
    if (!cap) {
        fprintf(stderr, "Capture open failed: %s\n", err[0] ? err : "unknown error");
        fclose(fp);
        return 1;
    }

    const cdv_probe_t *p = cdv_capture_negotiated(cap);
    printf("Opened DV stream: VS intf=%u, alt=%u, pipe=%u (EP 0x%02X, %u B/interval), "
           "maxFrame=%u, maxPayload=%u\n",
           p->vs_interface_number,
           p->selected_alt,
           p->selected_pipe_ref,
           p->selected_ep_addr,
           p->ep_bytes_per_interval,
           p->dwMaxVideoFrameSize,
           p->dwMaxPayloadTransferSize);
    printf("Writing raw DV to: %s\n", path);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = signal_handler;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    atomic_store_explicit(&g_interrupted, false, memory_order_relaxed);

    if (cdv_capture_start(cap) != 0) {
        fprintf(stderr, "Capture start failed.\n");
        cdv_capture_close(cap);
        fclose(fp);
        return 1;
    }

    cdv_ring_t *ring = cdv_capture_ring(cap);
    const cdv_stats_t *st = cdv_capture_stats(cap);
    uint32_t ring_cap = cdv_ring_capacity(ring);

    double t_start = monotonic_sec();
    double t_last_print = t_start;
    uint64_t written_frames = 0u;
    uint64_t written_bytes = 0u;
    uint64_t last_bytes = 0u;
    bool write_error = false;
    struct timespec sleep_2ms = {0, 2000000L};

    while (!atomic_load_explicit(&g_interrupted, memory_order_acquire)) {
        if (max_frames > 0u && written_frames >= max_frames) {
            break;
        }
        double now = monotonic_sec();
        if (max_seconds > 0.0 && (now - t_start) >= max_seconds) {
            break;
        }

        const cdv_frame_slot_t *slot = cdv_ring_peek_read(ring);
        if (slot) {
            if (fwrite(slot->data, 1u, slot->size, fp) != slot->size) {
                fprintf(stderr, "\nWrite error to '%s': %s\n", path, strerror(errno));
                write_error = true;
                cdv_ring_release_read(ring);
                break;
            }
            written_frames++;
            written_bytes += slot->size;
            cdv_ring_release_read(ring);
            continue;
        }

        if (now - t_last_print >= 1.0) {
            double dt = now - t_last_print;
            double mbps = ((double)(written_bytes - last_bytes) / (1024.0 * 1024.0)) / dt;
            last_bytes = written_bytes;
            t_last_print = now;

            uint64_t ok = atomic_load_explicit(&st->frames_ok, memory_order_relaxed);
            uint64_t pal = atomic_load_explicit(&st->frames_pal, memory_order_relaxed);
            uint64_t ntsc = atomic_load_explicit(&st->frames_ntsc, memory_order_relaxed);
            uint64_t d_ring = atomic_load_explicit(&st->drop_ring_full, memory_order_relaxed);
            uint64_t d_size = atomic_load_explicit(&st->drop_bad_size, memory_order_relaxed);
            uint64_t d_corr = atomic_load_explicit(&st->drop_corrupt, memory_order_relaxed);
            uint64_t d_ovf = atomic_load_explicit(&st->drop_overflow, memory_order_relaxed);
            uint64_t pkt_err = atomic_load_explicit(&st->packet_errors, memory_order_relaxed);
            uint64_t uvc_err = atomic_load_explicit(&st->uvc_err_bits, memory_order_relaxed);
            uint32_t fill = cdv_ring_fill(ring);
            double fill_pct = ring_cap ? (100.0 * (double)fill / (double)ring_cap) : 0.0;
            const char *std_label = (pal >= ntsc && pal > 0u) ? "PAL" : ((ntsc > 0u) ? "NTSC" : "---");

            printf("[capture] ok=%llu written=%llu drop(ring=%llu,size=%llu,corrupt=%llu,ovf=%llu) "
                   "ring=%.0f%% %.2f MB/s %s pkt_err=%llu uvc_ERR=%llu\n",
                   ok, written_frames, d_ring, d_size, d_corr, d_ovf,
                   fill_pct, mbps, std_label, pkt_err, uvc_err);
            fflush(stdout);
        }

        nanosleep(&sleep_2ms, NULL);
    }

    cdv_capture_stop(cap);

    /* Drain remaining frames from ring buffer after stop/flush */
    while (!write_error) {
        const cdv_frame_slot_t *slot = cdv_ring_peek_read(ring);
        if (!slot) {
            break;
        }
        if (max_frames == 0u || written_frames < max_frames) {
            if (fwrite(slot->data, 1u, slot->size, fp) != slot->size) {
                fprintf(stderr, "Write error during drain: %s\n", strerror(errno));
                write_error = true;
            } else {
                written_frames++;
                written_bytes += slot->size;
            }
        }
        cdv_ring_release_read(ring);
    }

    if (fclose(fp) != 0) {
        fprintf(stderr, "Error closing file '%s': %s\n", path, strerror(errno));
        write_error = true;
    }

    double elapsed = monotonic_sec() - t_start;
    uint64_t ok = atomic_load_explicit(&st->frames_ok, memory_order_relaxed);
    uint64_t pkts = atomic_load_explicit(&st->packets, memory_order_relaxed);
    uint64_t pkts_empty = atomic_load_explicit(&st->packets_empty, memory_order_relaxed);
    uint64_t pkt_err = atomic_load_explicit(&st->packet_errors, memory_order_relaxed);
    uint64_t uvc_err = atomic_load_explicit(&st->uvc_err_bits, memory_order_relaxed);
    uint64_t bad_hdr = atomic_load_explicit(&st->bad_headers, memory_order_relaxed);
    uint64_t d_ring = atomic_load_explicit(&st->drop_ring_full, memory_order_relaxed);
    uint64_t d_size = atomic_load_explicit(&st->drop_bad_size, memory_order_relaxed);
    uint64_t d_corr = atomic_load_explicit(&st->drop_corrupt, memory_order_relaxed);
    uint64_t d_ovf = atomic_load_explicit(&st->drop_overflow, memory_order_relaxed);
    uint64_t resyncs = atomic_load_explicit(&st->isoch_resyncs, memory_order_relaxed);
    uint64_t sub_err = atomic_load_explicit(&st->isoch_submit_errors, memory_order_relaxed);

    printf("\n=== Capture Summary ===\n");
    printf("  File              : %s\n", path);
    printf("  Duration          : %.2f s\n", elapsed);
    printf("  Frames written    : %llu (%.2f MB)\n",
           written_frames, (double)written_bytes / (1024.0 * 1024.0));
    printf("  Assembler ok      : %llu (PAL=%llu, NTSC=%llu)\n",
           ok,
           atomic_load_explicit(&st->frames_pal, memory_order_relaxed),
           atomic_load_explicit(&st->frames_ntsc, memory_order_relaxed));
    printf("  Drops             : ring=%llu bad_size=%llu corrupt=%llu overflow=%llu\n",
           d_ring, d_size, d_corr, d_ovf);
    printf("  Packets           : total=%llu empty=%llu pkt_err=%llu uvc_ERR=%llu bad_hdr=%llu\n",
           pkts, pkts_empty, pkt_err, uvc_err, bad_hdr);
    printf("  Isoch             : resyncs=%llu submit_errors=%llu\n", resyncs, sub_err);
    printf("  Tip               : Open '%s' in VLC or QuickTime Player to verify video/audio.\n", path);

    if (opts->verbose) {
        cdv_capture_dump_trace(cap, stdout, 64u);
    }

    cdv_capture_close(cap);
    return write_error ? 1 : 0;
}

static const char *path_basename(const char *p) {
    if (!p) {
        return "";
    }
    const char *slash = strrchr(p, '/');
    return slash ? (slash + 1) : p;
}

static void format_tc(const cdv_dv_timecode_t *tc, char *buf, size_t len) {
    if (!tc->valid) {
        snprintf(buf, len, "--:--:--:--");
        return;
    }
    snprintf(buf, len, "%02u:%02u:%02u%c%02u",
             tc->hours, tc->minutes, tc->seconds, tc->drop_frame ? ';' : ':', tc->frames);
}

static void format_rec(const cdv_dv_recdate_t *rd,
                       const cdv_dv_rectime_t *rt,
                       char *buf,
                       size_t len) {
    if (!rd->valid || !rt->valid) {
        snprintf(buf, len, "----/--/-- --:--:--");
        return;
    }
    snprintf(buf, len, "%04u-%02u-%02u %02u:%02u:%02u",
             rd->year, rd->month, rd->day, rt->hours, rt->minutes, rt->seconds);
}

static int cmd_avi(const char *out_dir,
                   const char *prefix,
                   cdv_avi_type_t avi_type,
                   int64_t discontinuity_sec,
                   uint64_t split_max_frames,
                   bool qt_compat,
                   const cdv_capture_opts_t *opts,
                   uint64_t max_frames,
                   double max_seconds) {
    cdv_avi_session_opts_t sopts;
    memset(&sopts, 0, sizeof(sopts));
    sopts.output_dir = out_dir;
    sopts.prefix = prefix;
    sopts.avi_type = avi_type;
    sopts.discontinuity_sec = discontinuity_sec;
    sopts.max_frames = split_max_frames;
    sopts.qt_compat = qt_compat;

    cdv_avi_session_t *sess = cdv_avi_session_create(&sopts);
    if (!sess) {
        fprintf(stderr, "Error: cannot create AVI output directory '%s': %s\n",
                out_dir, strerror(errno));
        return 1;
    }

    char err[512] = {0};
    cdv_capture_t *cap = cdv_capture_open(opts, err, sizeof(err));
    if (!cap) {
        fprintf(stderr, "Capture open failed: %s\n", err[0] ? err : "unknown error");
        cdv_avi_session_close(sess);
        return 1;
    }

    const cdv_probe_t *p = cdv_capture_negotiated(cap);
    printf("Opened DV stream: VS intf=%u, alt=%u, pipe=%u (EP 0x%02X, %u B/interval)\n",
           p->vs_interface_number, p->selected_alt, p->selected_pipe_ref,
           p->selected_ep_addr, p->ep_bytes_per_interval);
    printf("Recording AVI Type-%d to '%s' (prefix='%s', discontinuity=%llds, split_max_frames=%llu)\n",
           (int)avi_type, out_dir, prefix, (long long)discontinuity_sec, split_max_frames);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = signal_handler;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    atomic_store_explicit(&g_interrupted, false, memory_order_relaxed);

    if (cdv_capture_start(cap) != 0) {
        fprintf(stderr, "Capture start failed.\n");
        cdv_capture_close(cap);
        cdv_avi_session_close(sess);
        return 1;
    }

    cdv_ring_t *ring = cdv_capture_ring(cap);
    const cdv_stats_t *st = cdv_capture_stats(cap);
    uint32_t ring_cap = cdv_ring_capacity(ring);

    double t_start = monotonic_sec();
    double t_last_print = t_start;
    uint64_t written_frames = 0u;
    bool write_error = false;
    cdv_dv_frame_info_t last_info;
    memset(&last_info, 0, sizeof(last_info));
    struct timespec sleep_2ms = {0, 2000000L};

    while (!atomic_load_explicit(&g_interrupted, memory_order_acquire)) {
        if (max_frames > 0u && written_frames >= max_frames) {
            break;
        }
        double now = monotonic_sec();
        if (max_seconds > 0.0 && (now - t_start) >= max_seconds) {
            break;
        }

        const cdv_frame_slot_t *slot = cdv_ring_peek_read(ring);
        if (slot) {
            cdv_dv_frame_info_t info;
            if (cdv_avi_session_push_frame(sess, slot->data, slot->size, &info) != 0) {
                fprintf(stderr, "\nError writing AVI frame.\n");
                write_error = true;
                cdv_ring_release_read(ring);
                break;
            }
            last_info = info;
            written_frames++;
            cdv_ring_release_read(ring);
            continue;
        }

        if (now - t_last_print >= 1.0) {
            t_last_print = now;
            uint64_t ok = atomic_load_explicit(&st->frames_ok, memory_order_relaxed);
            uint64_t d_ring = atomic_load_explicit(&st->drop_ring_full, memory_order_relaxed);
            uint64_t d_size = atomic_load_explicit(&st->drop_bad_size, memory_order_relaxed);
            uint64_t d_corr = atomic_load_explicit(&st->drop_corrupt, memory_order_relaxed);
            uint64_t d_ovf = atomic_load_explicit(&st->drop_overflow, memory_order_relaxed);
            uint32_t fill = cdv_ring_fill(ring);
            double fill_pct = ring_cap ? (100.0 * (double)fill / (double)ring_cap) : 0.0;

            char tc_str[24], rec_str[32];
            format_tc(&last_info.timecode, tc_str, sizeof(tc_str));
            format_rec(&last_info.rec_date, &last_info.rec_time, rec_str, sizeof(rec_str));
            const char *aspect_str = (last_info.aspect == CDV_ASPECT_16_9) ? "16:9" :
                                     ((last_info.aspect == CDV_ASPECT_4_3) ? "4:3" : "?");
            double file_mb = (double)cdv_avi_session_current_bytes(sess) / (1024.0 * 1024.0);

            printf("[avi] ok=%llu drop(r=%llu,s=%llu,c=%llu,o=%llu) ring=%.0f%% | "
                   "TC %s | %s | %s %uk/%ub | %s (%.1f MB)\n",
                   ok, d_ring, d_size, d_corr, d_ovf, fill_pct,
                   tc_str, rec_str, aspect_str,
                   last_info.audio.sample_rate / 1000u,
                   last_info.audio.quantization_bits,
                   path_basename(cdv_avi_session_current_path(sess)),
                   file_mb);
            fflush(stdout);
        }

        nanosleep(&sleep_2ms, NULL);
    }

    cdv_capture_stop(cap);

    while (!write_error) {
        const cdv_frame_slot_t *slot = cdv_ring_peek_read(ring);
        if (!slot) {
            break;
        }
        if (max_frames == 0u || written_frames < max_frames) {
            cdv_dv_frame_info_t info;
            if (cdv_avi_session_push_frame(sess, slot->data, slot->size, &info) != 0) {
                fprintf(stderr, "Error draining AVI frame.\n");
                write_error = true;
            } else {
                last_info = info;
                written_frames++;
            }
        }
        cdv_ring_release_read(ring);
    }

    uint64_t files_created = cdv_avi_session_files_created(sess);
    if (cdv_avi_session_close(sess) != 0) {
        write_error = true;
    }

    double elapsed = monotonic_sec() - t_start;
    printf("\n=== AVI Capture Summary ===\n");
    printf("  Output dir     : %s\n", out_dir);
    printf("  Files created  : %llu\n", files_created);
    printf("  Frames written : %llu (%.2f s)\n", written_frames, elapsed);
    printf("  Drops          : ring=%llu bad_size=%llu corrupt=%llu overflow=%llu\n",
           atomic_load_explicit(&st->drop_ring_full, memory_order_relaxed),
           atomic_load_explicit(&st->drop_bad_size, memory_order_relaxed),
           atomic_load_explicit(&st->drop_corrupt, memory_order_relaxed),
           atomic_load_explicit(&st->drop_overflow, memory_order_relaxed));

    if (opts->verbose) {
        cdv_capture_dump_trace(cap, stdout, 64u);
    }

    cdv_capture_close(cap);
    return write_error ? 1 : 0;
}

static int cmd_analyze(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "Error: cannot open '%s': %s\n", path, strerror(errno));
        return 1;
    }

    uint8_t *buf = (uint8_t *)malloc(CDV_DV_FRAME_PAL);
    if (!buf) {
        fclose(fp);
        return 1;
    }

    size_t hdr_read = fread(buf, 1u, 4u, fp);
    if (hdr_read < 4u) {
        fprintf(stderr, "Error: file '%s' is too small\n", path);
        free(buf);
        fclose(fp);
        return 1;
    }
    rewind(fp);

    bool first_pal = (buf[3] & 0x80u) != 0u;
    size_t frame_size = first_pal ? CDV_DV_FRAME_PAL : CDV_DV_FRAME_NTSC;

    uint64_t frame_idx = 0u;
    uint64_t valid_frames = 0u;
    uint64_t invalid_frames = 0u;
    uint64_t scenes = 0u;

    cdv_dv_frame_info_t first_info = {0}, last_info = {0};
    bool have_first = false;
    bool have_prev_ts = false;
    int64_t prev_ts = 0;

    while (fread(buf, 1u, frame_size, fp) == frame_size) {
        cdv_dv_frame_info_t info;
        if (cdv_dv_parse_frame(buf, frame_size, &info) == 0) {
            valid_frames++;
            if (!have_first) {
                first_info = info;
                have_first = true;
                scenes = 1u;
            }
            last_info = info;

            bool ts_ok = false;
            int64_t ts = cdv_dv_rec_timestamp(&info.rec_date, &info.rec_time, &ts_ok);
            if (ts_ok) {
                if (have_prev_ts) {
                    int64_t diff = ts - prev_ts;
                    if (diff < 0) diff = -diff;
                    if (diff > 1) {
                        scenes++;
                        char rec_str[32], tc_str[24];
                        format_rec(&info.rec_date, &info.rec_time, rec_str, sizeof(rec_str));
                        format_tc(&info.timecode, tc_str, sizeof(tc_str));
                        printf("  [scene #%llu] frame=%llu TC=%s Rec=%s (jump %llds)\n",
                               scenes, frame_idx, tc_str, rec_str, (long long)(ts - prev_ts));
                    }
                }
                prev_ts = ts;
                have_prev_ts = true;
            }
        } else {
            invalid_frames++;
        }
        frame_idx++;
    }

    free(buf);
    fclose(fp);

    if (!have_first) {
        fprintf(stderr, "No valid DV frames found in '%s'.\n", path);
        return 1;
    }

    char tc1[24], tc2[24], rec1[32], rec2[32];
    format_tc(&first_info.timecode, tc1, sizeof(tc1));
    format_tc(&last_info.timecode, tc2, sizeof(tc2));
    format_rec(&first_info.rec_date, &first_info.rec_time, rec1, sizeof(rec1));
    format_rec(&last_info.rec_date, &last_info.rec_time, rec2, sizeof(rec2));

    printf("=== DV File Analysis: %s ===\n", path);
    printf("  Standard     : %s (%ux%u)\n",
           (first_info.standard == CDV_STD_PAL) ? "PAL (25 fps)" : "NTSC (29.97 fps)",
           first_info.width, first_info.height);
    printf("  Aspect Ratio : %s\n",
           (first_info.aspect == CDV_ASPECT_16_9) ? "16:9" : "4:3");
    printf("  Audio        : %u Hz, %u-bit, %u ch (%u samples/frame, %s)\n",
           first_info.audio.sample_rate,
           first_info.audio.quantization_bits,
           first_info.audio.channels,
           first_info.audio.samples_per_frame,
           first_info.audio.locked ? "locked" : "unlocked");
    printf("  Frames       : valid=%llu invalid=%llu\n", valid_frames, invalid_frames);
    printf("  Timecode     : %s -> %s\n", tc1, tc2);
    printf("  RecDate/Time : %s -> %s\n", rec1, rec2);
    printf("  Scenes found : %llu\n", scenes);
    return 0;
}

static int cmd_convert(const char *dv_path,
                       const char *out_dir,
                       const char *prefix,
                       cdv_avi_type_t avi_type,
                       int64_t discontinuity_sec,
                       uint64_t split_max_frames,
                       bool qt_compat) {
    FILE *fp = fopen(dv_path, "rb");
    if (!fp) {
        fprintf(stderr, "Error: cannot open '%s': %s\n", dv_path, strerror(errno));
        return 1;
    }

    uint8_t *buf = (uint8_t *)malloc(CDV_DV_FRAME_PAL);
    if (!buf) {
        fclose(fp);
        return 1;
    }

    if (fread(buf, 1u, 4u, fp) < 4u) {
        fprintf(stderr, "Error: file '%s' is too small\n", dv_path);
        free(buf);
        fclose(fp);
        return 1;
    }
    rewind(fp);

    bool first_pal = (buf[3] & 0x80u) != 0u;
    size_t frame_size = first_pal ? CDV_DV_FRAME_PAL : CDV_DV_FRAME_NTSC;

    cdv_avi_session_opts_t sopts;
    memset(&sopts, 0, sizeof(sopts));
    sopts.output_dir = out_dir;
    sopts.prefix = prefix;
    sopts.avi_type = avi_type;
    sopts.discontinuity_sec = discontinuity_sec;
    sopts.max_frames = split_max_frames;
    sopts.qt_compat = qt_compat;

    cdv_avi_session_t *sess = cdv_avi_session_create(&sopts);
    if (!sess) {
        fprintf(stderr, "Error: cannot create output directory '%s': %s\n",
                out_dir, strerror(errno));
        free(buf);
        fclose(fp);
        return 1;
    }

    uint64_t ok_frames = 0u;
    uint64_t skipped_frames = 0u;
    bool err = false;

    while (fread(buf, 1u, frame_size, fp) == frame_size) {
        if (cdv_avi_session_push_frame(sess, buf, frame_size, NULL) == 0) {
            ok_frames++;
        } else {
            /* Ignore corrupted frames in raw .dv if any, unless write itself failed */
            cdv_dv_frame_info_t chk;
            if (cdv_dv_parse_frame(buf, frame_size, &chk) == 0) {
                err = true;
                break;
            }
            skipped_frames++;
        }
    }

    uint64_t files_created = cdv_avi_session_files_created(sess);
    if (cdv_avi_session_close(sess) != 0) {
        err = true;
    }

    free(buf);
    fclose(fp);

    printf("Converted '%s' -> '%s' (Type-%d, FourCC=%s): frames=%llu skipped=%llu files=%llu\n",
           dv_path,
           out_dir,
           (int)avi_type,
           qt_compat ? (first_pal ? "dvcp" : "dvc ") : "dvsd",
           ok_frames,
           skipped_frames,
           files_created);
    return err ? 1 : 0;
}

/* ---- Selftest ---- */

static void build_synthetic_uvc_config(uint8_t *buf, size_t *out_len, uint8_t dv_subtype) {
    size_t pos = 0u;
    /* Configuration descriptor (9) */
    uint8_t cfg[9] = {9, 2, 0, 0, 2, 1, 0, 0x80, 250};
    memcpy(&buf[pos], cfg, 9);
    pos += 9u;

    /* IAD (8) */
    uint8_t iad[8] = {8, 0x0B, 0, 2, 0x0E, 0x03, 0x00, 0};
    memcpy(&buf[pos], iad, 8);
    pos += 8u;

    /* Interface 0: VideoControl (9) */
    uint8_t vc_intf[9] = {9, 4, 0, 0, 0, 0x0E, 0x01, 0x00, 0};
    memcpy(&buf[pos], vc_intf, 9);
    pos += 9u;

    /* VC_HEADER (13): bcdUVC = 0x0110 */
    uint8_t vc_hdr[13] = {13, 0x24, 0x01, 0x10, 0x01, 13, 0, 0, 0, 0, 0, 1, 1};
    memcpy(&buf[pos], vc_hdr, 13);
    pos += 13u;

    /* Interface 1 Alt 0: VideoStreaming (9) */
    uint8_t vs_alt0[9] = {9, 4, 1, 0, 0, 0x0E, 0x02, 0x00, 0};
    memcpy(&buf[pos], vs_alt0, 9);
    pos += 9u;

    /* VS_INPUT_HEADER (14) */
    uint8_t vs_in[14] = {14, 0x24, 0x01, 1, 23, 0, 0x81, 0, 2, 0, 0, 0, 1, 0};
    memcpy(&buf[pos], vs_in, 14);
    pos += 14u;

    /* VS_FORMAT_DV (9): bFormatIndex=1, maxFrame=144000 (0x00023280), bFormatType=0x00 (SD-DV 50Hz PAL) */
    uint8_t dv_fmt[9] = {9, 0x24, dv_subtype, 1, 0x80, 0x32, 0x02, 0x00, 0x00};
    memcpy(&buf[pos], dv_fmt, 9);
    pos += 9u;

    /* Interface 1 Alt 1: 1024 B/interval */
    uint8_t vs_alt1[9] = {9, 4, 1, 1, 1, 0x0E, 0x02, 0x00, 0};
    uint8_t ep1[7]     = {7, 5, 0x81, 0x05, 0x00, 0x04, 1}; /* wMaxPacketSize = 0x0400 (1024x1) */
    memcpy(&buf[pos], vs_alt1, 9); pos += 9u;
    memcpy(&buf[pos], ep1, 7);     pos += 7u;

    /* Interface 1 Alt 2: 2048 B/interval (1024 x 2) */
    uint8_t vs_alt2[9] = {9, 4, 1, 2, 1, 0x0E, 0x02, 0x00, 0};
    uint8_t ep2[7]     = {7, 5, 0x81, 0x05, 0x00, 0x0C, 1}; /* wMaxPacketSize = 0x0C00 (1024x2) */
    memcpy(&buf[pos], vs_alt2, 9); pos += 9u;
    memcpy(&buf[pos], ep2, 7);     pos += 7u;

    /* Interface 1 Alt 3: 3072 B/interval (1024 x 3) */
    uint8_t vs_alt3[9] = {9, 4, 1, 3, 1, 0x0E, 0x02, 0x00, 0};
    uint8_t ep3[7]     = {7, 5, 0x81, 0x05, 0x00, 0x14, 1}; /* wMaxPacketSize = 0x1400 (1024x3) */
    memcpy(&buf[pos], vs_alt3, 9); pos += 9u;
    memcpy(&buf[pos], ep3, 7);     pos += 7u;

    buf[2] = (uint8_t)(pos & 0xFFu);
    buf[3] = (uint8_t)((pos >> 8) & 0xFFu);
    *out_len = pos;
}

static void fill_synthetic_dv_frame(uint8_t *buf, uint32_t size, bool pal, uint8_t seed) {
    for (uint32_t i = 0; i < size; i++) {
        buf[i] = (uint8_t)((i + seed) & 0xFFu);
    }
    /* DIF header block 0: SCT=0 (0x1F), Dseq=0 (0x07), DBN=0x00, DSF bit7 = pal?1:0 */
    buf[0] = 0x1Fu;
    buf[1] = 0x07u;
    buf[2] = 0x00u;
    buf[3] = pal ? 0x80u : 0x00u;
}

static void feed_frame_as_uvc_packets(cdv_asm_t *as,
                                      const uint8_t *frame,
                                      uint32_t size,
                                      uint8_t fid,
                                      bool inject_err,
                                      bool use_eof) {
    uint8_t pkt[3072];
    uint32_t off = 0u;
    uint32_t chunk_sizes[4] = {1022u, 2000u, 512u, 3058u};
    int ci = 0;
    bool first = true;

    while (off < size) {
        uint32_t chunk = chunk_sizes[ci % 4];
        ci++;
        if (chunk > size - off) {
            chunk = size - off;
        }
        uint8_t hl = (first && (fid & 1u)) ? 12u : 2u;
        first = false;
        uint8_t bmhi = fid & 1u;
        if (inject_err && off > 0u && off < chunk * 2u) {
            bmhi |= CDV_UVC_HDR_ERR;
        }
        if (use_eof && off + chunk == size) {
            bmhi |= CDV_UVC_HDR_EOF;
        }
        memset(pkt, 0, hl);
        pkt[0] = hl;
        pkt[1] = bmhi;
        memcpy(pkt + hl, frame + off, chunk);
        cdv_asm_packet(as, pkt, hl + chunk);
        off += chunk;
    }
}

static int cmd_selftest(void) {
    int failures = 0;

    /* Test 1: UVC descriptor parser (0x0C and 0x08) */
    uint8_t raw_cfg[256];
    size_t raw_len = 0u;
    uint8_t subtypes[2] = {CDV_UVC_VS_FORMAT_DV, CDV_UVC_VS_FORMAT_DV_VENDOR_08};

    for (int s = 0; s < 2; s++) {
        build_synthetic_uvc_config(raw_cfg, &raw_len, subtypes[s]);
        cdv_uvc_config_t cfg;
        int rc = cdv_uvc_parse_config(raw_cfg, raw_len, &cfg);
        const cdv_uvc_interface_t *vs = NULL;
        const cdv_uvc_format_t *dv = NULL;
        int frc = cdv_uvc_find_dv(&cfg, &vs, &dv);

        bool ok = (rc == 0 && frc == 0 &&
                   cfg.has_vc_header && cfg.bcd_uvc == 0x0110u && cfg.probe_size == 34u &&
                   vs != NULL && vs->bInterfaceNumber == 1u && vs->alt_count == 4u &&
                   vs->alts[3].endpoints[0].max_packet_base == 1024u &&
                   vs->alts[3].endpoints[0].transactions_per_uf == 3u &&
                   vs->alts[3].endpoints[0].bytes_per_interval == 3072u &&
                   dv != NULL && dv->subtype == subtypes[s] && dv->bFormatIndex == 1u &&
                   dv->dwMaxVideoFrameBufferSize == 144000u && !dv->is_60hz);
        printf("[selftest] UVC parser (subtype 0x%02X): %s\n", subtypes[s], ok ? "PASS" : "FAIL");
        if (!ok) {
            failures++;
        }
    }

    /* Test 1b: Malformed descriptor safety */
    {
        uint8_t bad_cfg[12] = {9, 2, 12, 0, 1, 1, 0, 0x80, 50, 99, 4, 0};
        cdv_uvc_config_t cfg;
        bool ok = (cdv_uvc_parse_config(bad_cfg, sizeof(bad_cfg), &cfg) == -1);
        printf("[selftest] UVC parser malformed bounds: %s\n", ok ? "PASS" : "FAIL");
        if (!ok) {
            failures++;
        }
    }

    /* Test 2: Assembler + Ring Buffer (PAL, NTSC, ERR corrupt, bad size, data equality) */
    uint8_t *pal_ref = (uint8_t *)malloc(CDV_DV_FRAME_PAL);
    uint8_t *ntsc_ref = (uint8_t *)malloc(CDV_DV_FRAME_NTSC);
    uint8_t *bad_ref = (uint8_t *)malloc(80000u);
    if (!pal_ref || !ntsc_ref || !bad_ref) {
        free(pal_ref);
        free(ntsc_ref);
        free(bad_ref);
        return 1;
    }

    fill_synthetic_dv_frame(pal_ref, CDV_DV_FRAME_PAL, true, 0x11u);
    fill_synthetic_dv_frame(ntsc_ref, CDV_DV_FRAME_NTSC, false, 0x37u);
    fill_synthetic_dv_frame(bad_ref, 80000u, true, 0x55u);

    cdv_ring_t *ring = cdv_ring_create(4u);
    cdv_stats_t stats;
    cdv_asm_t as;
    cdv_asm_init(&as, ring, &stats);

    /* Frame 1: PAL valid (FID=0, EOF=1) */
    feed_frame_as_uvc_packets(&as, pal_ref, CDV_DV_FRAME_PAL, 0u, false, true);
    /* Frame 2: Corrupt via ERR (FID=1, no EOF -> flushed by next FID toggle) */
    feed_frame_as_uvc_packets(&as, pal_ref, CDV_DV_FRAME_PAL, 1u, true, false);
    /* Frame 3: Bad size 80000 B (FID=0, EOF=1) */
    feed_frame_as_uvc_packets(&as, bad_ref, 80000u, 0u, false, true);
    /* Frame 4: NTSC valid (FID=1, no EOF -> flushed explicitly) */
    feed_frame_as_uvc_packets(&as, ntsc_ref, CDV_DV_FRAME_NTSC, 1u, false, false);
    cdv_asm_flush(&as);

    uint64_t f_ok = atomic_load_explicit(&stats.frames_ok, memory_order_relaxed);
    uint64_t f_pal = atomic_load_explicit(&stats.frames_pal, memory_order_relaxed);
    uint64_t f_ntsc = atomic_load_explicit(&stats.frames_ntsc, memory_order_relaxed);
    uint64_t f_corr = atomic_load_explicit(&stats.drop_corrupt, memory_order_relaxed);
    uint64_t f_bad = atomic_load_explicit(&stats.drop_bad_size, memory_order_relaxed);

    const cdv_frame_slot_t *s0 = cdv_ring_peek_read(ring);
    bool eq0 = (s0 && s0->size == CDV_DV_FRAME_PAL &&
                (s0->flags & CDV_FRAME_FLAG_PAL) &&
                memcmp(s0->data, pal_ref, CDV_DV_FRAME_PAL) == 0);
    if (s0) cdv_ring_release_read(ring);

    const cdv_frame_slot_t *s1 = cdv_ring_peek_read(ring);
    bool eq1 = (s1 && s1->size == CDV_DV_FRAME_NTSC &&
                (s1->flags & CDV_FRAME_FLAG_NTSC) &&
                memcmp(s1->data, ntsc_ref, CDV_DV_FRAME_NTSC) == 0);
    if (s1) cdv_ring_release_read(ring);

    bool empty_after = (cdv_ring_peek_read(ring) == NULL);

    bool asm_ok = (f_ok == 2u && f_pal == 1u && f_ntsc == 1u &&
                   f_corr == 1u && f_bad == 1u && eq0 && eq1 && empty_after);
    printf("[selftest] Assembler + Ring (ok=2, corrupt=1, bad_size=1, memcmp): %s\n",
           asm_ok ? "PASS" : "FAIL");
    if (!asm_ok) {
        fprintf(stderr, "  details: ok=%llu pal=%llu ntsc=%llu corr=%llu bad=%llu eq0=%d eq1=%d empty=%d\n",
                f_ok, f_pal, f_ntsc, f_corr, f_bad, eq0, eq1, empty_after);
        failures++;
    }

    /* Test 3: Ring overflow (capacity 4, push 5 frames without reading) */
    cdv_asm_init(&as, ring, &stats);
    for (int i = 0; i < 5; i++) {
        feed_frame_as_uvc_packets(&as, pal_ref, CDV_DV_FRAME_PAL, (uint8_t)(i & 1), false, true);
    }
    uint64_t ov_ok = atomic_load_explicit(&stats.frames_ok, memory_order_relaxed);
    uint64_t ov_drop = atomic_load_explicit(&stats.drop_ring_full, memory_order_relaxed);
    uint32_t ov_fill = cdv_ring_fill(ring);
    bool ov_pass = (ov_ok == 4u && ov_drop == 1u && ov_fill == 4u);
    printf("[selftest] Ring overflow (drop_ring_full=1): %s\n", ov_pass ? "PASS" : "FAIL");
    if (!ov_pass) {
        fprintf(stderr, "  details: ok=%llu drop_ring_full=%llu fill=%u\n", ov_ok, ov_drop, ov_fill);
        failures++;
    }

    cdv_ring_destroy(ring);
    free(pal_ref);
    free(ntsc_ref);
    free(bad_ref);

    return (failures == 0) ? 0 : 1;
}

int cdv_cli_legacy_main(int argc, char **argv) {
    optind = 1;
    opterr = 1;
    bool do_list = false;
    bool do_inspect = false;
    bool do_probe = false;
    bool do_selftest = false;
    bool do_raw = false;
    bool do_verbose = false;
    const char *dump_path = NULL;
    const char *avi_dir = NULL;
    const char *analyze_path = NULL;
    const char *convert_path = NULL;
    const char *out_dir = ".";
    const char *avi_prefix = "dv";
    int avi_type_num = 2;
    int64_t discontinuity_sec = 1;
    uint64_t split_max_frames = 0u;
    bool qt_compat = false;
    const char *device_sel = NULL;
    uint64_t max_frames = 0u;
    double max_seconds = 0.0;
    int force_alt = -1;
    bool allow_seize = true;
    uint32_t ring_cap = 125u;
    uint32_t transfers = 16u;

    static const struct option long_opts[] = {
        {"list",          no_argument,       NULL, 'l'},
        {"inspect",       no_argument,       NULL, 'i'},
        {"probe",         no_argument,       NULL, 'p'},
        {"dump",          required_argument, NULL, 'd'},
        {"avi",           required_argument, NULL, 'A'},
        {"analyze",       required_argument, NULL, 'z'},
        {"repack-avi",    required_argument, NULL, 'c'},
        {"out-dir",       required_argument, NULL, 'O'},
        {"prefix",        required_argument, NULL, 'P'},
        {"type",          required_argument, NULL, 'Y'},
        {"discontinuity", required_argument, NULL, 'C'},
        {"max-frames",    required_argument, NULL, 'M'},
        {"qt-compat",     no_argument,       NULL, 'Q'},
        {"selftest",      no_argument,       NULL, 'T'},
        {"device",        required_argument, NULL, 'D'},
        {"raw",           no_argument,       NULL, 'r'},
        {"frames",        required_argument, NULL, 'f'},
        {"seconds",       required_argument, NULL, 's'},
        {"alt",           required_argument, NULL, 'a'},
        {"no-seize",      no_argument,       NULL, 'N'},
        {"ring",          required_argument, NULL, 'R'},
        {"transfers",     required_argument, NULL, 't'},
        {"verbose",       no_argument,       NULL, 'v'},
        {"help",          no_argument,       NULL, 'h'},
        {NULL,            0,                 NULL, 0}
    };

    int ch;
    while ((ch = getopt_long(argc, argv, "lipd:A:z:c:O:P:Y:C:M:QTD:rf:s:a:NR:t:vh", long_opts, NULL)) != -1) {
        switch (ch) {
        case 'l': do_list = true; break;
        case 'i': do_inspect = true; break;
        case 'p': do_probe = true; break;
        case 'd': dump_path = optarg; break;
        case 'A': avi_dir = optarg; break;
        case 'z': analyze_path = optarg; break;
        case 'c': convert_path = optarg; break;
        case 'O': out_dir = optarg; break;
        case 'P': avi_prefix = optarg; break;
        case 'Y': avi_type_num = (int)strtol(optarg, NULL, 10); break;
        case 'C': discontinuity_sec = (int64_t)strtoll(optarg, NULL, 10); break;
        case 'M': split_max_frames = strtoull(optarg, NULL, 10); break;
        case 'Q': qt_compat = true; break;
        case 'T': do_selftest = true; break;
        case 'D': device_sel = optarg; break;
        case 'r': do_raw = true; break;
        case 'f': max_frames = strtoull(optarg, NULL, 10); break;
        case 's': max_seconds = strtod(optarg, NULL); break;
        case 'a': force_alt = (int)strtol(optarg, NULL, 10); break;
        case 'N': allow_seize = false; break;
        case 'R': ring_cap = (uint32_t)strtoul(optarg, NULL, 10); break;
        case 't': transfers = (uint32_t)strtoul(optarg, NULL, 10); break;
        case 'v': do_verbose = true; break;
        case 'h':
            print_help(argv[0]);
            return 0;
        default:
            print_help(argv[0]);
            return 2;
        }
    }

    int mode_count = (int)do_list + (int)do_inspect + (int)do_probe +
                     (int)(dump_path != NULL) + (int)(avi_dir != NULL) +
                     (int)(analyze_path != NULL) + (int)(convert_path != NULL) +
                     (int)do_selftest;
    if (mode_count == 0) {
        print_help(argv[0]);
        return 0;
    }
    if (mode_count > 1) {
        fprintf(stderr, "Error: specify only one primary mode (--list, --inspect, --probe, --dump, --avi, --analyze, --repack-avi, --selftest)\n");
        return 2;
    }

    if (do_selftest) {
        return cmd_selftest();
    }
    if (analyze_path) {
        return cmd_analyze(analyze_path);
    }
    if (convert_path) {
        if (avi_type_num != 1 && avi_type_num != 2) {
            fprintf(stderr, "Error: --type must be 1 or 2\n");
            return 2;
        }
        cdv_avi_type_t atype = (avi_type_num == 1) ? CDV_AVI_TYPE1 : CDV_AVI_TYPE2;
        return cmd_convert(convert_path, out_dir, avi_prefix, atype,
                           discontinuity_sec, split_max_frames, qt_compat);
    }
    if (do_list) {
        return cmd_list();
    }

    uint32_t location_id = 0u;
    if (resolve_device_selector(device_sel, &location_id) != 0) {
        return 1;
    }

    if (do_inspect) {
        return (cdv_usb_inspect(location_id, stdout, do_raw) == 0) ? 0 : 1;
    }

    cdv_capture_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.location_id = location_id;
    opts.force_alt = force_alt;
    opts.allow_seize = allow_seize;
    opts.ring_capacity = ring_cap;
    opts.transfers_in_flight = transfers;
    opts.ms_per_transfer = 8u;
    opts.verbose = do_verbose;

    if (do_probe) {
        return cmd_probe(&opts);
    }
    if (avi_dir) {
        if (avi_type_num != 1 && avi_type_num != 2) {
            fprintf(stderr, "Error: --type must be 1 or 2\n");
            return 2;
        }
        cdv_avi_type_t atype = (avi_type_num == 1) ? CDV_AVI_TYPE1 : CDV_AVI_TYPE2;
        return cmd_avi(avi_dir, avi_prefix, atype, discontinuity_sec, split_max_frames,
                       qt_compat, &opts, max_frames, max_seconds);
    }

    return cmd_dump(dump_path, &opts, max_frames, max_seconds);
}
