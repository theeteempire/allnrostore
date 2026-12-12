/*
 * Kai-MTP - usb:ds transport (Switch 2 SuperSpeed USB 3.0 + High-Speed USB 2.0).
 * SPDX-License-Identifier: ISC
 *
 * Uses libounce's Switch 2 usb:ds implementation directly:
 *  - Registers Full-Speed (USB 1.1), High-Speed (USB 2.0), and SuperSpeed (USB 3.0)
 *    descriptors with BOS + 16-packet burst Endpoint Companions (bMaxBurst = 0x0F).
 *  - Calls usbDsInterface_EnableInterface() and usbDsEndpoint_SetZlt(epIn, false)
 *    before usbDsEnable() — required for clean Windows USB 3.0 xHCI enumeration!
 *  - Automatically re-initializes usb:ds when the cable is detached so hot-replugging
 *    a USB 3.0 cable enumerates cleanly every time.
 *  - Properly ignores stale LibnxError_NotFound completions on shared endpoint events.
 */
#include "transport.h"
#include "status.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

#define MTP_VID        0x057Eu
#define MTP_PID        0x201Du
#define WAIT_SLICE_NS  100000000ull   /* 100 ms */

static UsbDsInterface *g_intf;
static UsbDsEndpoint  *g_ep_in, *g_ep_out, *g_ep_irq;
static u8             *g_zlp_buf;
static bool            g_up;
static bool            g_rd_posted, g_wr_posted;
static u32             g_rd_urb, g_wr_urb;
static u32             g_mps = 512;
static u32             g_logged_speed = 0xFFFFFFFFu;
static bool            g_was_configured;
static uint64_t        g_detached_since_ms;
static Result          g_last_rc;
static const char     *g_fail_step = "";
static volatile int   *g_stop;
static char            g_serial[32] = "KAIMTP3000";

/* Bring-up diagnostics: every usb:ds state change is logged, and if the host
 * never configures us we re-open usb:ds (max 3 times) instead of idling. */
static uint64_t        g_boot_ms;
static int             g_reinit_count;
static int             g_last_raw_state = -999;
static uint64_t        g_next_heartbeat;

void tp_set_stop_flag(volatile int *flag) { g_stop = flag; g_reinit_count = 0; }

void tp_set_serial(const char *serial)
{
    if (serial && serial[0]) {
        strncpy(g_serial, serial, sizeof(g_serial) - 1);
        g_serial[sizeof(g_serial) - 1] = 0;
    }
}

u32 tp_last_result(void) { return g_last_rc; }
const char *tp_last_step(void) { return g_fail_step; }

void tp_diag(char *out, size_t size)
{
    if (!out || !size) return;
    UsbState st = UsbState_Detached;
    Result rc = usbDsGetState(&st);
    UsbDeviceSpeed sp = 0;
    Result sprc = usbDsGetSpeed(&sp);
    snprintf(out, size,
             "up=%d raw_state=%d rc=0x%08x speed=%d speed_rc=0x%08x mps=%u "
             "configured=%d was_configured=%d reinit=%d",
             g_up ? 1 : 0, R_SUCCEEDED(rc) ? (int)st : -1, (unsigned)rc,
             (int)sp, (unsigned)sprc, (unsigned)g_mps,
             tp_is_configured(), g_was_configured ? 1 : 0, g_reinit_count);
}

void tp_setup_info(char *out, size_t size)
{
    if (!out || !size) return;
    snprintf(out, size, "kai-mtp libounce EnableInterface serial=%s mps=%u", g_serial, (unsigned)g_mps);
}

static bool stopping(void) { return g_stop && *g_stop; }

#define TRY(step, x) do { \
    Result _rc = (x); \
    if (R_FAILED(_rc)) { g_last_rc = _rc; g_fail_step = (step); return TP_ERROR; } \
} while (0)

static bool is_timeout(Result rc)
{
    return R_MODULE(rc) == Module_Kernel && R_DESCRIPTION(rc) == KernelError_TimedOut;
}

static bool is_not_found(Result rc)
{
    return rc == MAKERESULT(Module_Libnx, LibnxError_NotFound);
}

/* BOS: USB 2.0 LPM + SuperSpeed capability, required for USB 3.0 hosts. */
static const u8 k_bos[0x16] = {
    0x05, USB_DT_BOS, 0x16, 0x00, 0x02,
    0x07, USB_DT_DEVICE_CAPABILITY, 0x02, 0x02, 0x00, 0x00, 0x00,
    0x0A, USB_DT_DEVICE_CAPABILITY, 0x03, 0x00, 0x0E, 0x00, 0x03, 0x00, 0x00, 0x00,
};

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

static int init_inner(void)
{
    g_fail_step = "";
    g_last_rc = 0;

    TRY("open usb:ds", usbDsInitialize());

    static const u16 langs[1] = { 0x0409 }; /* en-US */
    u8 iManufacturer = 0, iProduct = 0, iSerial = 0, iInterface = 0;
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
        .idProduct          = MTP_PID,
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
    g_up = true;
    status_log("usb:ds up vid=%04x pid=%04x intf=%u ep_in=%02x ep_out=%02x "
               "ep_irq=%02x mps=%u zlt=off",
               MTP_VID, MTP_PID, num, addr_in, addr_out, addr_intr,
               (unsigned)g_mps);
    g_rd_posted = g_wr_posted = false;
    g_logged_speed = 0xFFFFFFFFu;
    g_was_configured = false;
    g_detached_since_ms = 0;
    g_boot_ms = status_now_ms();
    g_last_raw_state = -999;
    g_next_heartbeat = 0;
    return TP_OK;
}

int tp_init(void)
{
    if (!g_zlp_buf) {
        g_zlp_buf = aligned_alloc(0x1000, 0x1000);
        if (!g_zlp_buf) {
            g_fail_step = "alloc zlp buffer";
            g_last_rc = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
            return TP_ERROR;
        }
    }
    int r = init_inner();
    if (r != TP_OK) {
        usbDsExit();
        g_intf = NULL;
        g_ep_in = g_ep_out = g_ep_irq = NULL;
        g_up = false;
    }
    return r;
}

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

void tp_exit(void)
{
    if (!g_up) return;
    tp_abort();
    usbDsExit(); /* cleanly closes endpoints, interface, and detaches device */
    g_intf = NULL;
    g_ep_in = g_ep_out = g_ep_irq = NULL;
    g_up = false;
    g_logged_speed = 0xFFFFFFFFu;
}

int tp_is_configured(void)
{
    UsbState s = UsbState_Detached;
    return g_up && R_SUCCEEDED(usbDsGetState(&s)) && s == UsbState_Configured;
}

static void refresh_speed(void)
{
    UsbDeviceSpeed sp = UsbDeviceSpeed_High;
    Result rc = usbDsGetSpeed(&sp);
    if (R_FAILED(rc)) {
        g_mps = 512;
        return;
    }
    if ((u32)sp >= (u32)UsbDeviceSpeed_Super) g_mps = 1024;
    else if (sp == UsbDeviceSpeed_Full)       g_mps = 64;
    else                                      g_mps = 512;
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
        if (!g_up) return TP_ERROR;

        UsbState st = UsbState_Detached;
        Result src = usbDsGetState(&st);
        int cur_state = R_SUCCEEDED(src) ? (int)st : -1;
        const uint64_t now_diag = status_now_ms();
        if (cur_state != g_last_raw_state) {
            UsbDeviceSpeed sp = 0;
            Result sprc = usbDsGetSpeed(&sp);
            status_log("usb:ds state %d -> %d (state_rc=0x%08x speed_rc=0x%08x "
                       "speed=%d configured=%d)",
                       g_last_raw_state, cur_state, (unsigned)src, (unsigned)sprc,
                       (int)sp, cur_state == (int)UsbState_Configured ? 1 : 0);
            g_last_raw_state = cur_state;
            g_next_heartbeat = now_diag + 5000;
        } else if (now_diag >= g_next_heartbeat) {
            UsbDeviceSpeed sp = 0;
            (void)usbDsGetSpeed(&sp);
            status_log("usb:ds waiting raw_state=%d speed=%d mps=%u up=%d "
                       "was_configured=%d reinit=%d",
                       cur_state, (int)sp, (unsigned)g_mps, g_up ? 1 : 0,
                       g_was_configured ? 1 : 0, g_reinit_count);
            g_next_heartbeat = now_diag + 5000;
        }
        if (cur_state == (int)UsbState_Configured) {
            g_was_configured = true;
            g_detached_since_ms = 0;
            refresh_speed();
            return TP_OK;
        }
        g_logged_speed = 0xFFFFFFFFu;

        /* If the host never configured us, re-open usb:ds instead of idling
         * forever: this recovers a stuck port without unplugging the cable. */
        if (!g_was_configured && g_boot_ms && now_diag - g_boot_ms >= 30000 &&
            g_reinit_count < 3) {
            g_reinit_count++;
            status_log("usb:ds no-config for %llu ms -> re-init #%d (raw_state=%d)",
                       (unsigned long long)(now_diag - g_boot_ms),
                       g_reinit_count, cur_state);
            tp_exit();
            {
                int rr = tp_init();
                status_log("usb:ds re-init #%d result=%d step=%s rc=0x%08x",
                           g_reinit_count, rr,
                           (tp_last_step() && tp_last_step()[0]) ? tp_last_step() : "-",
                           (unsigned)tp_last_result());
                if (rr != TP_OK) return TP_ERROR;
            }
            g_boot_ms = status_now_ms();
            g_last_raw_state = -999;
            g_next_heartbeat = 0;
            continue;
        }

        /* Only re-register usb:ds after a genuine cable unplug (device was
         * previously configured AND stayed continuously Detached >= 1.5s).
         * Never tear down usb:ds during a brief host port reset while Windows
         * xHCI / WUDFWpdMtp is enumerating USB 3.0! */
        if (g_was_configured && cur_state == (int)UsbState_Detached) {
            uint64_t now = status_now_ms();
            if (g_detached_since_ms == 0) {
                g_detached_since_ms = now;
            } else if (now - g_detached_since_ms >= 1500) {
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

static int post(UsbDsEndpoint *ep, const void *buf, uint32_t size, u32 *urb, bool *posted)
{
    if (!g_up || !ep || !tp_is_configured()) return TP_DISCONNECTED;
    void *ptr = (size == 0 && !buf) ? (void *)g_zlp_buf : (void *)buf;
    Result rc = usbDsEndpoint_PostBufferAsync(ep, ptr, size, urb);
    if (R_FAILED(rc)) {
        g_last_rc = rc;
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
        Result wrc = eventWait(&ep->CompletionEvent, WAIT_SLICE_NS);
        if (R_SUCCEEDED(wrc)) {
            eventClear(&ep->CompletionEvent);
            UsbDsReportData rep;
            u32 got = 0;
            Result rc = usbDsEndpoint_GetReportData(ep, &rep);
            if (R_SUCCEEDED(rc)) rc = usbDsParseReportData(&rep, urb, NULL, &got);
            if (is_not_found(rc)) continue; /* stale event from an earlier URB */
            *posted = false;
            if (R_FAILED(rc)) {
                g_last_rc = rc;
                return tp_is_configured() ? TP_ERROR : TP_DISCONNECTED;
            }
            *transferred = got;
            return TP_OK;
        }
        if (!is_timeout(wrc)) {
            g_last_rc = wrc;
            cancel_ep(ep, posted);
            return tp_is_configured() ? TP_ERROR : TP_DISCONNECTED;
        }
        waited += WAIT_SLICE_NS;
        int why = stopping() ? TP_STOPPED
                : !tp_is_configured() ? TP_DISCONNECTED
                : (timeout_ms && waited >= limit) ? TP_TIMEOUT : TP_OK;
        if (why != TP_OK) {
            cancel_ep(ep, posted);
            return why;
        }
    }
}

int tp_read_begin(void *buf, uint32_t size)        { return post(g_ep_out, buf, size, &g_rd_urb, &g_rd_posted); }
int tp_write_begin(const void *buf, uint32_t size) { return post(g_ep_in,  buf, size, &g_wr_urb, &g_wr_posted); }
int tp_read_end(uint32_t *n, uint32_t timeout_ms)  { return complete(g_ep_out, g_rd_urb, &g_rd_posted, n, timeout_ms); }
int tp_write_end(uint32_t *n, uint32_t timeout_ms) { return complete(g_ep_in,  g_wr_urb, &g_wr_posted, n, timeout_ms); }
