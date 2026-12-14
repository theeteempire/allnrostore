/*
 * All NRO Store - MTP usb:ds transport for Switch 2 (kaiHEN).
 * SPDX-License-Identifier: ISC
 *
 * Based on NS2xUSBDirect's usb_transport.c (ISC, see
 * NOTICE-NS2x-ISC.txt), which is the implementation verified to enumerate on
 * Switch 2 hardware. The Kai-MTP version we shipped before called libnx's
 * generic usb:ds wrappers; on Switch 2 those use the wrong IPC shapes, so the
 * host either never saw a working configuration ("Code 10") or the bulk
 * completion events never fired.
 *
 * What is different on Switch 2 (result module 293, found on hardware):
 *  - IDsService commands match Switch 1 11.0.0+ (bind, RegisterInterface,
 *    GetState, string/device descriptors, BOS, Enable, GetSpeed).
 *  - IDsInterface cmd 0 RegisterEndpoint and cmd 1 GetSetupEvent are
 *    unchanged, but AppendConfigurationData is cmd 6 (Switch 1: 10; same
 *    arguments). cmd 5 (GetCtrlInCompletionEvent) fails with 2293-0605 and a
 *    malformed request can close the session (2001-0123).
 *  - IDsEndpoint is unchanged: PostBufferAsync / GetCompletionEvent /
 *    GetReportData all work.
 * So this file registers the interface and endpoints through the service
 * sessions directly, and configures descriptors with a "plan": the Switch 2
 * form first, then a probe of the other plausible forms (for a future
 * firmware change, or Switch 1). Every wait is sliced so cable pulls and the
 * stop flag are noticed promptly.
 */
#include "transport.h"
#include "status.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

#define MTP_VID 0x057e
#define MTP_PID 0x201d
static u16 g_pid = MTP_PID;    /* 201d = MTP identity, 201e = WinUSB/turbo identity */
#define WAIT_SLICE_NS 100000000ull /* 100 ms */
#define MAX_INTERFACE_SLOTS 4      /* libnx's TOTAL_INTERFACES */
#define RC_SESSION_CLOSED 0xF601u  /* KernelError_ConnectionClosed: 2001-0123 */

static UsbDsInterface g_intf_obj;
static UsbDsEndpoint g_ep_obj[3];
/* Second interface: vendor class, bulk in/out, for the fast data channel. */
static UsbDsInterface g_intf_v_obj;
static UsbDsEndpoint g_ep_v_obj[2];
static bool g_vendor_ok;
static UsbDsInterface *g_intf;
static UsbDsEndpoint *g_ep_in, *g_ep_out, *g_ep_irq;
static UsbDsInterface *g_intf_v;
static UsbDsEndpoint *g_v_in, *g_v_out;
static u8 *g_zlp_buf;
static bool g_up;
static bool g_rd_posted, g_wr_posted;
static u32 g_rd_urb, g_wr_urb;
/* Vendor channel (interface 1): its own endpoints and urb state. */
static bool g_v_rd_posted, g_v_wr_posted;
static u32 g_v_rd_urb, g_v_wr_urb;
static u32 g_v_mps = 512;
static u32 g_mps = 512;
static u32 g_logged_speed = 0xFFFFFFFFu;
static Result g_last_rc;
static const char *g_fail_step = "";
static const char *g_io_step = "";   /* which transport call is in flight */
static volatile int *g_stop;
static char g_serial[32] = "ALLNROSTORE001";

/* Diagnostics mirrored to usb.log by mtp_server_get_status(). */
static u32 g_plan_cmd = 0;
static bool g_plan_full, g_plan_super;
static bool g_generic_mode; /* libnx wrapper path (the 4.4.22 known-good one) */

/* Cable-pull recovery state (reset by tp_init). */
static bool g_was_configured;
static uint64_t g_detached_since_ms;
static bool g_any_configured;   /* the host configured us at least once */
static bool g_prefer_generic;   /* the libnx form is the one that enumerates here */
static bool g_fallback_tried;   /* this session already fell back once */
static uint64_t g_attached_since_ms; /* host attached but not configured since */

void tp_set_stop_flag(volatile int *flag) { g_stop = flag; }
void tp_set_pid(uint16_t pid) { if (pid) g_pid = pid; }
uint16_t tp_get_pid(void) { return g_pid; }

void tp_set_serial(const char *serial)
{
    if (serial && serial[0]) {
        strncpy(g_serial, serial, sizeof(g_serial) - 1);
        g_serial[sizeof(g_serial) - 1] = 0;
    }
}

u32 tp_last_result(void) { return g_last_rc; }
const char *tp_last_step(void) { return g_fail_step; }

void tp_setup_info(char *out, size_t size)
{
    if (!out || !size) return;
    snprintf(out, size,
             "%s transport cmd=%u%s%s serial=%s mps=%u",
             g_generic_mode ? "libnx" : "switch2",
             (unsigned)g_plan_cmd, g_plan_full ? " usb1" : "",
             g_plan_super ? " usb3" : "", g_serial, (unsigned)g_mps);
}

static bool stopping(void) { return g_stop && *g_stop; }

/* Short form for the activity list: "ok", "closed", "u605" (usb:ds module
 * 293), or the full 2XXX-YYYY code. */
static void rc_short(char *out, size_t n, Result rc)
{
    if (R_SUCCEEDED(rc))                 snprintf(out, n, "ok");
    else if (rc == RC_SESSION_CLOSED)    snprintf(out, n, "closed");
    else if (R_MODULE(rc) == 293)        snprintf(out, n, "u%u", R_DESCRIPTION(rc));
    else                                 snprintf(out, n, "%04u-%04u", 2000 + R_MODULE(rc), R_DESCRIPTION(rc));
}

/* One character per result, for command scans. */
static char rc_char(Result rc)
{
    if (R_SUCCEEDED(rc))              return 'o';
    if (rc == RC_SESSION_CLOSED)      return 'x';
    if (R_MODULE(rc) == 293)          return 'u';
    if (R_MODULE(rc) == 10 || R_MODULE(rc) == 11) return 's';
    if (R_MODULE(rc) == 1)            return 'k';
    return '?';
}

/* A fatal setup step: records which call failed, for the error screen. */
#define TRY(step, x) do { \
    Result _rc = (x); \
    if (R_FAILED(_rc)) { g_last_rc = _rc; g_fail_step = (step); return TP_ERROR; } \
} while (0)

/* ---- the configuration-call plan ------------------------------------------- */

typedef enum { BUF_MAP, BUF_AUTO, BUF_PTR } buf_kind_t;

typedef struct {
    u32        cmd;     /* IDsInterface command for AppendConfigurationData */
    buf_kind_t buf;     /* how the descriptor buffer is passed */
    bool       pre11;   /* {u8 interface, pad, u32 speed} instead of u32 speed */
    bool       blob;    /* whole descriptor set in one call per speed */
    bool       full;    /* also register USB 1 Full-Speed */
    bool       super;   /* also register USB 3 SuperSpeed */
} usb_plan_t;

/* libnx / haze on Switch 1 (11.0.0+). */
static const usb_plan_t k_libnx_plan = { 10, BUF_MAP, false, false, true, true };
/* Switch 2, verified on hardware: same arguments, cmd 6. */
static const usb_plan_t k_switch2_plan = { 6, BUF_MAP, false, false, true, true };

static const char *buf_name(buf_kind_t b)
{
    return b == BUF_AUTO ? "auto" : b == BUF_PTR ? "ptr" : "map";
}

/* ---- interface / endpoint objects ------------------------------------------ */

/* IDsService cmd 1 (RegisterInterface) on the first free slot. */
static Result register_interface(void)
{
    Service *ds = usbDsGetServiceSession();
    Result rc = 0;
    for (u8 slot = 0; slot < MAX_INTERFACE_SLOTS; slot++) {
        memset(&g_intf_obj, 0, sizeof(g_intf_obj));
        serviceAssumeDomain(ds);
        rc = serviceDispatchIn(ds, 1, slot, .out_num_objects = 1, .out_objects = &g_intf_obj.s);
        if (R_SUCCEEDED(rc)) {
            g_intf_obj.initialized = true;
            g_intf_obj.interface_index = slot;
            g_intf = &g_intf_obj;
            return 0;
        }
    }
    return rc;
}

/* IDsInterface cmd 0 (RegisterEndpoint), then IDsEndpoint cmd 2
 * (GetCompletionEvent), which the transfers wait on. `*event_step` tells the
 * caller which of the two failed. */
static Result register_endpoint(UsbDsEndpoint *ep, u8 address, bool *event_step)
{
    *event_step = false;
    memset(ep, 0, sizeof(*ep));
    serviceAssumeDomain(&g_intf->s);
    Result rc = serviceDispatchIn(&g_intf->s, 0, address, .out_num_objects = 1, .out_objects = &ep->s);
    if (R_FAILED(rc)) return rc;
    ep->initialized = true;

    *event_step = true;
    Handle h = INVALID_HANDLE;
    serviceAssumeDomain(&ep->s);
    rc = serviceDispatch(&ep->s, 2, .out_handle_attrs = { SfOutHandleAttr_HipcCopy }, .out_handles = &h);
    if (R_SUCCEEDED(rc)) eventLoadRemote(&ep->CompletionEvent, h, false);
    return rc;
}

/* Same as register_endpoint() but against a chosen interface. */
static Result register_endpoint_on(UsbDsInterface *intf, UsbDsEndpoint *ep,
                                   u8 address, bool *event_step)
{
    *event_step = false;
    memset(ep, 0, sizeof(*ep));
    serviceAssumeDomain(&intf->s);
    Result rc = serviceDispatchIn(&intf->s, 0, address, .out_num_objects = 1,
                                  .out_objects = &ep->s);
    if (R_FAILED(rc)) return rc;
    ep->initialized = true;
    *event_step = true;
    Handle h = INVALID_HANDLE;
    serviceAssumeDomain(&ep->s);
    rc = serviceDispatch(&ep->s, 2, .out_handle_attrs = { SfOutHandleAttr_HipcCopy },
                         .out_handles = &h);
    if (R_SUCCEEDED(rc)) eventLoadRemote(&ep->CompletionEvent, h, false);
    return rc;
}

/* Closes the endpoint and interface objects. Must run before usbDsExit(),
 * which closes the session they live in. Harmless after usb:ds has already
 * closed the session itself. */
static void release_objects(void)
{
    if (g_generic_mode) {
        /* libnx owns these objects; usbDsExit() closes them. */
        g_intf = NULL;
        g_ep_in = g_ep_out = g_ep_irq = NULL;
        g_rd_posted = g_wr_posted = false;
        g_generic_mode = false;
        return;
    }
    for (int i = 0; i < 3; i++) {
        UsbDsEndpoint *ep = &g_ep_obj[i];
        if (!ep->initialized) continue;
        usbDsEndpoint_Cancel(ep);
        eventClose(&ep->CompletionEvent);
        serviceAssumeDomain(&ep->s);
        serviceClose(&ep->s);
        ep->initialized = false;
    }
    if (g_intf_obj.initialized) {
        serviceAssumeDomain(&g_intf_obj.s);
        serviceClose(&g_intf_obj.s);
        g_intf_obj.initialized = false;
    }
    for (int i = 0; i < 2; i++) {
        UsbDsEndpoint *ep = &g_ep_v_obj[i];
        if (!ep->initialized) continue;
        usbDsEndpoint_Cancel(ep);
        eventClose(&ep->CompletionEvent);
        serviceAssumeDomain(&ep->s);
        serviceClose(&ep->s);
        ep->initialized = false;
    }
    if (g_intf_v_obj.initialized) {
        serviceAssumeDomain(&g_intf_v_obj.s);
        serviceClose(&g_intf_v_obj.s);
        g_intf_v_obj.initialized = false;
    }
    g_intf_v = NULL;
    g_v_in = g_v_out = NULL;
    g_vendor_ok = false;
    g_intf = NULL;
    g_ep_in = g_ep_out = g_ep_irq = NULL;
    g_rd_posted = g_wr_posted = false;
}

/* ---- descriptors ------------------------------------------------------------- */

typedef struct {
    struct usb_interface_descriptor intf;
    struct usb_endpoint_descriptor  in, out, irq;
} mtp_descs_t;

static const struct usb_ss_endpoint_companion_descriptor k_comp_bulk = {
    .bLength = sizeof(struct usb_ss_endpoint_companion_descriptor),
    .bDescriptorType = USB_DT_SS_ENDPOINT_COMPANION,
    .bMaxBurst = 0x0F, /* 16-packet bursts: matters for USB 3 throughput */
};
static const struct usb_ss_endpoint_companion_descriptor k_comp_irq = {
    .bLength = sizeof(struct usb_ss_endpoint_companion_descriptor),
    .bDescriptorType = USB_DT_SS_ENDPOINT_COMPANION,
    .wBytesPerInterval = 0x18,
};

/* BOS: USB 2.0 LPM + SuperSpeed capability, required for USB 3 hosts. */
static const u8 k_bos[0x16] = {
    0x05, USB_DT_BOS, 0x16, 0x00, 0x02,
    0x07, USB_DT_DEVICE_CAPABILITY, 0x02, 0x02, 0x00, 0x00, 0x00,
    0x0A, USB_DT_DEVICE_CAPABILITY, 0x03, 0x00, 0x0E, 0x00, 0x03, 0x00, 0x00, 0x00,
};

static void fill_descs(mtp_descs_t *d, u8 slot, u8 iInterface)
{
    *d = (mtp_descs_t){
        .intf = {
            .bLength            = USB_DT_INTERFACE_SIZE,
            .bDescriptorType    = USB_DT_INTERFACE,
            .bInterfaceNumber   = slot,
            .bNumEndpoints      = 3,
            .bInterfaceClass    = 0x06, /* Still Image */
            .bInterfaceSubClass = 0x01,
            .bInterfaceProtocol = 0x01, /* PIMA 15740 bulk-only */
            .iInterface         = iInterface,
        },
        .in = {
            .bLength = USB_DT_ENDPOINT_SIZE, .bDescriptorType = USB_DT_ENDPOINT,
            .bEndpointAddress = USB_ENDPOINT_IN + slot + 1,
            .bmAttributes = USB_TRANSFER_TYPE_BULK,
        },
        .out = {
            .bLength = USB_DT_ENDPOINT_SIZE, .bDescriptorType = USB_DT_ENDPOINT,
            .bEndpointAddress = USB_ENDPOINT_OUT + slot + 1,
            .bmAttributes = USB_TRANSFER_TYPE_BULK,
        },
        .irq = {
            .bLength = USB_DT_ENDPOINT_SIZE, .bDescriptorType = USB_DT_ENDPOINT,
            .bEndpointAddress = USB_ENDPOINT_IN + slot + 2,
            .bmAttributes = USB_TRANSFER_TYPE_INTERRUPT, .wMaxPacketSize = 0x18, .bInterval = 0x06,
        },
    };
}

/* One AppendConfigurationData call in the plan's form. */
static Result append_raw(const usb_plan_t *p, UsbDeviceSpeed speed, const void *buf, size_t size)
{
    const u32 attr = SfBufferAttr_In | (p->buf == BUF_AUTO ? SfBufferAttr_HipcAutoSelect
                                      : p->buf == BUF_PTR  ? SfBufferAttr_HipcPointer
                                                           : SfBufferAttr_HipcMapAlias);
    serviceAssumeDomain(&g_intf->s);
    if (p->pre11) {
        const struct { u8 intf_num; u8 pad[3]; u32 speed; } in = { g_intf->interface_index, {0}, speed };
        return serviceDispatchIn(&g_intf->s, p->cmd, in, .buffer_attrs = { attr }, .buffers = { { buf, size } });
    }
    const u32 in = speed;
    return serviceDispatchIn(&g_intf->s, p->cmd, in, .buffer_attrs = { attr }, .buffers = { { buf, size } });
}

/* Interface + endpoint descriptors for one speed. SuperSpeed adds an endpoint
 * companion after each endpoint. In blob mode they go in one call. */
static Result append_config(const usb_plan_t *p, UsbDeviceSpeed speed, mtp_descs_t *d, u16 bulk_mps)
{
    const bool ss = speed == UsbDeviceSpeed_Super;
    const struct { const void *p; size_t n; bool ss_only; } parts[] = {
        { &d->intf, USB_DT_INTERFACE_SIZE, false },
        { &d->in, USB_DT_ENDPOINT_SIZE, false },
        { &k_comp_bulk, USB_DT_SS_ENDPOINT_COMPANION_SIZE, true },
        { &d->out, USB_DT_ENDPOINT_SIZE, false },
        { &k_comp_bulk, USB_DT_SS_ENDPOINT_COMPANION_SIZE, true },
        { &d->irq, USB_DT_ENDPOINT_SIZE, false },
        { &k_comp_irq, USB_DT_SS_ENDPOINT_COMPANION_SIZE, true },
    };
    d->in.wMaxPacketSize = d->out.wMaxPacketSize = bulk_mps;

    if (p->blob) {
        u8 all[64];
        size_t n = 0;
        for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
            if (parts[i].ss_only && !ss) continue;
            memcpy(all + n, parts[i].p, parts[i].n);
            n += parts[i].n;
        }
        return append_raw(p, speed, all, n);
    }
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
        if (parts[i].ss_only && !ss) continue;
        Result rc = append_raw(p, speed, parts[i].p, parts[i].n);
        if (R_FAILED(rc)) return rc;
    }
    return 0;
}

typedef struct {
    struct usb_interface_descriptor intf;
    struct usb_endpoint_descriptor  in, out;
} vendor_descs_t;

/* Vendor interface: class 0xFF, two bulk endpoints, no interrupt endpoint.
 * Windows binds a separate driver to this interface only, so the Still Image
 * (MTP) interface keeps its own driver and Explorer keeps working. */
static void fill_descs_vendor(vendor_descs_t *d, u8 slot, u8 iInterface)
{
    *d = (vendor_descs_t){
        .intf = {
            .bLength            = USB_DT_INTERFACE_SIZE,
            .bDescriptorType    = USB_DT_INTERFACE,
            .bInterfaceNumber   = slot,
            .bNumEndpoints      = 2,
            .bInterfaceClass    = 0xFF, /* vendor specific */
            .bInterfaceSubClass = 0x00,
            .bInterfaceProtocol = 0x00,
            .iInterface         = iInterface,
        },
        .in = {
            .bLength = USB_DT_ENDPOINT_SIZE, .bDescriptorType = USB_DT_ENDPOINT,
            .bEndpointAddress = USB_ENDPOINT_IN + 4,
            .bmAttributes = USB_TRANSFER_TYPE_BULK,
        },
        .out = {
            .bLength = USB_DT_ENDPOINT_SIZE, .bDescriptorType = USB_DT_ENDPOINT,
            .bEndpointAddress = USB_ENDPOINT_OUT + 4,
            .bmAttributes = USB_TRANSFER_TYPE_BULK,
        },
    };
}

static void append_config_vendor(const usb_plan_t *p, UsbDeviceSpeed speed,
                                 vendor_descs_t *d, u16 bulk_mps)
{
    const bool ss = speed == UsbDeviceSpeed_Super;
    d->in.wMaxPacketSize = d->out.wMaxPacketSize = bulk_mps;
    UsbDsInterface *saved = g_intf;
    g_intf = g_intf_v;
    append_raw(p, speed, &d->intf, USB_DT_INTERFACE_SIZE);
    append_raw(p, speed, &d->in, USB_DT_ENDPOINT_SIZE);
    if (ss) append_raw(p, speed, &k_comp_bulk, USB_DT_SS_ENDPOINT_COMPANION_SIZE);
    append_raw(p, speed, &d->out, USB_DT_ENDPOINT_SIZE);
    if (ss) append_raw(p, speed, &k_comp_bulk, USB_DT_SS_ENDPOINT_COMPANION_SIZE);
    g_intf = saved;
}

/* Registers the vendor interface on the next free slot. Returns false (and
 * leaves MTP untouched) when the console refuses it. */
static bool setup_vendor_interface(const usb_plan_t *p, u8 first_slot)
{
    static const u16 langs[] = { 0x0409 };
    Service *ds = usbDsGetServiceSession();
    u8 slot = first_slot;
    Result rc = 0;
    for (; slot < MAX_INTERFACE_SLOTS; slot++) {
        memset(&g_intf_v_obj, 0, sizeof(g_intf_v_obj));
        serviceAssumeDomain(ds);
        rc = serviceDispatchIn(ds, 1, slot, .out_num_objects = 1,
                               .out_objects = &g_intf_v_obj.s);
        if (R_SUCCEEDED(rc)) break;
    }
    if (R_FAILED(rc)) return false;
    g_intf_v_obj.initialized = true;
    g_intf_v_obj.interface_index = slot;
    g_intf_v = &g_intf_v_obj;

    (void)langs;
    u8 iInterface = 0;
    usbDsAddUsbStringDescriptor(&iInterface, "Data");
    vendor_descs_t d;
    fill_descs_vendor(&d, slot, iInterface);
    if (p->full)  append_config_vendor(p, UsbDeviceSpeed_Full, &d, 0x40);
    append_config_vendor(p, UsbDeviceSpeed_High, &d, 0x200);
    if (p->super) append_config_vendor(p, UsbDeviceSpeed_Super, &d, 0x400);

    bool ev = false;
    if (R_FAILED(register_endpoint_on(g_intf_v, &g_ep_v_obj[0], d.in.bEndpointAddress, &ev))) return false;
    g_v_in = &g_ep_v_obj[0];
    if (R_FAILED(register_endpoint_on(g_intf_v, &g_ep_v_obj[1], d.out.bEndpointAddress, &ev))) return false;
    g_v_out = &g_ep_v_obj[1];
    return true;
}

static void fill_device_descriptor(struct usb_device_descriptor *dev, u8 iManufacturer, u8 iProduct, u8 iSerial)
{
    *dev = (struct usb_device_descriptor){
        .bLength            = USB_DT_DEVICE_SIZE,
        .bDescriptorType    = USB_DT_DEVICE,
        .bcdUSB             = 0x0200,
        .bDeviceClass       = 0x00, /* class is defined per interface */
        .bDeviceSubClass    = 0x00,
        .bDeviceProtocol    = 0x00,
        .bMaxPacketSize0    = 0x40,
        .idVendor           = MTP_VID,
        .idProduct          = g_pid,
        .bcdDevice          = 0x0100,
        .iManufacturer      = iManufacturer,
        .iProduct           = iProduct,
        .iSerialNumber      = iSerial,
        .bNumConfigurations = 0x01,
    };
}

/* USB 2 High-Speed is required. Full-Speed (USB 1) and SuperSpeed (USB 3) are
 * extras: a speed whose descriptors usb:ds refuses is dropped from the plan
 * (and noted in the log) instead of failing the whole app. */
static int setup_device(usb_plan_t *p, bool quiet)
{
    static const u16 langs[] = { 0x0409 }; /* en-US */
    u8 iManufacturer = 0, iProduct = 0, iSerial = 0, iInterface = 0;
    struct usb_device_descriptor dev;
    char s[16];
    Result rc;

    g_generic_mode = false; /* raw service sessions below */
    TRY("language string", usbDsAddUsbLanguageStringDescriptor(NULL, langs, 1));
    TRY("string descriptors", usbDsAddUsbStringDescriptor(&iManufacturer, "Nintendo"));
    TRY("string descriptors", usbDsAddUsbStringDescriptor(&iProduct, "Nintendo Switch 2"));
    TRY("string descriptors", usbDsAddUsbStringDescriptor(&iSerial, g_serial));

    fill_device_descriptor(&dev, iManufacturer, iProduct, iSerial);
    TRY("USB 2 device descriptor", usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_High, &dev));
    if (p->full) {
        dev.bcdUSB = 0x0110;
        if (R_FAILED(rc = usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_Full, &dev))) {
            p->full = false;
            if (!quiet) { rc_short(s, sizeof(s), rc); status_log("USB: USB 1 descriptor refused (%s), skipped", s); }
        }
    }
    if (p->super) {
        rc = usbDsSetBinaryObjectStore(k_bos, sizeof(k_bos));
        if (R_SUCCEEDED(rc)) {
            dev.bcdUSB = 0x0300;
            dev.bMaxPacketSize0 = 0x09; /* 2^9 = 512 for SuperSpeed EP0 */
            rc = usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_Super, &dev);
        }
        if (R_FAILED(rc)) {
            p->super = false;
            if (!quiet) { rc_short(s, sizeof(s), rc); status_log("USB: USB 3 descriptor refused (%s), skipped", s); }
        }
    }

    TRY("register interface", register_interface());
    TRY("string descriptors", usbDsAddUsbStringDescriptor(&iInterface, "MTP")); /* Windows keys on this string */

    mtp_descs_t d;
    fill_descs(&d, g_intf->interface_index, iInterface);
    if (p->full)  TRY("USB 1 configuration", append_config(p, UsbDeviceSpeed_Full, &d, 0x40));
    TRY("USB 2 configuration", append_config(p, UsbDeviceSpeed_High, &d, 0x200));
    if (p->super) TRY("USB 3 configuration", append_config(p, UsbDeviceSpeed_Super, &d, 0x400));

    bool ev;
    rc = register_endpoint(&g_ep_obj[0], d.in.bEndpointAddress, &ev);
    TRY(ev ? "bulk IN endpoint event" : "register bulk IN endpoint", rc);
    g_ep_in = &g_ep_obj[0];
    rc = register_endpoint(&g_ep_obj[1], d.out.bEndpointAddress, &ev);
    TRY(ev ? "bulk OUT endpoint event" : "register bulk OUT endpoint", rc);
    g_ep_out = &g_ep_obj[1];
    rc = register_endpoint(&g_ep_obj[2], d.irq.bEndpointAddress, &ev);
    TRY(ev ? "interrupt endpoint event" : "register interrupt endpoint", rc);
    g_ep_irq = &g_ep_obj[2];
    /* Optional: vendor interface for the fast data channel. Failure here is
     * not fatal: MTP keeps working exactly as before. */
    g_vendor_ok = setup_vendor_interface(p, (u8)(g_intf->interface_index + 1));
    status_log(g_vendor_ok ? "USB: composite MTP + vendor interface ready"
                           : "USB: vendor interface refused, MTP only");
    TRY("enable device", usbDsEnable());

    g_plan_cmd = p->cmd;
    g_plan_full = p->full;
    g_plan_super = p->super;
    return TP_OK;
}

/* The libnx-wrapper sequence used by All NRO Store 4.4.22 (known good on the
 * user's console). Copied verbatim from that release - descriptor order, BOS
 * placement, interrupt packet size and SetZlt call all matter for Windows'
 * WUDFWpdMtp enumeration. It is the safety net when a firmware implements
 * usb:ds closer to Switch 1 than to the native form above. */
static Result append_speed_config(UsbDeviceSpeed speed,
                                  const struct usb_interface_descriptor *intf,
                                  const struct usb_endpoint_descriptor *eps,
                                  const struct usb_ss_endpoint_companion_descriptor *comp)
{
    Result rc = usbDsInterface_AppendConfigurationData(g_intf, speed, intf, USB_DT_INTERFACE_SIZE);
    if (R_FAILED(rc)) return rc;
    for (int i = 0; i < 3; i++) {
        rc = usbDsInterface_AppendConfigurationData(g_intf, speed, &eps[i], USB_DT_ENDPOINT_SIZE);
        if (R_FAILED(rc)) return rc;
        if (comp) {
            rc = usbDsInterface_AppendConfigurationData(g_intf, speed, &comp[i], USB_DT_SS_ENDPOINT_COMPANION_SIZE);
            if (R_FAILED(rc)) return rc;
        }
    }
    return 0;
}

static int setup_device_generic(bool quiet)
{
    (void)quiet;
    static const u16 langs[1] = { 0x0409 }; /* en-US */
    u8 iManufacturer = 0, iProduct = 0, iSerial = 0, iInterface = 0;

    g_generic_mode = true;
    TRY("language string",    usbDsAddUsbLanguageStringDescriptor(NULL, langs, 1));
    TRY("manufacturer str",   usbDsAddUsbStringDescriptor(&iManufacturer, "Nintendo"));
    TRY("product str",        usbDsAddUsbStringDescriptor(&iProduct, "Nintendo Switch 2"));
    TRY("serial str",         usbDsAddUsbStringDescriptor(&iSerial, g_serial));
    TRY("interface str",      usbDsAddUsbStringDescriptor(&iInterface, "MTP"));

    struct usb_device_descriptor dev = {
        .bLength            = USB_DT_DEVICE_SIZE,
        .bDescriptorType    = USB_DT_DEVICE,
        .bcdUSB             = 0x0110,
        .bDeviceClass       = 0x00,
        .bDeviceSubClass    = 0x00,
        .bDeviceProtocol    = 0x00,
        .bMaxPacketSize0    = 0x40,
        .idVendor           = MTP_VID,
        .idProduct          = g_pid,
        .bcdDevice          = 0x0100,
        .iManufacturer      = iManufacturer,
        .iProduct           = iProduct,
        .iSerialNumber      = iSerial,
        .bNumConfigurations = 0x01,
    };
    TRY("USB 1 device desc",  usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_Full, &dev));
    dev.bcdUSB = 0x0200;
    TRY("USB 2 device desc",  usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_High, &dev));
    dev.bcdUSB = 0x0300;
    dev.bMaxPacketSize0 = 0x09; /* 2^9 = 512 bytes for SuperSpeed EP0 */
    TRY("USB 3 device desc",  usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_Super, &dev));
    TRY("USB 3 BOS desc",     usbDsSetBinaryObjectStore(k_bos, sizeof(k_bos)));

    TRY("register interface", usbDsRegisterInterface(&g_intf));
    u8 num = g_intf->interface_index;

    struct usb_interface_descriptor intf = {
        .bLength            = USB_DT_INTERFACE_SIZE,
        .bDescriptorType    = USB_DT_INTERFACE,
        .bInterfaceNumber   = num,
        .bNumEndpoints      = 3,
        .bInterfaceClass    = 0x06, /* Still Image / PTP / MTP */
        .bInterfaceSubClass = 0x01,
        .bInterfaceProtocol = 0x01,
        .iInterface         = iInterface,
    };

    u8 addr_in   = (u8)(USB_ENDPOINT_IN  | (num + 1));
    u8 addr_out  = (u8)(USB_ENDPOINT_OUT | (num + 1));
    u8 addr_intr = (u8)(USB_ENDPOINT_IN  | (num + 2));

    struct usb_endpoint_descriptor eps[3] = {
        { USB_DT_ENDPOINT_SIZE, USB_DT_ENDPOINT, addr_in,   USB_TRANSFER_TYPE_BULK,      0x0040, 0 },
        { USB_DT_ENDPOINT_SIZE, USB_DT_ENDPOINT, addr_out,  USB_TRANSFER_TYPE_BULK,      0x0040, 0 },
        { USB_DT_ENDPOINT_SIZE, USB_DT_ENDPOINT, addr_intr, USB_TRANSFER_TYPE_INTERRUPT, 0x001C, 6 },
    };
    TRY("USB 1 config", append_speed_config(UsbDeviceSpeed_Full, &intf, eps, NULL));

    eps[0].wMaxPacketSize = eps[1].wMaxPacketSize = 0x0200;
    TRY("USB 2 config", append_speed_config(UsbDeviceSpeed_High, &intf, eps, NULL));

    eps[0].wMaxPacketSize = eps[1].wMaxPacketSize = 0x0400;
    struct usb_ss_endpoint_companion_descriptor comp[3] = {
        { sizeof(comp[0]), USB_DT_SS_ENDPOINT_COMPANION, 0x0F, 0, 0 },    /* 16-packet SuperSpeed bursts */
        { sizeof(comp[0]), USB_DT_SS_ENDPOINT_COMPANION, 0x0F, 0, 0 },
        { sizeof(comp[0]), USB_DT_SS_ENDPOINT_COMPANION, 0x00, 0, 0x1C },
    };
    TRY("USB 3 config", append_speed_config(UsbDeviceSpeed_Super, &intf, eps, comp));

    TRY("register EP IN",   usbDsInterface_RegisterEndpoint(g_intf, &g_ep_in,  addr_in));
    TRY("register EP OUT",  usbDsInterface_RegisterEndpoint(g_intf, &g_ep_out, addr_out));
    TRY("register EP IRQ",  usbDsInterface_RegisterEndpoint(g_intf, &g_ep_irq, addr_intr));
    TRY("enable interface", usbDsInterface_EnableInterface(g_intf));

    /* Multi-chunk data phases are posted across separate buffers: do not let
     * the controller auto-append a ZLP after every buffer! */
    (void)usbDsEndpoint_SetZlt(g_ep_in, false);

    TRY("enable usb:ds",    usbDsEnable());

    g_plan_cmd = 10;
    g_plan_full = true;
    g_plan_super = true;
    return TP_OK;
}

/* Opens usb:ds and applies one descriptor plan. Cleans up on failure so the
 * next strategy starts from a fresh session. */
static int open_plan(usb_plan_t *p, bool quiet)
{
    TRY("open usb:ds", usbDsInitialize());
    int r = setup_device(p, quiet);
    if (r == TP_OK) {
        g_up = true;
        return TP_OK;
    }
    release_objects();
    usbDsExit();
    return r;
}

static int open_generic(void)
{
    TRY("open usb:ds (libnx)", usbDsInitialize());
    int r = setup_device_generic(true);
    if (r == TP_OK) {
        g_up = true;
        return TP_OK;
    }
    release_objects();
    usbDsExit();
    return r;
}

static void rc_short_log(const char *what, const char *step, Result rc)
{
    char s[16];
    rc_short(s, sizeof(s), rc);
    status_log("!! %s: %s %s", what, step ? step : "?", s);
}

/* ---- probe: find the AppendConfigurationData form this console takes ------------
 * Every attempt runs in its own session: usb:ds closes a session after a
 * request it doesn't accept, and nothing is enabled, so no host sees them. */

static Result probe_open(void)
{
    struct usb_device_descriptor dev;
    Result rc = usbDsInitialize();
    if (R_FAILED(rc)) return rc;
    fill_device_descriptor(&dev, 0, 0, 0);
    usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_High, &dev);
    dev.bcdUSB = 0x0110;
    usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_Full, &dev);
    usbDsSetBinaryObjectStore(k_bos, sizeof(k_bos));
    dev.bcdUSB = 0x0300;
    dev.bMaxPacketSize0 = 0x09;
    usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_Super, &dev);
    rc = register_interface();
    if (R_FAILED(rc)) usbDsExit();
    return rc;
}

static void probe_close(void)
{
    release_objects();
    usbDsExit();
}

/* The interface descriptor alone (or the whole set, in blob mode) at `speed`. */
static Result probe_append(const usb_plan_t *p, UsbDeviceSpeed speed)
{
    Result rc = probe_open();
    if (R_FAILED(rc)) return rc;
    mtp_descs_t d;
    fill_descs(&d, g_intf->interface_index, 0);
    u16 mps = speed == UsbDeviceSpeed_Super ? 0x400 : speed == UsbDeviceSpeed_Full ? 0x40 : 0x200;
    if (p->blob) {
        rc = append_config(p, speed, &d, mps);
    } else {
        d.in.wMaxPacketSize = d.out.wMaxPacketSize = mps;
        rc = append_raw(p, speed, &d.intf, USB_DT_INTERFACE_SIZE);
    }
    probe_close();
    return rc;
}

/* A command that takes nothing and returns one copy handle (an event getter). */
static Result probe_event_shape(u32 cmd)
{
    Result rc = probe_open();
    if (R_FAILED(rc)) return rc;
    Handle h = INVALID_HANDLE;
    serviceAssumeDomain(&g_intf->s);
    rc = serviceDispatch(&g_intf->s, cmd, .out_handle_attrs = { SfOutHandleAttr_HipcCopy }, .out_handles = &h);
    if (R_SUCCEEDED(rc) && h != INVALID_HANDLE) svcCloseHandle(h);
    probe_close();
    return rc;
}

/* With a working plan: the full High-Speed set, then the bulk IN endpoint. */
static void probe_endpoint(const usb_plan_t *p)
{
    char a[16], b[16];
    Result rc = probe_open();
    if (R_FAILED(rc)) return;
    mtp_descs_t d;
    fill_descs(&d, g_intf->interface_index, 0);
    rc = append_config(p, UsbDeviceSpeed_High, &d, 0x200);
    if (R_FAILED(rc)) {
        rc_short(a, sizeof(a), rc);
        status_log("probe: full USB 2 set with that form: %s", a);
    } else {
        bool ev;
        rc = register_endpoint(&g_ep_obj[0], d.in.bEndpointAddress, &ev);
        rc_short(a, sizeof(a), ev ? 0 : rc);
        if (ev) rc_short(b, sizeof(b), rc); else snprintf(b, sizeof(b), "-");
        status_log("probe endpoint: register %s, completion event %s", a, b);
    }
    probe_close();
}

/* Fills *out with the first configuration form that works for High-Speed,
 * with Full / Super enabled where they work too. Logs everything it tries. */
static bool probe(usb_plan_t *out)
{
    static const struct { buf_kind_t buf; bool pre11; } forms[] = {
        { BUF_MAP, false }, { BUF_AUTO, false }, { BUF_PTR, false }, { BUF_MAP, true },
    };
    char h[16], f[16], s[16], line[STATUS_LINE_LEN];
    bool have = false;

    /* 1. cmd 10 in each form, at each speed. */
    for (size_t i = 0; i < sizeof(forms) / sizeof(forms[0]); i++) {
        usb_plan_t p = { 10, forms[i].buf, forms[i].pre11, false, false, false };
        Result rh = probe_append(&p, UsbDeviceSpeed_High);
        Result rf = probe_append(&p, UsbDeviceSpeed_Full);
        Result rs = probe_append(&p, UsbDeviceSpeed_Super);
        rc_short(h, sizeof(h), rh); rc_short(f, sizeof(f), rf); rc_short(s, sizeof(s), rs);
        status_log("probe c10 %s%s: usb2 %s, usb1 %s, usb3 %s", buf_name(p.buf), p.pre11 ? "+pre11" : "", h, f, s);
        if (!have && R_SUCCEEDED(rh)) {
            *out = p;
            out->full = R_SUCCEEDED(rf);
            out->super = R_SUCCEEDED(rs);
            have = true;
        }
    }

    /* 2. The whole USB 2 set in one call. */
    {
        usb_plan_t p = k_libnx_plan;
        p.blob = true;
        p.full = p.super = false;
        Result rb = probe_append(&p, UsbDeviceSpeed_High);
        rc_short(h, sizeof(h), rb);
        status_log("probe c10 map, whole USB 2 set in one call: %s", h);
        if (!have && R_SUCCEEDED(rb)) {
            *out = p;
            out->full = R_SUCCEEDED(probe_append(&p, UsbDeviceSpeed_Full));
            out->super = R_SUCCEEDED(probe_append(&p, UsbDeviceSpeed_Super));
            have = true;
        }
    }

    /* 3. Every command 0-15 in libnx's AppendConfigurationData shape. */
    {
        char map[17] = {0};
        int first = -1;
        for (u32 cmd = 0; cmd < 16; cmd++) {
            usb_plan_t p = k_libnx_plan;
            p.cmd = cmd;
            Result rc = probe_append(&p, UsbDeviceSpeed_High);
            map[cmd] = rc_char(rc);
            /* 0 (RegisterEndpoint) and 1 (GetSetupEvent) are known to be other
             * commands on Switch 2; a lenient server could still accept this. */
            if (first < 0 && cmd > 1 && cmd != 10 && R_SUCCEEDED(rc)) first = (int)cmd;
        }
        snprintf(line, sizeof(line), "probe config shape, cmd 0-15: %s", map);
        status_log("%s", line);
        if (!have && first >= 0) {
            usb_plan_t p = k_libnx_plan;
            p.cmd = (u32)first;
            p.full = p.super = false;
            *out = p;
            out->full = R_SUCCEEDED(probe_append(&p, UsbDeviceSpeed_Full));
            out->super = R_SUCCEEDED(probe_append(&p, UsbDeviceSpeed_Super));
            have = true;
        }
    }

    /* 4. Every command 0-15 as an event getter (maps the interface's table). */
    {
        char map[17] = {0};
        for (u32 cmd = 0; cmd < 16; cmd++) map[cmd] = rc_char(probe_event_shape(cmd));
        status_log("probe event shape,  cmd 0-15: %s", map);
    }

    /* 5. Endpoints, with the form that works. */
    if (have) probe_endpoint(out);
    return have;
}

int tp_init(void)
{
    g_fail_step = "";
    g_logged_speed = 0xFFFFFFFFu;
    g_was_configured = false;
    g_detached_since_ms = 0;
    g_any_configured = false;
    g_fallback_tried = false;

    if (!g_zlp_buf) {
        g_zlp_buf = aligned_alloc(0x1000, 0x1000);
        if (!g_zlp_buf) {
            g_fail_step = "alloc zlp buffer";
            g_last_rc = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
            return TP_ERROR;
        }
        memset(g_zlp_buf, 0, 0x1000);
    }

    /* 0. A previous session already proved the libnx form is what the host
     *    enumerates here, so keep using it after a cable pull. */
    if (g_prefer_generic) {
        if (open_generic() == TP_OK) {
            status_log("USB: libnx transport ready (cmd 10)");
            return TP_OK;
        }
        rc_short_log("USB libnx form", g_fail_step, g_last_rc);
        g_prefer_generic = false;
    }

    /* 1. The native Switch 2 form (cmd 6, raw endpoint sessions). Opens
     *    usb:ds through kaiHEN's SM proxy and binds this process. */
    usb_plan_t plan = k_switch2_plan;
    if (open_plan(&plan, false) == TP_OK) {
        status_log("USB: Switch 2 transport ready (cmd 6)%s%s",
                   plan.full ? ", usb1" : "", plan.super ? ", usb3" : "");
        return TP_OK;
    }
    rc_short_log("USB switch2 form", g_fail_step, g_last_rc);

    /* 2. The libnx-wrapper form (what 4.4.22 shipped and the user's console
     *    accepted). Keeps enumeration working if a firmware moves the IPC. */
    if (open_generic() == TP_OK) {
        g_prefer_generic = true;
        status_log("USB: libnx transport ready (cmd 10)");
        return TP_OK;
    }
    rc_short_log("USB libnx form", g_fail_step, g_last_rc);

    /* 3. Unknown future shape: probe every plausible form, then set up with
     *    the first one that works. */
    usb_plan_t found;
    if (!probe(&found)) {
        status_log("!! USB: no configuration form worked (log above)");
        return TP_ERROR;
    }
    status_log("USB: retry with cmd %u %s%s%s, usb1 %s, usb3 %s", (unsigned)found.cmd, buf_name(found.buf),
               found.pre11 ? "+pre11" : "", found.blob ? " one-call" : "",
               found.full ? "on" : "off", found.super ? "on" : "off");
    if (open_plan(&found, true) == TP_OK) {
        status_log("USB: setup OK");
        return TP_OK;
    }
    return TP_ERROR;
}

void tp_exit(void)
{
    tp_abort();
    release_objects();
    usbDsExit(); /* disables the device, detaches from the host */
    g_up = false;
    g_logged_speed = 0xFFFFFFFFu;
    g_was_configured = false;
    g_detached_since_ms = 0;
    g_any_configured = false;
}

int tp_is_configured(void)
{
    UsbState s;
    return R_SUCCEEDED(usbDsGetState(&s)) && s == UsbState_Configured;
}

static void refresh_speed(void)
{
    UsbDeviceSpeed sp;
    if (R_FAILED(usbDsGetSpeed(&sp))) { g_mps = 512; return; }
    g_mps = sp == UsbDeviceSpeed_Super ? 1024 : sp == UsbDeviceSpeed_Full ? 64 : 512;
    if ((u32)sp != g_logged_speed) {
        g_logged_speed = (u32)sp;
        status_log("USB: %s (mps=%u)",
                   g_mps >= 1024 ? "USB 3.0 SuperSpeed" : g_mps >= 512 ? "USB 2.0 High-Speed" : "USB 1.1 Full-Speed",
                   (unsigned)g_mps);
    }
}

int tp_wait_configured(uint32_t timeout_ms)
{
    u64 waited = 0, limit = (u64)timeout_ms * 1000000ull;
    for (;;) {
        if (stopping()) return TP_STOPPED;
        UsbState st = UsbState_Detached;
        Result rc = usbDsGetState(&st);
        if (R_SUCCEEDED(rc) && st == UsbState_Configured) {
            g_was_configured = true;
            g_any_configured = true;
            g_detached_since_ms = 0;
            refresh_speed();
            return TP_OK;
        }

        /* The console says a host is attached but it never configured us:
         * Windows rejected the descriptor set (the "Code 10" symptom). Once
         * per session, after 6 s attached, rebuild as the libnx form - the
         * path 4.4.22 proved working on this console. A console with no cable
         * never trips this, and a normal enumeration configures within ms. */
        if (R_SUCCEEDED(rc) && st == UsbState_Attached) {
            if (!g_attached_since_ms) g_attached_since_ms = status_now_ms();
        } else {
            g_attached_since_ms = 0;
        }
        if (!g_any_configured && !g_fallback_tried && g_up && g_attached_since_ms &&
            status_now_ms() - g_attached_since_ms >= 6000) {
            g_fallback_tried = true;
            status_log("USB: host attached but never configured usb, retrying as libnx form");
            tp_exit();
            g_prefer_generic = true; /* tp_init() starts with the libnx form */
            if (tp_init() != TP_OK) return TP_ERROR;
            continue;
        }

        /* A cable pull leaves us: re-register usb:ds after it stayed
         * detached for 1.5 s, so replugging enumerates from scratch. The
         * delay is deliberate - host port resets during enumeration also
         * report Detached and must not tear the session down. */
        if (g_was_configured && R_SUCCEEDED(rc) && st == UsbState_Detached) {
            uint64_t now = status_now_ms();
            if (!g_detached_since_ms) {
                g_detached_since_ms = now;
            } else if (now - g_detached_since_ms >= 1500) {
                g_was_configured = false;
                g_detached_since_ms = 0;
                tp_exit();
                if (tp_init() != TP_OK) return TP_ERROR;
                continue;
            }
        } else {
            g_detached_since_ms = 0;
        }

        if (timeout_ms && waited >= limit) return TP_TIMEOUT;
        Event *ev = usbDsGetStateChangeEvent();
        if (R_SUCCEEDED(eventWait(ev, WAIT_SLICE_NS))) eventClear(ev);
        waited += WAIT_SLICE_NS;
    }
}

uint32_t tp_max_packet(void) { return g_mps; }

/* Cancels the URB on `ep` and waits (bounded) for its completion so the
 * buffer is no longer owned by the controller when we return. */
static void cancel_ep(UsbDsEndpoint *ep, bool *posted)
{
    if (!*posted || !ep) return;
    usbDsEndpoint_Cancel(ep);
    if (R_SUCCEEDED(eventWait(&ep->CompletionEvent, 500000000ull)))
        eventClear(&ep->CompletionEvent);
    UsbDsReportData rep;
    usbDsEndpoint_GetReportData(ep, &rep);
    *posted = false;
}

void tp_abort(void)
{
    cancel_ep(g_ep_out, &g_rd_posted);
    cancel_ep(g_ep_in, &g_wr_posted);
}

static int post(UsbDsEndpoint *ep, const void *buf, uint32_t size, u32 *urb, bool *posted)
{
    if (!g_up || !ep || !tp_is_configured()) { g_fail_step = g_io_step; return TP_DISCONNECTED; }
    /* usb:ds DMA needs page-aligned buffers. A zero-length status stage still
     * needs a valid pointer, so use the scratch page (same as Kai-MTP). */
    void *ptr = (size == 0 && !buf) ? (void *)g_zlp_buf : (void *)buf;
    Result rc = usbDsEndpoint_PostBufferAsync(ep, ptr, size, urb);
    if (R_FAILED(rc)) {
        g_last_rc = rc;
        g_fail_step = g_io_step;
        return tp_is_configured() ? TP_ERROR : TP_DISCONNECTED;
    }
    *posted = true;
    return TP_OK;
}

static int complete(UsbDsEndpoint *ep, u32 urb, bool *posted, uint32_t *transferred, uint32_t timeout_ms)
{
    u64 waited = 0, limit = (u64)timeout_ms * 1000000ull;
    *transferred = 0;
    for (;;) {
        if (R_SUCCEEDED(eventWait(&ep->CompletionEvent, WAIT_SLICE_NS))) {
            eventClear(&ep->CompletionEvent);
            UsbDsReportData rep;
            u32 got = 0;
            Result rc = usbDsEndpoint_GetReportData(ep, &rep);
            if (R_SUCCEEDED(rc)) rc = usbDsParseReportData(&rep, urb, NULL, &got);
            if (rc == MAKERESULT(Module_Libnx, LibnxError_NotFound)) continue; /* stale URB */
            *posted = false;
            if (R_FAILED(rc)) {
                g_last_rc = rc;
                g_fail_step = g_io_step;
                return tp_is_configured() ? TP_ERROR : TP_DISCONNECTED;
            }
            *transferred = got;
            return TP_OK;
        }
        waited += WAIT_SLICE_NS;
        int why = stopping() ? TP_STOPPED
                : !tp_is_configured() ? TP_DISCONNECTED
                : (timeout_ms && waited >= limit) ? TP_TIMEOUT : TP_OK;
        if (why != TP_OK) {
            g_fail_step = g_io_step;
            cancel_ep(ep, posted);
            return why;
        }
    }
}

int tp_read_begin(void *buf, uint32_t size)        { g_io_step = "read_begin"; return post(g_ep_out, buf, size, &g_rd_urb, &g_rd_posted); }
int tp_write_begin(const void *buf, uint32_t size) { g_io_step = "write_begin"; return post(g_ep_in,  buf, size, &g_wr_urb, &g_wr_posted); }
int tp_read_end(uint32_t *n, uint32_t timeout_ms)  { g_io_step = "read_end"; return complete(g_ep_out, g_rd_urb, &g_rd_posted, n, timeout_ms); }
int tp_write_end(uint32_t *n, uint32_t timeout_ms) { g_io_step = "write_end"; return complete(g_ep_in,  g_wr_urb, &g_wr_posted, n, timeout_ms); }

/* ---- vendor channel (interface 1) ----------------------------------------
 * Served by its own thread. Separate endpoints and separate posted/urb state,
 * so it can run while the MTP responder is blocked inside a transfer. */
bool tp_vendor_ready(void) { return g_v_in != NULL && g_v_out != NULL; }
uint32_t tp_vendor_mps(void) { return g_v_mps; }

int tp_vendor_read_begin(void *buf, uint32_t size)
{ g_io_step = "v_read_begin"; return post(g_v_out, buf, size, &g_v_rd_urb, &g_v_rd_posted); }
int tp_vendor_read_end(uint32_t *n, uint32_t timeout_ms)
{ g_io_step = "v_read_end"; return complete(g_v_out, g_v_rd_urb, &g_v_rd_posted, n, timeout_ms); }
int tp_vendor_write_begin(const void *buf, uint32_t size)
{ g_io_step = "v_write_begin"; return post(g_v_in, buf, size, &g_v_wr_urb, &g_v_wr_posted); }
int tp_vendor_write_end(uint32_t *n, uint32_t timeout_ms)
{ g_io_step = "v_write_end"; return complete(g_v_in, g_v_wr_urb, &g_v_wr_posted, n, timeout_ms); }
