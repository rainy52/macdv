#ifndef CDV_UVC_H
#define CDV_UVC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Standard USB descriptor types */
#define CDV_USB_DESC_CONFIGURATION 0x02u
#define CDV_USB_DESC_INTERFACE     0x04u
#define CDV_USB_DESC_ENDPOINT      0x05u
#define CDV_USB_DESC_IAD           0x0Bu
#define CDV_USB_DESC_CS_INTERFACE  0x24u
#define CDV_USB_DESC_CS_ENDPOINT   0x25u

/* USB Video Class codes */
#define CDV_UVC_CC_VIDEO           0x0Eu
#define CDV_UVC_SC_UNDEFINED       0x00u
#define CDV_UVC_SC_VIDEOCONTROL    0x01u
#define CDV_UVC_SC_VIDEOSTREAMING  0x02u
#define CDV_UVC_SC_INTERFACE_COLL  0x03u

/* VideoControl class-specific interface descriptor subtypes */
#define CDV_UVC_VC_DESCRIPTOR_UNDEFINED 0x00u
#define CDV_UVC_VC_HEADER               0x01u

/* VideoStreaming class-specific interface descriptor subtypes */
#define CDV_UVC_VS_UNDEFINED            0x00u
#define CDV_UVC_VS_INPUT_HEADER         0x01u
#define CDV_UVC_VS_OUTPUT_HEADER        0x02u
#define CDV_UVC_VS_STILL_IMAGE_FRAME    0x03u
#define CDV_UVC_VS_FORMAT_UNCOMPRESSED  0x04u
#define CDV_UVC_VS_FRAME_UNCOMPRESSED   0x05u
#define CDV_UVC_VS_FORMAT_MJPEG         0x06u
#define CDV_UVC_VS_FRAME_MJPEG          0x07u
#define CDV_UVC_VS_FORMAT_DV_VENDOR_08  0x08u
#define CDV_UVC_VS_FORMAT_MPEG2TS       0x0Au
#define CDV_UVC_VS_FORMAT_DV            0x0Cu
#define CDV_UVC_VS_COLORFORMAT          0x0Du
#define CDV_UVC_VS_FORMAT_FRAME_BASED   0x10u
#define CDV_UVC_VS_FRAME_FRAME_BASED    0x11u
#define CDV_UVC_VS_FORMAT_STREAM_BASED  0x12u

/* UVC VideoStreaming control selectors */
#define CDV_UVC_VS_PROBE_CONTROL        0x01u
#define CDV_UVC_VS_COMMIT_CONTROL       0x02u

/* UVC Class-specific request codes */
#define CDV_UVC_REQ_SET_CUR             0x01u
#define CDV_UVC_REQ_GET_CUR             0x81u
#define CDV_UVC_REQ_GET_MIN             0x82u
#define CDV_UVC_REQ_GET_MAX             0x83u
#define CDV_UVC_REQ_GET_DEF             0x87u

/* Limits for fixed-size parsing */
#define CDV_UVC_MAX_INTERFACES          16u
#define CDV_UVC_MAX_ALTS                16u
#define CDV_UVC_MAX_ENDPOINTS           4u
#define CDV_UVC_MAX_FORMATS             16u

typedef struct {
    uint8_t  bEndpointAddress;
    uint8_t  bmAttributes;
    uint16_t wMaxPacketSize;
    uint8_t  bInterval;

    /* Decoded fields */
    bool     is_in;
    uint8_t  transfer_type;      /* 0=ctrl, 1=isoch, 2=bulk, 3=intr */
    uint8_t  sync_type;          /* (bmAttributes >> 2) & 3 */
    uint16_t max_packet_base;    /* wMaxPacketSize & 0x7FF */
    uint8_t  transactions_per_uf;/* 1 + ((wMaxPacketSize >> 11) & 3) */
    uint32_t bytes_per_interval; /* max_packet_base * transactions_per_uf */
} cdv_uvc_endpoint_t;

typedef struct {
    uint8_t            bAlternateSetting;
    uint8_t            bNumEndpoints;
    uint8_t            bInterfaceClass;
    uint8_t            bInterfaceSubClass;
    uint8_t            bInterfaceProtocol;
    uint8_t            iInterface;
    uint8_t            endpoint_count;
    cdv_uvc_endpoint_t endpoints[CDV_UVC_MAX_ENDPOINTS];
} cdv_uvc_alt_t;

typedef struct {
    bool     present;
    uint8_t  subtype;              /* 0x0C (spec) or 0x08 (vendor) or other format subtype */
    uint8_t  bFormatIndex;
    bool     is_dv;
    uint32_t dwMaxVideoFrameBufferSize;
    uint8_t  bFormatType;          /* raw byte: bits 0..6 = std, bit 7 = 0(50Hz)/1(60Hz) */
    uint8_t  dv_standard;          /* 0=SD-DV, 1=SDL-DV, 2=HD-DV */
    bool     is_60hz;              /* false=50Hz (PAL), true=60Hz (NTSC) */
    uint8_t  bNumFrameDescriptors; /* for non-DV formats */
} cdv_uvc_format_t;

typedef struct {
    uint8_t          bInterfaceNumber;
    uint8_t          bInterfaceClass;
    uint8_t          bInterfaceSubClass;
    uint8_t          bInterfaceProtocol;

    uint8_t          alt_count;
    cdv_uvc_alt_t    alts[CDV_UVC_MAX_ALTS];

    /* VideoStreaming Input Header info (if applicable) */
    bool             has_vs_input_header;
    uint8_t          vs_bNumFormats;
    uint8_t          vs_bEndpointAddress;
    uint8_t          vs_bmInfo;
    uint8_t          vs_bTerminalLink;

    /* Formats parsed under this VS interface */
    uint8_t          format_count;
    cdv_uvc_format_t formats[CDV_UVC_MAX_FORMATS];
} cdv_uvc_interface_t;

typedef struct {
    uint8_t             bConfigurationValue;
    uint16_t            wTotalLength;
    bool                has_vc_header;
    uint16_t            bcd_uvc;
    uint16_t            probe_size; /* 26 (1.0), 34 (1.1), 48 (1.5) */

    uint8_t             interface_count;
    cdv_uvc_interface_t interfaces[CDV_UVC_MAX_INTERFACES];

    bool                truncated_limits; /* set if fixed array capacity was exceeded */
} cdv_uvc_config_t;

int cdv_uvc_parse_config(const uint8_t *cfg, size_t len, cdv_uvc_config_t *out);

int cdv_uvc_find_dv(const cdv_uvc_config_t *cfg,
                    const cdv_uvc_interface_t **out_vs_intf,
                    const cdv_uvc_format_t **out_dv_fmt);

const char *cdv_uvc_format_name(uint8_t subtype);
const char *cdv_uvc_dv_type_str(uint8_t format_type, char *buf, size_t buflen);

#ifdef __cplusplus
}
#endif

#endif /* CDV_UVC_H */
