#include "cdv_uvc.h"
#include <stdio.h>
#include <string.h>

static uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8);
}

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static cdv_uvc_interface_t *find_or_add_interface(cdv_uvc_config_t *out, uint8_t intf_num) {
    for (uint8_t i = 0; i < out->interface_count; i++) {
        if (out->interfaces[i].bInterfaceNumber == intf_num) {
            return &out->interfaces[i];
        }
    }
    if (out->interface_count >= CDV_UVC_MAX_INTERFACES) {
        out->truncated_limits = true;
        return NULL;
    }
    cdv_uvc_interface_t *intf = &out->interfaces[out->interface_count++];
    intf->bInterfaceNumber = intf_num;
    return intf;
}

static cdv_uvc_alt_t *find_or_add_alt(cdv_uvc_config_t *out,
                                      cdv_uvc_interface_t *intf,
                                      uint8_t alt_num) {
    for (uint8_t i = 0; i < intf->alt_count; i++) {
        if (intf->alts[i].bAlternateSetting == alt_num) {
            return &intf->alts[i];
        }
    }
    if (intf->alt_count >= CDV_UVC_MAX_ALTS) {
        out->truncated_limits = true;
        return NULL;
    }
    cdv_uvc_alt_t *alt = &intf->alts[intf->alt_count++];
    alt->bAlternateSetting = alt_num;
    return alt;
}

int cdv_uvc_parse_config(const uint8_t *cfg, size_t len, cdv_uvc_config_t *out) {
    if (!cfg || !out || len < 9u) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    out->probe_size = 26u; /* safe UVC 1.0 default if VC_HEADER is absent */

    size_t parse_len = len;
    if (cfg[1] == CDV_USB_DESC_CONFIGURATION && cfg[0] >= 9u) {
        out->wTotalLength = read_le16(&cfg[2]);
        out->bConfigurationValue = cfg[5];
        if (out->wTotalLength >= 9u && (size_t)out->wTotalLength < parse_len) {
            parse_len = (size_t)out->wTotalLength;
        }
    }

    cdv_uvc_interface_t *cur_intf = NULL;
    cdv_uvc_alt_t *cur_alt = NULL;
    size_t off = 0;

    while (off < parse_len) {
        if (off + 2u > parse_len) {
            return -1;
        }
        uint8_t bLength = cfg[off];
        uint8_t bDescriptorType = cfg[off + 1u];

        if (bLength < 2u || off + (size_t)bLength > parse_len) {
            return -1;
        }

        const uint8_t *d = &cfg[off];

        switch (bDescriptorType) {
        case CDV_USB_DESC_INTERFACE:
            if (bLength >= 9u) {
                uint8_t intf_num = d[2];
                uint8_t alt_num = d[3];
                cur_intf = find_or_add_interface(out, intf_num);
                cur_alt = NULL;
                if (cur_intf) {
                    if (cur_intf->alt_count == 0u) {
                        cur_intf->bInterfaceClass = d[5];
                        cur_intf->bInterfaceSubClass = d[6];
                        cur_intf->bInterfaceProtocol = d[7];
                    }
                    cur_alt = find_or_add_alt(out, cur_intf, alt_num);
                    if (cur_alt) {
                        cur_alt->bNumEndpoints = d[4];
                        cur_alt->bInterfaceClass = d[5];
                        cur_alt->bInterfaceSubClass = d[6];
                        cur_alt->bInterfaceProtocol = d[7];
                        cur_alt->iInterface = d[8];
                    }
                }
            }
            break;

        case CDV_USB_DESC_ENDPOINT:
            if (bLength >= 7u && cur_alt) {
                if (cur_alt->endpoint_count < CDV_UVC_MAX_ENDPOINTS) {
                    cdv_uvc_endpoint_t *ep = &cur_alt->endpoints[cur_alt->endpoint_count++];
                    ep->bEndpointAddress = d[2];
                    ep->bmAttributes = d[3];
                    ep->wMaxPacketSize = read_le16(&d[4]);
                    ep->bInterval = d[6];

                    ep->is_in = (ep->bEndpointAddress & 0x80u) != 0u;
                    ep->transfer_type = ep->bmAttributes & 0x03u;
                    ep->sync_type = (ep->bmAttributes >> 2) & 0x03u;
                    ep->max_packet_base = ep->wMaxPacketSize & 0x07FFu;
                    ep->transactions_per_uf = (uint8_t)(1u + ((ep->wMaxPacketSize >> 11) & 0x03u));
                    ep->bytes_per_interval =
                        (uint32_t)ep->max_packet_base * (uint32_t)ep->transactions_per_uf;
                } else {
                    out->truncated_limits = true;
                }
            }
            break;

        case CDV_USB_DESC_CS_INTERFACE:
            if (bLength >= 3u && cur_intf && cur_intf->bInterfaceClass == CDV_UVC_CC_VIDEO) {
                uint8_t subtype = d[2];
                if (cur_intf->bInterfaceSubClass == CDV_UVC_SC_VIDEOCONTROL) {
                    if (subtype == CDV_UVC_VC_HEADER && bLength >= 12u) {
                        out->has_vc_header = true;
                        out->bcd_uvc = read_le16(&d[3]);
                        if (out->bcd_uvc >= 0x0150u) {
                            out->probe_size = 48u;
                        } else if (out->bcd_uvc >= 0x0110u) {
                            out->probe_size = 34u;
                        } else {
                            out->probe_size = 26u;
                        }
                    }
                } else if (cur_intf->bInterfaceSubClass == CDV_UVC_SC_VIDEOSTREAMING) {
                    if (subtype == CDV_UVC_VS_INPUT_HEADER && bLength >= 13u) {
                        cur_intf->has_vs_input_header = true;
                        cur_intf->vs_bNumFormats = d[3];
                        cur_intf->vs_bEndpointAddress = d[6];
                        cur_intf->vs_bmInfo = d[7];
                        cur_intf->vs_bTerminalLink = d[8];
                    } else if ((subtype == CDV_UVC_VS_FORMAT_DV ||
                                subtype == CDV_UVC_VS_FORMAT_DV_VENDOR_08) &&
                               bLength == 9u) {
                        if (cur_intf->format_count < CDV_UVC_MAX_FORMATS) {
                            cdv_uvc_format_t *fmt = &cur_intf->formats[cur_intf->format_count++];
                            fmt->present = true;
                            fmt->subtype = subtype;
                            fmt->is_dv = true;
                            fmt->bFormatIndex = d[3];
                            fmt->dwMaxVideoFrameBufferSize = read_le32(&d[4]);
                            fmt->bFormatType = d[8];
                            fmt->dv_standard = fmt->bFormatType & 0x7Fu;
                            fmt->is_60hz = (fmt->bFormatType & 0x80u) != 0u;
                        } else {
                            out->truncated_limits = true;
                        }
                    } else if (subtype == CDV_UVC_VS_FORMAT_UNCOMPRESSED ||
                               subtype == CDV_UVC_VS_FORMAT_MJPEG ||
                               subtype == CDV_UVC_VS_FORMAT_MPEG2TS ||
                               subtype == CDV_UVC_VS_FORMAT_FRAME_BASED ||
                               subtype == CDV_UVC_VS_FORMAT_STREAM_BASED) {
                        if (bLength >= 5u) {
                            if (cur_intf->format_count < CDV_UVC_MAX_FORMATS) {
                                cdv_uvc_format_t *fmt = &cur_intf->formats[cur_intf->format_count++];
                                fmt->present = true;
                                fmt->subtype = subtype;
                                fmt->is_dv = false;
                                fmt->bFormatIndex = d[3];
                                fmt->bNumFrameDescriptors = d[4];
                            } else {
                                out->truncated_limits = true;
                            }
                        }
                    }
                }
            }
            break;

        case CDV_USB_DESC_IAD:
        default:
            break;
        }

        off += bLength;
    }

    return 0;
}

int cdv_uvc_find_dv(const cdv_uvc_config_t *cfg,
                    const cdv_uvc_interface_t **out_vs_intf,
                    const cdv_uvc_format_t **out_dv_fmt) {
    if (!cfg) {
        return -1;
    }

    /* Prefer spec subtype 0x0C first, then vendor 0x08 */
    for (int pass = 0; pass < 2; pass++) {
        uint8_t wanted = (pass == 0) ? CDV_UVC_VS_FORMAT_DV : CDV_UVC_VS_FORMAT_DV_VENDOR_08;
        for (uint8_t i = 0; i < cfg->interface_count; i++) {
            const cdv_uvc_interface_t *intf = &cfg->interfaces[i];
            if (intf->bInterfaceClass != CDV_UVC_CC_VIDEO ||
                intf->bInterfaceSubClass != CDV_UVC_SC_VIDEOSTREAMING) {
                continue;
            }
            for (uint8_t f = 0; f < intf->format_count; f++) {
                const cdv_uvc_format_t *fmt = &intf->formats[f];
                if (fmt->present && fmt->is_dv && fmt->subtype == wanted) {
                    if (out_vs_intf) {
                        *out_vs_intf = intf;
                    }
                    if (out_dv_fmt) {
                        *out_dv_fmt = fmt;
                    }
                    return 0;
                }
            }
        }
    }

    return -1;
}

const char *cdv_uvc_format_name(uint8_t subtype) {
    switch (subtype) {
    case CDV_UVC_VS_FORMAT_UNCOMPRESSED: return "VS_FORMAT_UNCOMPRESSED";
    case CDV_UVC_VS_FORMAT_MJPEG:        return "VS_FORMAT_MJPEG";
    case CDV_UVC_VS_FORMAT_DV_VENDOR_08: return "VS_FORMAT_DV (vendor 0x08)";
    case CDV_UVC_VS_FORMAT_MPEG2TS:      return "VS_FORMAT_MPEG2TS";
    case CDV_UVC_VS_FORMAT_DV:           return "VS_FORMAT_DV (0x0C)";
    case CDV_UVC_VS_FORMAT_FRAME_BASED:  return "VS_FORMAT_FRAME_BASED";
    case CDV_UVC_VS_FORMAT_STREAM_BASED: return "VS_FORMAT_STREAM_BASED";
    default:                             return "VS_FORMAT_UNKNOWN";
    }
}

const char *cdv_uvc_dv_type_str(uint8_t format_type, char *buf, size_t buflen) {
    if (!buf || buflen == 0u) {
        return "";
    }
    uint8_t std = format_type & 0x7Fu;
    bool is_60hz = (format_type & 0x80u) != 0u;
    const char *std_str = "Reserved";
    switch (std) {
    case 0u: std_str = "SD-DV"; break;
    case 1u: std_str = "SDL-DV"; break;
    case 2u: std_str = "HD-DV"; break;
    default: break;
    }
    snprintf(buf, buflen, "%s %s", std_str, is_60hz ? "60Hz (NTSC)" : "50Hz (PAL)");
    return buf;
}
