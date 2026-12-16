#include "cdv_usb_capture.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/usb/IOUSBLib.h>
#include <IOKit/usb/USB.h>
#include <mach/mach.h>
#include <mach/mach_error.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    void           *parent;
    uint8_t        *buf;
    IOUSBIsocFrame *frames;
    uint32_t        num_frames;
} cdv_isoch_xfer_t;

struct cdv_capture {
    IOUSBDeviceInterface942    **dev;
    IOUSBInterfaceInterface942 **intf;
    cdv_uvc_config_t             cfg;
    cdv_probe_t                  probe;
    cdv_ring_t                  *ring;
    cdv_stats_t                  stats;
    cdv_asm_t                    assembler;

    cdv_capture_opts_t           opts;
    uint32_t                     transfers_count;
    uint32_t                     packet_size;
    uint32_t                     frame_advance; /* 1-ms bus frames per transfer */
    cdv_isoch_xfer_t            *xfers;

    pthread_t                    thread;
    bool                         thread_started;
    pthread_mutex_t              init_mu;
    pthread_cond_t               init_cv;
    bool                         init_done;
    int                          init_rc;
    char                         init_err[256];

    CFRunLoopRef                 run_loop;
    CFRunLoopSourceRef           run_loop_src;

    uint64_t                     next_frame;
    _Atomic bool                 stopping;
    _Atomic uint32_t             outstanding;
};

static uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8);
}

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void write_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void write_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void set_err(char *err, size_t errlen, const char *fmt, ...) {
    if (!err || errlen == 0u) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
}

static const char *speed_str(uint8_t speed) {
    switch (speed) {
    case kUSBDeviceSpeedLow:         return "Low (1.5 Mbps)";
    case kUSBDeviceSpeedFull:        return "Full (12 Mbps)";
    case kUSBDeviceSpeedHigh:        return "High (480 Mbps)";
    case kUSBDeviceSpeedSuper:       return "Super (5 Gbps)";
    case kUSBDeviceSpeedSuperPlus:   return "Super+ (10 Gbps)";
    default:                         return "Unknown";
    }
}

static const char *xfer_type_str(uint8_t t) {
    switch (t) {
    case 0u: return "Control";
    case 1u: return "Isoch";
    case 2u: return "Bulk";
    case 3u: return "Interrupt";
    default: return "Unknown";
    }
}

static const char *sync_type_str(uint8_t s) {
    switch (s) {
    case 0u: return "NoSync";
    case 1u: return "Async";
    case 2u: return "Adaptive";
    case 3u: return "Sync";
    default: return "Unknown";
    }
}

static bool get_cf_u32_prop(io_registry_entry_t entry, CFStringRef key, uint32_t *out) {
    CFTypeRef ref = IORegistryEntryCreateCFProperty(entry, key, kCFAllocatorDefault, 0);
    if (!ref) {
        return false;
    }
    bool ok = false;
    if (CFGetTypeID(ref) == CFNumberGetTypeID()) {
        int64_t val = 0;
        if (CFNumberGetValue((CFNumberRef)ref, kCFNumberSInt64Type, &val)) {
            *out = (uint32_t)val;
            ok = true;
        }
    }
    CFRelease(ref);
    return ok;
}

static bool get_cf_str_prop(io_registry_entry_t entry, CFStringRef key, char *out, size_t outlen) {
    if (!out || outlen == 0u) {
        return false;
    }
    CFTypeRef ref = IORegistryEntryCreateCFProperty(entry, key, kCFAllocatorDefault, 0);
    if (!ref) {
        return false;
    }
    bool ok = false;
    if (CFGetTypeID(ref) == CFStringGetTypeID()) {
        if (CFStringGetCString((CFStringRef)ref, out, (CFIndex)outlen, kCFStringEncodingUTF8)) {
            ok = true;
        }
    }
    CFRelease(ref);
    return ok;
}

static void read_device_strings(io_service_t svc, cdv_usb_device_info_t *info) {
    if (!get_cf_str_prop(svc, CFSTR("USB Vendor Name"), info->vendor, sizeof(info->vendor))) {
        get_cf_str_prop(svc, CFSTR("kUSBVendorString"), info->vendor, sizeof(info->vendor));
    }
    if (!get_cf_str_prop(svc, CFSTR("USB Product Name"), info->product, sizeof(info->product))) {
        get_cf_str_prop(svc, CFSTR("kUSBProductString"), info->product, sizeof(info->product));
    }
    if (!get_cf_str_prop(svc, CFSTR("USB Serial Number"), info->serial, sizeof(info->serial))) {
        get_cf_str_prop(svc, CFSTR("kUSBSerialNumberString"), info->serial, sizeof(info->serial));
    }
}

static IOReturn create_device_interface(io_service_t svc, IOUSBDeviceInterface942 ***out_dev) {
    IOCFPlugInInterface **plug = NULL;
    SInt32 score = 0;
    IOReturn kr = IOCreatePlugInInterfaceForService(svc,
                                                    kIOUSBDeviceUserClientTypeID,
                                                    kIOCFPlugInInterfaceID,
                                                    &plug,
                                                    &score);
    if (kr != kIOReturnSuccess || !plug) {
        return (kr != kIOReturnSuccess) ? kr : kIOReturnError;
    }

    HRESULT hr = (*plug)->QueryInterface(plug,
                                         CFUUIDGetUUIDBytes(kIOUSBDeviceInterfaceID942),
                                         (LPVOID *)out_dev);
    (*plug)->Release(plug);
    if (hr != S_OK || !*out_dev) {
        return kIOReturnNoDevice;
    }
    return kIOReturnSuccess;
}

static IOReturn create_interface_interface(io_service_t svc, IOUSBInterfaceInterface942 ***out_intf) {
    IOCFPlugInInterface **plug = NULL;
    SInt32 score = 0;
    IOReturn kr = IOCreatePlugInInterfaceForService(svc,
                                                    kIOUSBInterfaceUserClientTypeID,
                                                    kIOCFPlugInInterfaceID,
                                                    &plug,
                                                    &score);
    if (kr != kIOReturnSuccess || !plug) {
        return (kr != kIOReturnSuccess) ? kr : kIOReturnError;
    }

    HRESULT hr = (*plug)->QueryInterface(plug,
                                         CFUUIDGetUUIDBytes(kIOUSBInterfaceInterfaceID942),
                                         (LPVOID *)out_intf);
    (*plug)->Release(plug);
    if (hr != S_OK || !*out_intf) {
        return kIOReturnNoDevice;
    }
    return kIOReturnSuccess;
}

static kern_return_t get_usb_device_iterator(io_iterator_t *iter) {
    CFMutableDictionaryRef match = IOServiceMatching(kIOUSBHostDeviceClassName);
    if (match) {
        kern_return_t kr = IOServiceGetMatchingServices(kIOMainPortDefault, match, iter);
        if (kr == KERN_SUCCESS) {
            return kr;
        }
    }
    match = IOServiceMatching(kIOUSBDeviceClassName);
    if (!match) {
        return kIOReturnNoMemory;
    }
    return IOServiceGetMatchingServices(kIOMainPortDefault, match, iter);
}

static void check_config_capabilities(IOUSBDeviceInterface942 **dev,
                                      cdv_uvc_config_t *cfg_out,
                                      const uint8_t **raw_ptr,
                                      size_t *raw_len,
                                      bool *has_vs,
                                      bool *has_dv) {
    *has_vs = false;
    *has_dv = false;
    if (raw_ptr) {
        *raw_ptr = NULL;
    }
    if (raw_len) {
        *raw_len = 0u;
    }
    if (!dev) {
        return;
    }

    IOUSBConfigurationDescriptorPtr desc = NULL;
    IOReturn kr = (*dev)->GetConfigurationDescriptorPtr(dev, 0u, &desc);
    if (kr != kIOReturnSuccess || !desc) {
        return;
    }

    const uint8_t *bytes = (const uint8_t *)desc;
    size_t total_len = (size_t)read_le16(&bytes[2]);
    if (total_len < 9u) {
        return;
    }
    if (raw_ptr) {
        *raw_ptr = bytes;
    }
    if (raw_len) {
        *raw_len = total_len;
    }

    cdv_uvc_config_t local_cfg;
    cdv_uvc_config_t *target = cfg_out ? cfg_out : &local_cfg;
    if (cdv_uvc_parse_config(bytes, total_len, target) != 0) {
        return;
    }

    for (uint8_t i = 0; i < target->interface_count; i++) {
        if (target->interfaces[i].bInterfaceClass == CDV_UVC_CC_VIDEO &&
            target->interfaces[i].bInterfaceSubClass == CDV_UVC_SC_VIDEOSTREAMING) {
            *has_vs = true;
            break;
        }
    }
    if (cdv_uvc_find_dv(target, NULL, NULL) == 0) {
        *has_dv = true;
    }
}

static void fill_device_info(io_service_t svc,
                             IOUSBDeviceInterface942 **dev,
                             cdv_usb_device_info_t *info) {
    memset(info, 0, sizeof(*info));

    uint32_t tmp = 0;
    if (get_cf_u32_prop(svc, CFSTR(kUSBVendorID), &tmp)) {
        info->vid = (uint16_t)tmp;
    } else if (dev) {
        (*dev)->GetDeviceVendor(dev, &info->vid);
    }

    if (get_cf_u32_prop(svc, CFSTR(kUSBProductID), &tmp)) {
        info->pid = (uint16_t)tmp;
    } else if (dev) {
        (*dev)->GetDeviceProduct(dev, &info->pid);
    }

    if (get_cf_u32_prop(svc, CFSTR(kUSBDevicePropertyLocationID), &tmp)) {
        info->location_id = tmp;
    } else if (dev) {
        (*dev)->GetLocationID(dev, &info->location_id);
    }

    if (dev && (*dev)->GetDeviceSpeed(dev, &info->speed) == kIOReturnSuccess) {
        /* Standard kUSBDeviceSpeed* (0=Low, 1=Full, 2=High, 3=Super) */
    } else if (get_cf_u32_prop(svc, CFSTR("Device Speed"), &tmp) ||
               get_cf_u32_prop(svc, CFSTR("USBSpeed"), &tmp)) {
        info->speed = (uint8_t)tmp;
    }

    read_device_strings(svc, info);
    check_config_capabilities(dev, NULL, NULL, NULL, &info->has_vs, &info->has_dv);
}

int cdv_usb_list(cdv_usb_device_info_t *out, int max) {
    if (!out || max <= 0) {
        return -1;
    }

    io_iterator_t iter = IO_OBJECT_NULL;
    kern_return_t kr = get_usb_device_iterator(&iter);
    if (kr != KERN_SUCCESS) {
        return -1;
    }

    int count = 0;
    io_service_t svc = IO_OBJECT_NULL;
    while ((svc = IOIteratorNext(iter)) != IO_OBJECT_NULL) {
        if (count < max) {
            IOUSBDeviceInterface942 **dev = NULL;
            (void)create_device_interface(svc, &dev);
            fill_device_info(svc, dev, &out[count]);
            if (dev) {
                (*dev)->Release(dev);
            }
            count++;
        }
        IOObjectRelease(svc);
    }

    IOObjectRelease(iter);
    return count;
}

static void print_interface_owners(io_service_t dev_svc, FILE *out) {
    io_iterator_t child_iter = IO_OBJECT_NULL;
    if (IORegistryEntryGetChildIterator(dev_svc, kIOServicePlane, &child_iter) != KERN_SUCCESS) {
        fprintf(out, "  (не удалось прочитать дочерние сервисы IORegistry)\n");
        return;
    }

    bool any_intf = false;
    io_service_t child = IO_OBJECT_NULL;
    while ((child = IOIteratorNext(child_iter)) != IO_OBJECT_NULL) {
        if (IOObjectConformsTo(child, kIOUSBHostInterfaceClassName) ||
            IOObjectConformsTo(child, kIOUSBInterfaceClassName)) {
            any_intf = true;
            uint32_t intf_num = 0, icls = 0, isub = 0;
            (void)get_cf_u32_prop(child, CFSTR("bInterfaceNumber"), &intf_num);
            (void)get_cf_u32_prop(child, CFSTR("bInterfaceClass"), &icls);
            (void)get_cf_u32_prop(child, CFSTR("bInterfaceSubClass"), &isub);

            char owner[256] = {0};
            char creator[256] = {0};
            bool has_owner = get_cf_str_prop(child, CFSTR("UsbExclusiveOwner"), owner, sizeof(owner));
            bool has_creator = get_cf_str_prop(child, CFSTR("IOUserClientCreator"), creator, sizeof(creator));

            fprintf(out, "  Interface #%u (class 0x%02X/0x%02X)", intf_num, icls, isub);
            if (has_owner) {
                fprintf(out, " | UsbExclusiveOwner=\"%s\"", owner);
            }
            if (has_creator) {
                fprintf(out, " | IOUserClientCreator=\"%s\"", creator);
            }
            fprintf(out, "\n");

            io_iterator_t grand_iter = IO_OBJECT_NULL;
            if (IORegistryEntryGetChildIterator(child, kIOServicePlane, &grand_iter) == KERN_SUCCESS) {
                io_service_t grand = IO_OBJECT_NULL;
                while ((grand = IOIteratorNext(grand_iter)) != IO_OBJECT_NULL) {
                    io_name_t gname = {0};
                    io_name_t gcls = {0};
                    IORegistryEntryGetName(grand, gname);
                    IOObjectGetClass(grand, gcls);
                    char gcreator[256] = {0};
                    bool has_gc = get_cf_str_prop(grand, CFSTR("IOUserClientCreator"), gcreator, sizeof(gcreator));
                    fprintf(out, "    -> driver/client: %s [%s]", gname, gcls);
                    if (has_gc) {
                        fprintf(out, " (creator: %s)", gcreator);
                    }
                    fprintf(out, "\n");
                    IOObjectRelease(grand);
                }
                IOObjectRelease(grand_iter);
            }
        }
        IOObjectRelease(child);
    }
    IOObjectRelease(child_iter);

    if (!any_intf) {
        fprintf(out, "  (дочерние интерфейсы не найдены — устройство может быть не сконфигурировано)\n");
    }
}

static void print_hex_dump(FILE *out, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i += 16u) {
        fprintf(out, "  %04zx: ", i);
        for (size_t j = 0; j < 16u; j++) {
            if (i + j < len) {
                fprintf(out, "%02X ", data[i + j]);
            } else {
                fprintf(out, "   ");
            }
            if (j == 7u) {
                fprintf(out, " ");
            }
        }
        fprintf(out, " |");
        for (size_t j = 0; j < 16u && i + j < len; j++) {
            uint8_t c = data[i + j];
            fputc((c >= 0x20u && c <= 0x7Eu) ? (int)c : '.', out);
        }
        fprintf(out, "|\n");
    }
}

static double calc_endpoint_bw_mbps(uint8_t speed, const cdv_uvc_endpoint_t *ep) {
    if (ep->transfer_type != 1u || ep->bytes_per_interval == 0u) {
        return 0.0;
    }
    if (speed >= kUSBDeviceSpeedHigh) {
        uint8_t shift = (ep->bInterval >= 1u && ep->bInterval <= 16u) ? (uint8_t)(ep->bInterval - 1u) : 0u;
        double intervals_per_sec = 8000.0 / (double)(1u << shift);
        return ((double)ep->bytes_per_interval * intervals_per_sec) / (1000.0 * 1000.0);
    }
    uint8_t iv = (ep->bInterval >= 1u) ? ep->bInterval : 1u;
    double intervals_per_sec = 1000.0 / (double)iv;
    return ((double)ep->bytes_per_interval * intervals_per_sec) / (1000.0 * 1000.0);
}

int cdv_usb_inspect(uint32_t location_id, FILE *out, bool raw) {
    if (!out) {
        out = stdout;
    }

    io_iterator_t iter = IO_OBJECT_NULL;
    if (get_usb_device_iterator(&iter) != KERN_SUCCESS) {
        fprintf(out, "Ошибка: не удалось получить список USB-устройств.\n");
        return -1;
    }

    io_service_t chosen_svc = IO_OBJECT_NULL;
    IOUSBDeviceInterface942 **chosen_dev = NULL;
    cdv_usb_device_info_t chosen_info;
    memset(&chosen_info, 0, sizeof(chosen_info));

    io_service_t fallback_vs_svc = IO_OBJECT_NULL;
    IOUSBDeviceInterface942 **fallback_vs_dev = NULL;
    cdv_usb_device_info_t fallback_vs_info;
    memset(&fallback_vs_info, 0, sizeof(fallback_vs_info));

    io_service_t svc = IO_OBJECT_NULL;
    while ((svc = IOIteratorNext(iter)) != IO_OBJECT_NULL) {
        IOUSBDeviceInterface942 **dev = NULL;
        (void)create_device_interface(svc, &dev);
        cdv_usb_device_info_t info;
        fill_device_info(svc, dev, &info);

        if (location_id != 0u) {
            if (info.location_id == location_id) {
                chosen_svc = svc;
                chosen_dev = dev;
                chosen_info = info;
                break;
            }
        } else {
            if (info.has_dv && chosen_svc == IO_OBJECT_NULL) {
                chosen_svc = svc;
                chosen_dev = dev;
                chosen_info = info;
                continue;
            }
            if (info.has_vs && fallback_vs_svc == IO_OBJECT_NULL) {
                fallback_vs_svc = svc;
                fallback_vs_dev = dev;
                fallback_vs_info = info;
                continue;
            }
        }

        if (dev) {
            (*dev)->Release(dev);
        }
        IOObjectRelease(svc);
    }
    IOObjectRelease(iter);

    if (chosen_svc == IO_OBJECT_NULL && fallback_vs_svc != IO_OBJECT_NULL) {
        chosen_svc = fallback_vs_svc;
        chosen_dev = fallback_vs_dev;
        chosen_info = fallback_vs_info;
        fallback_vs_svc = IO_OBJECT_NULL;
        fallback_vs_dev = NULL;
    } else if (fallback_vs_svc != IO_OBJECT_NULL) {
        if (fallback_vs_dev) {
            (*fallback_vs_dev)->Release(fallback_vs_dev);
        }
        IOObjectRelease(fallback_vs_svc);
    }

    if (chosen_svc == IO_OBJECT_NULL || !chosen_dev) {
        if (location_id != 0u) {
            fprintf(out, "Устройство с locationID 0x%08X не найдено.\n", location_id);
        } else {
            fprintf(out, "USB-устройства с UVC VideoStreaming / DV не найдены.\n");
        }
        if (chosen_dev) {
            (*chosen_dev)->Release(chosen_dev);
        }
        if (chosen_svc != IO_OBJECT_NULL) {
            IOObjectRelease(chosen_svc);
        }
        return -1;
    }

    uint32_t bcd_usb = 0;
    (void)get_cf_u32_prop(chosen_svc, CFSTR("bcdUSB"), &bcd_usb);
    UInt8 num_configs = 0;
    (*chosen_dev)->GetNumberOfConfigurations(chosen_dev, &num_configs);

    fprintf(out, "=== USB Device ===\n");
    fprintf(out, "  VID:PID          : %04X:%04X\n", chosen_info.vid, chosen_info.pid);
    fprintf(out, "  Vendor           : %s\n", chosen_info.vendor[0] ? chosen_info.vendor : "(none)");
    fprintf(out, "  Product          : %s\n", chosen_info.product[0] ? chosen_info.product : "(none)");
    fprintf(out, "  Serial           : %s\n", chosen_info.serial[0] ? chosen_info.serial : "(none)");
    fprintf(out, "  Location ID      : 0x%08X\n", chosen_info.location_id);
    fprintf(out, "  Speed            : %s (%u)\n", speed_str(chosen_info.speed), chosen_info.speed);
    if (bcd_usb != 0u) {
        fprintf(out, "  bcdUSB           : 0x%04X\n", bcd_usb);
    }
    fprintf(out, "  Configurations   : %u\n", num_configs);

    cdv_uvc_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    const uint8_t *raw_cfg = NULL;
    size_t raw_len = 0;
    bool has_vs = false, has_dv = false;
    check_config_capabilities(chosen_dev, &cfg, &raw_cfg, &raw_len, &has_vs, &has_dv);

    fprintf(out, "\n=== Configuration #0 ===\n");
    fprintf(out, "  bConfigurationValue : %u\n", cfg.bConfigurationValue);
    fprintf(out, "  wTotalLength        : %u bytes\n", cfg.wTotalLength);
    if (cfg.has_vc_header) {
        fprintf(out, "  UVC Version         : 0x%04X (probe size %u bytes)\n",
                cfg.bcd_uvc, cfg.probe_size);
    } else {
        fprintf(out, "  UVC Version         : VC_HEADER not found (default probe size %u)\n",
                cfg.probe_size);
    }
    if (cfg.truncated_limits) {
        fprintf(out, "  [!] Warning: descriptor count exceeded fixed parser limits\n");
    }

    fprintf(out, "\n=== Interfaces & Endpoints ===\n");
    for (uint8_t i = 0; i < cfg.interface_count; i++) {
        const cdv_uvc_interface_t *intf = &cfg.interfaces[i];
        fprintf(out, "  Interface %u: class=0x%02X subclass=0x%02X proto=0x%02X",
                intf->bInterfaceNumber,
                intf->bInterfaceClass,
                intf->bInterfaceSubClass,
                intf->bInterfaceProtocol);
        if (intf->bInterfaceClass == CDV_UVC_CC_VIDEO &&
            intf->bInterfaceSubClass == CDV_UVC_SC_VIDEOCONTROL) {
            fprintf(out, " [UVC VideoControl]");
        } else if (intf->bInterfaceClass == CDV_UVC_CC_VIDEO &&
                   intf->bInterfaceSubClass == CDV_UVC_SC_VIDEOSTREAMING) {
            fprintf(out, " [UVC VideoStreaming]");
        }
        fprintf(out, "\n");

        if (intf->has_vs_input_header) {
            fprintf(out, "    VS_INPUT_HEADER: bNumFormats=%u bEndpointAddress=0x%02X bTerminalLink=%u\n",
                    intf->vs_bNumFormats, intf->vs_bEndpointAddress, intf->vs_bTerminalLink);
        }

        for (uint8_t f = 0; f < intf->format_count; f++) {
            const cdv_uvc_format_t *fmt = &intf->formats[f];
            if (fmt->is_dv) {
                char dvstr[64];
                cdv_uvc_dv_type_str(fmt->bFormatType, dvstr, sizeof(dvstr));
                fprintf(out,
                        "    Format #%u: %s (subtype=0x%02X) | %s | bFormatType=0x%02X | maxFrame=%u bytes\n",
                        fmt->bFormatIndex,
                        cdv_uvc_format_name(fmt->subtype),
                        fmt->subtype,
                        dvstr,
                        fmt->bFormatType,
                        fmt->dwMaxVideoFrameBufferSize);
            } else {
                fprintf(out, "    Format #%u: %s (subtype=0x%02X) | frames=%u\n",
                        fmt->bFormatIndex,
                        cdv_uvc_format_name(fmt->subtype),
                        fmt->subtype,
                        fmt->bNumFrameDescriptors);
            }
        }

        for (uint8_t a = 0; a < intf->alt_count; a++) {
            const cdv_uvc_alt_t *alt = &intf->alts[a];
            fprintf(out, "    AltSetting %u (bNumEndpoints=%u):\n",
                    alt->bAlternateSetting, alt->bNumEndpoints);
            for (uint8_t e = 0; e < alt->endpoint_count; e++) {
                const cdv_uvc_endpoint_t *ep = &alt->endpoints[e];
                double mbps = calc_endpoint_bw_mbps(chosen_info.speed, ep);
                fprintf(out,
                        "      EP 0x%02X (%s %s/%s): wMaxPacketSize=0x%04X (%u x %u = %u B/interval), bInterval=%u",
                        ep->bEndpointAddress,
                        ep->is_in ? "IN" : "OUT",
                        xfer_type_str(ep->transfer_type),
                        sync_type_str(ep->sync_type),
                        ep->wMaxPacketSize,
                        ep->max_packet_base,
                        ep->transactions_per_uf,
                        ep->bytes_per_interval,
                        ep->bInterval);
                if (ep->transfer_type == 1u && ep->is_in) {
                    fprintf(out, " -> ~%.2f MB/s%s",
                            mbps,
                            (mbps >= 3.6) ? " [OK for DV (~3.6 MB/s)]" : "");
                }
                fprintf(out, "\n");
            }
        }
    }

    fprintf(out, "\n=== Current Interface Owners / Drivers (IORegistry) ===\n");
    print_interface_owners(chosen_svc, out);

    if (raw && raw_cfg && raw_len > 0u) {
        fprintf(out, "\n=== Raw Configuration Descriptor (%zu bytes) ===\n", raw_len);
        print_hex_dump(out, raw_cfg, raw_len);
    }

    (*chosen_dev)->Release(chosen_dev);
    IOObjectRelease(chosen_svc);
    return 0;
}

void cdv_usb_print_exclusive_help(FILE *out) {
    if (!out) {
        out = stderr;
    }
    fprintf(out,
            "\n--- Диагностика kIOReturnExclusiveAccess (0xE00002C5) ---\n"
            "1. Закройте все приложения, которые могут открыть камеру:\n"
            "   FaceTime, Photo Booth, QuickTime Player, Zoom, Teams, Telegram, браузеры с видеозвонками.\n"
            "2. Посмотрите владельца USB-интерфейса:\n"
            "   ioreg -p IOService -l -w0 -r -c IOUSBHostInterface | grep -E \"bInterfaceClass|bInterfaceSubClass|bInterfaceNumber|UsbExclusiveOwner|IOUserClientCreator\"\n"
            "   macdv-cli --inspect\n"
            "3. Перезапустите системные демоны камеры и сразу повторите команду:\n"
            "   sudo killall VDCAssistant AppleCameraAssistant UVCAssistant 2>/dev/null\n"
            "4. При необходимости запустите с sudo (USBInterfaceOpenSeize включён по умолчанию; отключить: --no-seize).\n"
            "5. Переподключите USB-кабель или переключите режим на камере и обратно.\n"
            "---------------------------------------------------------\n");
}

static IOReturn uvc_ctrl_req(cdv_capture_t *cap,
                             uint8_t bmRequestType,
                             uint8_t bRequest,
                             uint16_t wValue,
                             uint16_t wIndex,
                             void *data,
                             uint16_t wLength) {
    IOUSBDevRequest req;
    memset(&req, 0, sizeof(req));
    req.bmRequestType = bmRequestType;
    req.bRequest = bRequest;
    req.wValue = wValue;
    req.wIndex = wIndex;
    req.wLength = wLength;
    req.pData = data;
    return (*cap->intf)->ControlRequest(cap->intf, 0u, &req);
}

static void parse_probe_buf(const uint8_t *buf, uint16_t len, cdv_probe_t *out) {
    if (len < 26u) {
        return;
    }
    out->bmHint = read_le16(&buf[0]);
    out->bFormatIndex = buf[2];
    out->bFrameIndex = buf[3];
    out->dwFrameInterval = read_le32(&buf[4]);
    out->wKeyFrameRate = read_le16(&buf[8]);
    out->wPFrameRate = read_le16(&buf[10]);
    out->wCompQuality = read_le16(&buf[12]);
    out->wCompWindowSize = read_le16(&buf[14]);
    out->wDelay = read_le16(&buf[16]);
    out->dwMaxVideoFrameSize = read_le32(&buf[18]);
    out->dwMaxPayloadTransferSize = read_le32(&buf[22]);
    if (len >= 34u) {
        out->dwClockFrequency = read_le32(&buf[26]);
        out->bmFramingInfo = buf[30];
        out->bPreferedVersion = buf[31];
        out->bMinVersion = buf[32];
        out->bMaxVersion = buf[33];
    }
    out->probe_length = len;
}

static void log_probe_fields(FILE *out, const char *label, const uint8_t *buf, uint16_t len) {
    cdv_probe_t p;
    memset(&p, 0, sizeof(p));
    parse_probe_buf(buf, len, &p);
    fprintf(out,
            "[uvc] %s (len=%u): bmHint=0x%04X fmt=%u frame=%u interval=%u "
            "maxFrame=%u maxPayload=%u\n",
            label,
            len,
            p.bmHint,
            p.bFormatIndex,
            p.bFrameIndex,
            p.dwFrameInterval,
            p.dwMaxVideoFrameSize,
            p.dwMaxPayloadTransferSize);
}

static int negotiate_uvc_dv(cdv_capture_t *cap,
                            const cdv_uvc_interface_t *vs_intf,
                            const cdv_uvc_format_t *dv_fmt,
                            char *err,
                            size_t errlen) {
    uint8_t buf[48];
    uint16_t lengths[3];
    uint16_t primary = cap->cfg.probe_size;
    lengths[0] = primary;
    lengths[1] = (primary == 26u) ? 34u : 26u;
    lengths[2] = (primary == 48u) ? 34u : 48u;

    uint16_t wIndex = vs_intf->bInterfaceNumber;
    uint16_t probe_wValue = (uint16_t)(CDV_UVC_VS_PROBE_CONTROL << 8);
    uint16_t commit_wValue = (uint16_t)(CDV_UVC_VS_COMMIT_CONTROL << 8);

    uint16_t active_len = 0u;
    IOReturn kr = kIOReturnError;

    for (int i = 0; i < 3; i++) {
        memset(buf, 0, sizeof(buf));
        kr = uvc_ctrl_req(cap, 0xA1u, CDV_UVC_REQ_GET_CUR, probe_wValue, wIndex, buf, lengths[i]);
        if (kr == kIOReturnSuccess) {
            active_len = lengths[i];
            break;
        }
    }

    if (kr != kIOReturnSuccess) {
        if (cap->opts.verbose) {
            fprintf(stderr, "[uvc] Initial GET_CUR PROBE failed: 0x%08x (%s), continuing with len=%u\n",
                    kr, mach_error_string(kr), primary);
        }
        active_len = primary;
    } else if (cap->opts.verbose) {
        log_probe_fields(stderr, "GET_CUR PROBE (initial)", buf, active_len);
    }

    uint8_t frame_indices[2] = {1u, 0u};
    bool set_ok = false;
    for (int fi = 0; fi < 2; fi++) {
        memset(buf, 0, sizeof(buf));
        write_le16(&buf[0], 0x0001u); /* bmHint: dwFrameInterval */
        buf[2] = dv_fmt->bFormatIndex;
        buf[3] = frame_indices[fi];
        write_le32(&buf[4], dv_fmt->is_60hz ? 333667u : 400000u);

        kr = uvc_ctrl_req(cap, 0x21u, CDV_UVC_REQ_SET_CUR, probe_wValue, wIndex, buf, active_len);
        if (kr == kIOReturnSuccess) {
            set_ok = true;
            break;
        }
        if (cap->opts.verbose) {
            fprintf(stderr, "[uvc] SET_CUR PROBE (bFrameIndex=%u, len=%u) -> 0x%08x (%s)\n",
                    frame_indices[fi], active_len, kr, mach_error_string(kr));
        }
    }

    if (!set_ok) {
        set_err(err, errlen, "SET_CUR VS_PROBE_CONTROL failed: 0x%08x (%s)", kr, mach_error_string(kr));
        return -1;
    }

    memset(buf, 0, sizeof(buf));
    kr = uvc_ctrl_req(cap, 0xA1u, CDV_UVC_REQ_GET_CUR, probe_wValue, wIndex, buf, active_len);
    if (kr != kIOReturnSuccess) {
        set_err(err, errlen, "GET_CUR VS_PROBE_CONTROL failed: 0x%08x (%s)", kr, mach_error_string(kr));
        return -1;
    }

    if (cap->opts.verbose) {
        log_probe_fields(stderr, "GET_CUR PROBE (negotiated)", buf, active_len);
    }

    if (buf[2] != dv_fmt->bFormatIndex) {
        fprintf(stderr, "[uvc] Warning: device changed bFormatIndex from %u to %u during PROBE\n",
                dv_fmt->bFormatIndex, buf[2]);
    }

    kr = uvc_ctrl_req(cap, 0x21u, CDV_UVC_REQ_SET_CUR, commit_wValue, wIndex, buf, active_len);
    if (kr != kIOReturnSuccess) {
        set_err(err, errlen, "SET_CUR VS_COMMIT_CONTROL failed: 0x%08x (%s)", kr, mach_error_string(kr));
        return -1;
    }

    parse_probe_buf(buf, active_len, &cap->probe);
    cap->probe.vs_interface_number = vs_intf->bInterfaceNumber;
    return 0;
}

static int select_alt_and_pipe(cdv_capture_t *cap,
                               const cdv_uvc_interface_t *vs_intf,
                               char *err,
                               size_t errlen) {
    const cdv_uvc_alt_t *chosen_alt = NULL;
    const cdv_uvc_endpoint_t *chosen_ep = NULL;

    if (cap->opts.force_alt >= 0) {
        for (uint8_t a = 0; a < vs_intf->alt_count; a++) {
            const cdv_uvc_alt_t *alt = &vs_intf->alts[a];
            if ((int)alt->bAlternateSetting == cap->opts.force_alt) {
                for (uint8_t e = 0; e < alt->endpoint_count; e++) {
                    const cdv_uvc_endpoint_t *ep = &alt->endpoints[e];
                    if (ep->is_in && ep->transfer_type == 1u) {
                        chosen_alt = alt;
                        chosen_ep = ep;
                        break;
                    }
                }
                break;
            }
        }
        if (!chosen_alt || !chosen_ep) {
            set_err(err, errlen, "Forced alt setting %d has no isochronous IN endpoint",
                    cap->opts.force_alt);
            return -1;
        }
    } else {
        uint32_t needed = cap->probe.dwMaxPayloadTransferSize;
        if (needed == 0u) {
            needed = 1024u;
        }

        const cdv_uvc_alt_t *best_fit_alt = NULL;
        const cdv_uvc_endpoint_t *best_fit_ep = NULL;
        const cdv_uvc_alt_t *max_alt = NULL;
        const cdv_uvc_endpoint_t *max_ep = NULL;

        for (uint8_t a = 0; a < vs_intf->alt_count; a++) {
            const cdv_uvc_alt_t *alt = &vs_intf->alts[a];
            for (uint8_t e = 0; e < alt->endpoint_count; e++) {
                const cdv_uvc_endpoint_t *ep = &alt->endpoints[e];
                if (!ep->is_in || ep->transfer_type != 1u || ep->bytes_per_interval == 0u) {
                    continue;
                }
                if (!max_ep || ep->bytes_per_interval > max_ep->bytes_per_interval) {
                    max_alt = alt;
                    max_ep = ep;
                }
                if (ep->bytes_per_interval >= needed) {
                    if (!best_fit_ep || ep->bytes_per_interval < best_fit_ep->bytes_per_interval) {
                        best_fit_alt = alt;
                        best_fit_ep = ep;
                    }
                }
            }
        }

        if (best_fit_alt && best_fit_ep) {
            chosen_alt = best_fit_alt;
            chosen_ep = best_fit_ep;
        } else if (max_alt && max_ep) {
            chosen_alt = max_alt;
            chosen_ep = max_ep;
            fprintf(stderr,
                    "[uvc] Warning: no alt meets dwMaxPayloadTransferSize=%u; using max alt %u (%u B/interval)\n",
                    needed, chosen_alt->bAlternateSetting, chosen_ep->bytes_per_interval);
        } else {
            set_err(err, errlen, "No alternate setting with isochronous IN endpoint found");
            return -1;
        }
    }

    IOReturn kr = (*cap->intf)->SetAlternateInterface(cap->intf, chosen_alt->bAlternateSetting);
    if (kr != kIOReturnSuccess) {
        set_err(err, errlen, "SetAlternateInterface(%u) failed: 0x%08x (%s)",
                chosen_alt->bAlternateSetting, kr, mach_error_string(kr));
        return -1;
    }

    UInt8 num_eps = 0;
    kr = (*cap->intf)->GetNumEndpoints(cap->intf, &num_eps);
    if (kr != kIOReturnSuccess) {
        set_err(err, errlen, "GetNumEndpoints failed: 0x%08x (%s)", kr, mach_error_string(kr));
        return -1;
    }

    UInt8 found_pipe = 0;
    uint32_t bytes_per_interval = 0;
    UInt8 pipe_interval = 1;

    for (UInt8 p = 1; p <= num_eps; p++) {
        UInt8 dir = 0, num = 0, xfer = 0, iv = 0, max_burst = 0, mult = 0;
        UInt16 max_pkt = 0, bpi = 0;
        kr = (*cap->intf)->GetPipePropertiesV2(cap->intf,
                                               p,
                                               &dir,
                                               &num,
                                               &xfer,
                                               &max_pkt,
                                               &iv,
                                               &max_burst,
                                               &mult,
                                               &bpi);
        if (kr != kIOReturnSuccess) {
            kr = (*cap->intf)->GetPipeProperties(cap->intf, p, &dir, &num, &xfer, &max_pkt, &iv);
            bpi = max_pkt;
        }
        if (kr == kIOReturnSuccess && dir == kUSBIn && xfer == kUSBIsoc) {
            found_pipe = p;
            bytes_per_interval = (bpi > 0u) ? (uint32_t)bpi : (uint32_t)max_pkt;
            pipe_interval = iv;
            break;
        }
    }

    if (found_pipe == 0) {
        set_err(err, errlen, "Isochronous IN pipe not found on alt %u",
                chosen_alt->bAlternateSetting);
        return -1;
    }

    if (bytes_per_interval == 0u) {
        bytes_per_interval = chosen_ep->bytes_per_interval;
    }

    UInt32 us_in_frame = 1000u;
    kr = (*cap->intf)->GetFrameListTime(cap->intf, &us_in_frame);
    if (kr != kIOReturnSuccess || (us_in_frame != 125u && us_in_frame != 1000u)) {
        us_in_frame = (cap->probe.device_speed >= kUSBDeviceSpeedHigh) ? 125u : 1000u;
    }

    cap->probe.selected_alt = chosen_alt->bAlternateSetting;
    cap->probe.selected_pipe_ref = found_pipe;
    cap->probe.selected_ep_addr = chosen_ep->bEndpointAddress;
    cap->probe.ep_bytes_per_interval = bytes_per_interval;
    cap->probe.ep_interval = pipe_interval;
    cap->probe.us_in_frame = us_in_frame;
    cap->packet_size = bytes_per_interval;

    return 0;
}

static IOReturn find_vs_interface_service(IOUSBDeviceInterface942 **dev,
                                          uint8_t vs_intf_num,
                                          io_service_t *out_svc) {
    IOUSBFindInterfaceRequest req;
    req.bInterfaceClass = CDV_UVC_CC_VIDEO;
    req.bInterfaceSubClass = CDV_UVC_SC_VIDEOSTREAMING;
    req.bInterfaceProtocol = kIOUSBFindInterfaceDontCare;
    req.bAlternateSetting = kIOUSBFindInterfaceDontCare;

    io_iterator_t iter = IO_OBJECT_NULL;
    IOReturn kr = (*dev)->CreateInterfaceIterator(dev, &req, &iter);
    if (kr != kIOReturnSuccess) {
        return kr;
    }

    *out_svc = IO_OBJECT_NULL;
    io_service_t svc = IO_OBJECT_NULL;
    while ((svc = IOIteratorNext(iter)) != IO_OBJECT_NULL) {
        uint32_t num = 0xFFFFFFFFu;
        if (get_cf_u32_prop(svc, CFSTR("bInterfaceNumber"), &num) && num == vs_intf_num) {
            *out_svc = svc;
            break;
        }
        /* Fallback: query interface number via plugin if property missing */
        IOUSBInterfaceInterface942 **tmp_intf = NULL;
        if (create_interface_interface(svc, &tmp_intf) == kIOReturnSuccess && tmp_intf) {
            UInt8 inum = 0xFFu;
            if ((*tmp_intf)->GetInterfaceNumber(tmp_intf, &inum) == kIOReturnSuccess &&
                inum == vs_intf_num) {
                (*tmp_intf)->Release(tmp_intf);
                *out_svc = svc;
                break;
            }
            (*tmp_intf)->Release(tmp_intf);
        }
        IOObjectRelease(svc);
    }

    IOObjectRelease(iter);
    return (*out_svc != IO_OBJECT_NULL) ? kIOReturnSuccess : kIOReturnNotFound;
}

cdv_capture_t *cdv_capture_open(const cdv_capture_opts_t *opts, char *err, size_t errlen) {
    cdv_capture_opts_t local_opts;
    if (opts) {
        local_opts = *opts;
    } else {
        memset(&local_opts, 0, sizeof(local_opts));
        local_opts.force_alt = -1;
        local_opts.allow_seize = true;
    }

    if (local_opts.ring_capacity == 0u) {
        local_opts.ring_capacity = 125u;
    }
    if (local_opts.transfers_in_flight == 0u) {
        local_opts.transfers_in_flight = 16u;
    } else if (local_opts.transfers_in_flight < 8u) {
        local_opts.transfers_in_flight = 8u;
    } else if (local_opts.transfers_in_flight > 64u) {
        local_opts.transfers_in_flight = 64u;
    }
    if (local_opts.ms_per_transfer == 0u) {
        local_opts.ms_per_transfer = 8u;
    } else if (local_opts.ms_per_transfer > 32u) {
        local_opts.ms_per_transfer = 32u;
    }

    io_iterator_t iter = IO_OBJECT_NULL;
    if (get_usb_device_iterator(&iter) != KERN_SUCCESS) {
        set_err(err, errlen, "Failed to enumerate USB devices");
        return NULL;
    }

    io_service_t dev_svc = IO_OBJECT_NULL;
    IOUSBDeviceInterface942 **dev = NULL;
    cdv_usb_device_info_t dev_info;
    memset(&dev_info, 0, sizeof(dev_info));

    io_service_t svc = IO_OBJECT_NULL;
    while ((svc = IOIteratorNext(iter)) != IO_OBJECT_NULL) {
        IOUSBDeviceInterface942 **cand = NULL;
        if (create_device_interface(svc, &cand) == kIOReturnSuccess && cand) {
            cdv_usb_device_info_t info;
            fill_device_info(svc, cand, &info);
            bool match = (local_opts.location_id != 0u)
                             ? (info.location_id == local_opts.location_id)
                             : info.has_dv;
            if (match) {
                dev_svc = svc;
                dev = cand;
                dev_info = info;
                break;
            }
            (*cand)->Release(cand);
        }
        IOObjectRelease(svc);
    }
    IOObjectRelease(iter);

    if (dev_svc == IO_OBJECT_NULL || !dev) {
        set_err(err, errlen,
                local_opts.location_id != 0u
                    ? "USB device at locationID 0x%08X not found"
                    : "No USB device with UVC VS_FORMAT_DV found",
                local_opts.location_id);
        return NULL;
    }

    cdv_capture_t *cap = (cdv_capture_t *)calloc(1u, sizeof(*cap));
    if (!cap) {
        (*dev)->Release(dev);
        IOObjectRelease(dev_svc);
        set_err(err, errlen, "Out of memory");
        return NULL;
    }
    cap->dev = dev;
    cap->opts = local_opts;
    cap->probe.device_speed = dev_info.speed;
    pthread_mutex_init(&cap->init_mu, NULL);
    pthread_cond_init(&cap->init_cv, NULL);
    atomic_init(&cap->stopping, false);
    atomic_init(&cap->outstanding, 0u);

    bool has_vs = false, has_dv = false;
    check_config_capabilities(dev, &cap->cfg, NULL, NULL, &has_vs, &has_dv);
    const cdv_uvc_interface_t *vs_intf = NULL;
    const cdv_uvc_format_t *dv_fmt = NULL;
    if (!has_dv || cdv_uvc_find_dv(&cap->cfg, &vs_intf, &dv_fmt) != 0) {
        IOObjectRelease(dev_svc);
        set_err(err, errlen, "Selected device does not expose UVC VS_FORMAT_DV");
        cdv_capture_close(cap);
        return NULL;
    }

    io_service_t intf_svc = IO_OBJECT_NULL;
    IOReturn kr = find_vs_interface_service(dev, vs_intf->bInterfaceNumber, &intf_svc);
    if (kr == kIOReturnNotFound) {
        IOReturn okr = (*dev)->USBDeviceOpen(dev);
        if (okr == kIOReturnExclusiveAccess && local_opts.allow_seize) {
            okr = (*dev)->USBDeviceOpenSeize(dev);
        }
        if (okr == kIOReturnSuccess) {
            (void)(*dev)->SetConfiguration(dev, cap->cfg.bConfigurationValue);
            (void)(*dev)->USBDeviceClose(dev);
            kr = find_vs_interface_service(dev, vs_intf->bInterfaceNumber, &intf_svc);
        }
    }

    if (kr != kIOReturnSuccess || intf_svc == IO_OBJECT_NULL) {
        IOObjectRelease(dev_svc);
        set_err(err, errlen, "VideoStreaming interface #%u not found in IORegistry (0x%08x: %s)",
                vs_intf->bInterfaceNumber, kr, mach_error_string(kr));
        cdv_capture_close(cap);
        return NULL;
    }

    kr = create_interface_interface(intf_svc, &cap->intf);
    IOObjectRelease(intf_svc);
    if (kr != kIOReturnSuccess || !cap->intf) {
        IOObjectRelease(dev_svc);
        set_err(err, errlen, "Failed to create IOUSBInterfaceInterface942 (0x%08x: %s)",
                kr, mach_error_string(kr));
        cdv_capture_close(cap);
        return NULL;
    }

    kr = (*cap->intf)->USBInterfaceOpen(cap->intf);
    if (kr == kIOReturnExclusiveAccess) {
        fprintf(stderr,
                "[usb] USBInterfaceOpen returned kIOReturnExclusiveAccess (0x%08x: %s)\n",
                kr, mach_error_string(kr));
        fprintf(stderr, "[usb] Current interface owners:\n");
        print_interface_owners(dev_svc, stderr);

        if (local_opts.allow_seize) {
            fprintf(stderr, "[usb] Attempting USBInterfaceOpenSeize...\n");
            kr = (*cap->intf)->USBInterfaceOpenSeize(cap->intf);
            fprintf(stderr, "[usb] USBInterfaceOpenSeize -> 0x%08x (%s)\n",
                    kr, mach_error_string(kr));
        }
        if (kr != kIOReturnSuccess) {
            cdv_usb_print_exclusive_help(stderr);
        }
    }
    IOObjectRelease(dev_svc);

    if (kr != kIOReturnSuccess) {
        set_err(err, errlen, "USBInterfaceOpen failed: 0x%08x (%s)", kr, mach_error_string(kr));
        cdv_capture_close(cap);
        return NULL;
    }

    (void)(*cap->intf)->SetAlternateInterface(cap->intf, 0u);

    if (negotiate_uvc_dv(cap, vs_intf, dv_fmt, err, errlen) != 0) {
        cdv_capture_close(cap);
        return NULL;
    }

    if (select_alt_and_pipe(cap, vs_intf, err, errlen) != 0) {
        cdv_capture_close(cap);
        return NULL;
    }

    cap->ring = cdv_ring_create(local_opts.ring_capacity);
    if (!cap->ring) {
        set_err(err, errlen, "Failed to allocate ring buffer");
        cdv_capture_close(cap);
        return NULL;
    }
    cdv_asm_init(&cap->assembler, cap->ring, &cap->stats);

    uint32_t entries_per_xfer = local_opts.ms_per_transfer;
    if (cap->probe.us_in_frame == 125u) {
        uint8_t iv = cap->probe.ep_interval;
        uint32_t uframes_per_ms = 8u;
        if (iv >= 1u && iv <= 4u) {
            uframes_per_ms = 8u >> (iv - 1u);
        } else if (iv > 4u) {
            uframes_per_ms = 1u;
        }
        entries_per_xfer = local_opts.ms_per_transfer * uframes_per_ms;
    }

    cap->frame_advance = local_opts.ms_per_transfer;
    cap->transfers_count = local_opts.transfers_in_flight;
    cap->xfers = (cdv_isoch_xfer_t *)calloc(cap->transfers_count, sizeof(cdv_isoch_xfer_t));
    if (!cap->xfers) {
        set_err(err, errlen, "Failed to allocate isochronous transfer pool");
        cdv_capture_close(cap);
        return NULL;
    }

    for (uint32_t i = 0; i < cap->transfers_count; i++) {
        cap->xfers[i].parent = cap;
        cap->xfers[i].num_frames = entries_per_xfer;
        cap->xfers[i].buf = (uint8_t *)calloc(entries_per_xfer, cap->packet_size);
        cap->xfers[i].frames = (IOUSBIsocFrame *)calloc(entries_per_xfer, sizeof(IOUSBIsocFrame));
        if (!cap->xfers[i].buf || !cap->xfers[i].frames) {
            set_err(err, errlen, "Failed to allocate isochronous buffers");
            cdv_capture_close(cap);
            return NULL;
        }
        for (uint32_t f = 0; f < entries_per_xfer; f++) {
            cap->xfers[i].frames[f].frReqCount = (UInt16)cap->packet_size;
        }
    }

    return cap;
}

static void isoch_callback(void *refcon, IOReturn result, void *arg0) {
    (void)arg0;
    cdv_isoch_xfer_t *x = (cdv_isoch_xfer_t *)refcon;
    cdv_capture_t *cap = (cdv_capture_t *)x->parent;

    if (atomic_load_explicit(&cap->stopping, memory_order_acquire) || result == kIOReturnAborted) {
        atomic_fetch_sub_explicit(&cap->outstanding, 1u, memory_order_acq_rel);
        return;
    }

    for (uint32_t i = 0; i < x->num_frames; i++) {
        IOReturn st = x->frames[i].frStatus;
        uint16_t act = x->frames[i].frActCount;

        if (st != kIOReturnSuccess && st != kIOReturnUnderrun) {
            atomic_fetch_add_explicit(&cap->stats.packet_errors, 1u, memory_order_relaxed);
        }

        cdv_asm_packet_ex(&cap->assembler,
                          x->buf + (size_t)i * (size_t)cap->packet_size,
                          (uint32_t)act,
                          (int32_t)st);

        x->frames[i].frReqCount = (UInt16)cap->packet_size;
        x->frames[i].frStatus = 0;
        x->frames[i].frActCount = 0;
    }

    if (atomic_load_explicit(&cap->stopping, memory_order_acquire)) {
        atomic_fetch_sub_explicit(&cap->outstanding, 1u, memory_order_acq_rel);
        return;
    }

    uint64_t fstart = cap->next_frame;
    cap->next_frame += cap->frame_advance;

    IOReturn kr = (*cap->intf)->ReadIsochPipeAsync(cap->intf,
                                                   cap->probe.selected_pipe_ref,
                                                   x->buf,
                                                   fstart,
                                                   x->num_frames,
                                                   x->frames,
                                                   isoch_callback,
                                                   x);
    if (kr != kIOReturnSuccess) {
        atomic_fetch_add_explicit(&cap->stats.isoch_resyncs, 1u, memory_order_relaxed);
        UInt64 cur_bus_frame = 0;
        AbsoluteTime at_time;
        if ((*cap->intf)->GetBusFrameNumber(cap->intf, &cur_bus_frame, &at_time) == kIOReturnSuccess) {
            cap->next_frame = cur_bus_frame + 10u;
            fstart = cap->next_frame;
            cap->next_frame += cap->frame_advance;
            kr = (*cap->intf)->ReadIsochPipeAsync(cap->intf,
                                                  cap->probe.selected_pipe_ref,
                                                  x->buf,
                                                  fstart,
                                                  x->num_frames,
                                                  x->frames,
                                                  isoch_callback,
                                                  x);
        }
        if (kr != kIOReturnSuccess) {
            atomic_fetch_add_explicit(&cap->stats.isoch_submit_errors, 1u, memory_order_relaxed);
            atomic_fetch_sub_explicit(&cap->outstanding, 1u, memory_order_acq_rel);
        }
    }
}

static void configure_realtime_thread(void) {
    pthread_setname_np("cdv.usb");
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);

    mach_timebase_info_data_t tb;
    if (mach_timebase_info(&tb) == KERN_SUCCESS && tb.numer != 0u) {
        double ns_to_abs = (double)tb.denom / (double)tb.numer;
        thread_time_constraint_policy_data_t policy;
        policy.period = (uint32_t)(1000000.0 * ns_to_abs);      /* 1.0 ms */
        policy.computation = (uint32_t)(400000.0 * ns_to_abs);  /* 0.4 ms */
        policy.constraint = (uint32_t)(900000.0 * ns_to_abs);   /* 0.9 ms */
        policy.preemptible = 1;
        (void)thread_policy_set(mach_thread_self(),
                                THREAD_TIME_CONSTRAINT_POLICY,
                                (thread_policy_t)&policy,
                                THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    }
}

static void *usb_thread_main(void *arg) {
    cdv_capture_t *cap = (cdv_capture_t *)arg;
    configure_realtime_thread();

    CFRunLoopSourceRef src = NULL;
    IOReturn kr = (*cap->intf)->CreateInterfaceAsyncEventSource(cap->intf, &src);
    if (kr != kIOReturnSuccess || !src) {
        pthread_mutex_lock(&cap->init_mu);
        snprintf(cap->init_err, sizeof(cap->init_err),
                 "CreateInterfaceAsyncEventSource failed: 0x%08x (%s)", kr, mach_error_string(kr));
        cap->init_rc = -1;
        cap->init_done = true;
        pthread_cond_signal(&cap->init_cv);
        pthread_mutex_unlock(&cap->init_mu);
        return NULL;
    }

    cap->run_loop_src = src;
    cap->run_loop = CFRunLoopGetCurrent();
    CFRetain(cap->run_loop);
    CFRunLoopAddSource(cap->run_loop, cap->run_loop_src, kCFRunLoopDefaultMode);

    UInt64 bus_frame = 0;
    AbsoluteTime at_time;
    kr = (*cap->intf)->GetBusFrameNumber(cap->intf, &bus_frame, &at_time);
    if (kr != kIOReturnSuccess) {
        pthread_mutex_lock(&cap->init_mu);
        snprintf(cap->init_err, sizeof(cap->init_err),
                 "GetBusFrameNumber failed: 0x%08x (%s)", kr, mach_error_string(kr));
        cap->init_rc = -1;
        cap->init_done = true;
        pthread_cond_signal(&cap->init_cv);
        pthread_mutex_unlock(&cap->init_mu);
        return NULL;
    }

    cap->next_frame = bus_frame + 10u;

    uint32_t submitted = 0;
    for (uint32_t i = 0; i < cap->transfers_count; i++) {
        cdv_isoch_xfer_t *x = &cap->xfers[i];
        atomic_fetch_add_explicit(&cap->outstanding, 1u, memory_order_relaxed);
        kr = (*cap->intf)->ReadIsochPipeAsync(cap->intf,
                                              cap->probe.selected_pipe_ref,
                                              x->buf,
                                              cap->next_frame,
                                              x->num_frames,
                                              x->frames,
                                              isoch_callback,
                                              x);
        if (kr == kIOReturnBadArgument && i == 0u && x->num_frames != cap->frame_advance) {
            /* Fallback in case host expects ms frame count rather than microframe entry count */
            for (uint32_t j = 0; j < cap->transfers_count; j++) {
                cap->xfers[j].num_frames = cap->frame_advance;
            }
            kr = (*cap->intf)->ReadIsochPipeAsync(cap->intf,
                                                  cap->probe.selected_pipe_ref,
                                                  x->buf,
                                                  cap->next_frame,
                                                  x->num_frames,
                                                  x->frames,
                                                  isoch_callback,
                                                  x);
        }
        if (kr != kIOReturnSuccess) {
            atomic_fetch_sub_explicit(&cap->outstanding, 1u, memory_order_relaxed);
            atomic_fetch_add_explicit(&cap->stats.isoch_submit_errors, 1u, memory_order_relaxed);
            if (submitted == 0u) {
                pthread_mutex_lock(&cap->init_mu);
                snprintf(cap->init_err, sizeof(cap->init_err),
                         "ReadIsochPipeAsync failed: 0x%08x (%s)", kr, mach_error_string(kr));
                cap->init_rc = -1;
                cap->init_done = true;
                pthread_cond_signal(&cap->init_cv);
                pthread_mutex_unlock(&cap->init_mu);
                return NULL;
            }
            break;
        }
        cap->next_frame += cap->frame_advance;
        submitted++;
    }

    pthread_mutex_lock(&cap->init_mu);
    cap->init_rc = 0;
    cap->init_done = true;
    pthread_cond_signal(&cap->init_cv);
    pthread_mutex_unlock(&cap->init_mu);

    CFRunLoopRun();
    return NULL;
}

int cdv_capture_start(cdv_capture_t *cap) {
    if (!cap || !cap->intf || cap->thread_started) {
        return -1;
    }

    atomic_store_explicit(&cap->stopping, false, memory_order_release);
    cap->init_done = false;
    cap->init_rc = 0;

    if (pthread_create(&cap->thread, NULL, usb_thread_main, cap) != 0) {
        return -1;
    }
    cap->thread_started = true;

    pthread_mutex_lock(&cap->init_mu);
    while (!cap->init_done) {
        pthread_cond_wait(&cap->init_cv, &cap->init_mu);
    }
    int rc = cap->init_rc;
    pthread_mutex_unlock(&cap->init_mu);

    if (rc != 0) {
        fprintf(stderr, "[usb] %s\n", cap->init_err);
        cdv_capture_stop(cap);
        return -1;
    }
    return 0;
}

void cdv_capture_stop(cdv_capture_t *cap) {
    if (!cap || !cap->thread_started) {
        return;
    }

    atomic_store_explicit(&cap->stopping, true, memory_order_release);
    if (cap->intf && cap->probe.selected_pipe_ref != 0u) {
        (void)(*cap->intf)->AbortPipe(cap->intf, cap->probe.selected_pipe_ref);
    }

    struct timespec ts = {0, 1000000L}; /* 1 ms */
    for (int i = 0; i < 2000; i++) {
        if (atomic_load_explicit(&cap->outstanding, memory_order_acquire) == 0u) {
            break;
        }
        nanosleep(&ts, NULL);
    }

    if (cap->run_loop) {
        CFRunLoopStop(cap->run_loop);
        CFRunLoopWakeUp(cap->run_loop);
    }

    pthread_join(cap->thread, NULL);
    cap->thread_started = false;

    cdv_asm_flush(&cap->assembler);

    if (cap->intf) {
        (void)(*cap->intf)->SetAlternateInterface(cap->intf, 0u);
    }
}

void cdv_capture_close(cdv_capture_t *cap) {
    if (!cap) {
        return;
    }
    if (cap->thread_started) {
        cdv_capture_stop(cap);
    }
    if (cap->run_loop_src) {
        if (cap->run_loop) {
            CFRunLoopRemoveSource(cap->run_loop, cap->run_loop_src, kCFRunLoopDefaultMode);
        }
        CFRunLoopSourceInvalidate(cap->run_loop_src);
        CFRelease(cap->run_loop_src);
        cap->run_loop_src = NULL;
    }
    if (cap->run_loop) {
        CFRelease(cap->run_loop);
        cap->run_loop = NULL;
    }
    if (cap->intf) {
        (void)(*cap->intf)->USBInterfaceClose(cap->intf);
        (*cap->intf)->Release(cap->intf);
        cap->intf = NULL;
    }
    if (cap->dev) {
        (*cap->dev)->Release(cap->dev);
        cap->dev = NULL;
    }
    if (cap->xfers) {
        for (uint32_t i = 0; i < cap->transfers_count; i++) {
            free(cap->xfers[i].buf);
            free(cap->xfers[i].frames);
        }
        free(cap->xfers);
        cap->xfers = NULL;
    }
    cdv_ring_destroy(cap->ring);
    cap->ring = NULL;

    pthread_cond_destroy(&cap->init_cv);
    pthread_mutex_destroy(&cap->init_mu);
    free(cap);
}

cdv_ring_t *cdv_capture_ring(cdv_capture_t *cap) {
    return cap ? cap->ring : NULL;
}

const cdv_stats_t *cdv_capture_stats(cdv_capture_t *cap) {
    return cap ? &cap->stats : NULL;
}

const cdv_probe_t *cdv_capture_negotiated(cdv_capture_t *cap) {
    return cap ? &cap->probe : NULL;
}

void cdv_capture_dump_trace(const cdv_capture_t *cap, FILE *out, uint32_t max_entries) {
    if (!cap || !out) {
        return;
    }
    uint32_t count = atomic_load_explicit(&cap->assembler.trace_count, memory_order_relaxed);
    if (count > CDV_TRACE_CAPACITY) {
        count = CDV_TRACE_CAPACITY;
    }
    if (max_entries > 0u && count > max_entries) {
        count = max_entries;
    }
    fprintf(out, "\n=== First %u UVC Packets Trace ===\n", count);
    for (uint32_t i = 0; i < count; i++) {
        const cdv_trace_entry_t *e = &cap->assembler.trace[i];
        fprintf(out, "  #%03u: len=%4u hl=%2u bmhi=0x%02X (FID=%u EOF=%u ERR=%u) frStatus=0x%08X\n",
                i,
                e->len,
                e->hl,
                e->bmhi,
                e->bmhi & 1u,
                (e->bmhi >> 1) & 1u,
                (e->bmhi >> 6) & 1u,
                (uint32_t)e->fr_status);
    }
}
