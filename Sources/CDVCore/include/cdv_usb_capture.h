#ifndef CDV_USB_CAPTURE_H
#define CDV_USB_CAPTURE_H

#include "cdv_assembler.h"
#include "cdv_ring.h"
#include "cdv_uvc.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t vid;
    uint16_t pid;
    uint32_t location_id;
    uint8_t  speed; /* 0=low, 1=full, 2=high, 3=super */
    char     vendor[128];
    char     product[128];
    char     serial[64];
    bool     has_vs;
    bool     has_dv;
} cdv_usb_device_info_t;

typedef struct {
    uint32_t location_id;       /* 0 = auto-select first DV device */
    int      force_alt;         /* -1 = auto */
    bool     allow_seize;       /* true = try USBInterfaceOpenSeize on kIOReturnExclusiveAccess */
    uint32_t ring_capacity;     /* 0 -> default 125 */
    uint32_t transfers_in_flight; /* 0 -> default 16, min 8 */
    uint32_t ms_per_transfer;   /* 0 -> default 8 */
    bool     verbose;
} cdv_capture_opts_t;

typedef struct {
    uint16_t bmHint;
    uint8_t  bFormatIndex;
    uint8_t  bFrameIndex;
    uint32_t dwFrameInterval;
    uint16_t wKeyFrameRate;
    uint16_t wPFrameRate;
    uint16_t wCompQuality;
    uint16_t wCompWindowSize;
    uint16_t wDelay;
    uint32_t dwMaxVideoFrameSize;
    uint32_t dwMaxPayloadTransferSize;
    uint32_t dwClockFrequency;
    uint8_t  bmFramingInfo;
    uint8_t  bPreferedVersion;
    uint8_t  bMinVersion;
    uint8_t  bMaxVersion;

    /* Selected interface/alt/pipe metadata */
    uint16_t probe_length;
    uint8_t  vs_interface_number;
    uint8_t  selected_alt;
    uint8_t  selected_pipe_ref;
    uint8_t  selected_ep_addr;
    uint32_t ep_bytes_per_interval;
    uint8_t  ep_interval;
    uint8_t  device_speed;
    uint32_t us_in_frame;
} cdv_probe_t;

typedef struct cdv_capture cdv_capture_t;

/* Enumerate all USB devices; returns count or -1 on error */
int cdv_usb_list(cdv_usb_device_info_t *out, int max);

/* Inspect a device by location_id (0 = first DV device, else first UVC-VS device) */
int cdv_usb_inspect(uint32_t location_id, FILE *out, bool raw);

/* Print exclusive access troubleshooting guide */
void cdv_usb_print_exclusive_help(FILE *out);

/* Open, negotiate EP0 probe/commit, select alt setting, allocate isoch pool */
cdv_capture_t *cdv_capture_open(const cdv_capture_opts_t *opts, char *err, size_t errlen);

/* Start / stop / close */
int cdv_capture_start(cdv_capture_t *cap);
void cdv_capture_stop(cdv_capture_t *cap);
void cdv_capture_close(cdv_capture_t *cap);

cdv_ring_t *cdv_capture_ring(cdv_capture_t *cap);
const cdv_stats_t *cdv_capture_stats(cdv_capture_t *cap);
const cdv_probe_t *cdv_capture_negotiated(cdv_capture_t *cap);
void cdv_capture_dump_trace(const cdv_capture_t *cap, FILE *out, uint32_t max_entries);

#ifdef __cplusplus
}
#endif

#endif /* CDV_USB_CAPTURE_H */
