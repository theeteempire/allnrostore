#include <stdio.h>
#include <string.h>
#include <sys/statvfs.h>
#include <switch.h>

#include "usbmtp/mtp.h"
#include "usbmtp/status.h"
#include "usbmtp/transport.h"

#define APP_VERSION "usbtest-1"

static volatile int g_stop;
static Thread g_worker;

static void worker_main(void *arg) { (void)arg; mtp_run(); }

static void read_serial(char *out, size_t sz)
{
    snprintf(out, sz, "ALLNROSTORE001");
    if (R_SUCCEEDED(setsysInitialize())) {
        SetSysSerialNumber sn;
        if (R_SUCCEEDED(setsysGetSerialNumber(&sn)) && sn.number[0])
            snprintf(out, sz, "%s", sn.number);
        setsysExit();
    }
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    consoleInit(NULL);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad; padInitializeDefault(&pad);

    appletSetMediaPlaybackState(true);

    status_init();
    char serial[32]; read_serial(serial, sizeof(serial));
    tp_set_serial(serial);
    tp_set_stop_flag(&g_stop);

    static const char version[] = "AllNROStore USBTest " APP_VERSION;
    mtp_config_t cfg = {
        .root_path="sdmc:/", .storage_desc="SD Card",
        .manufacturer="Nintendo", .model="Switch 2",
        .friendly_name="Nintendo Switch 2",
        .version=version, .serial=serial, .stop=&g_stop,
    };

    printf("USBTest (Kai-MTP transport) starting...\n");
    consoleUpdate(NULL);

    bool worker_running = false;
    Result trc = 0;
    if (!mtp_init(&cfg)) {
        printf("mtp_init failed\n");
    } else if (tp_init() != TP_OK) {
        u32 rc = tp_last_result();
        printf("tp_init failed step=%s rc=0x%X\n", tp_last_step(), rc);
    } else if (R_FAILED(trc = threadCreate(&g_worker, worker_main, NULL, NULL, 0x20000, 0x2B, -2)) ||
               R_FAILED(trc = threadStart(&g_worker))) {
        printf("thread start failed 0x%X\n", trc);
        tp_exit();
    } else {
        worker_running = true;
        printf("USB ready. Waiting for PC. Press + to exit.\n");
    }
    consoleUpdate(NULL);

    while (appletMainLoop()) {
        padUpdate(&pad);
        u64 k = padGetButtonsDown(&pad);
        if (k & HidNpadButton_Plus) break;
        app_status_t st; status_snapshot(&st);
        printf("\x1b[6;1Hstate=%d mps=%u err=%s\x1b[K\n", (int)st.state, st.usb_speed_mps, st.error);
        printf("files pc=%u sw=%u\x1b[K\n", st.files_to_pc, st.files_to_switch);
        consoleUpdate(NULL);
        svcSleepThread(100000000ULL);
    }

    g_stop = 1;
    if (worker_running) { threadWaitForExit(&g_worker); threadClose(&g_worker); tp_exit(); }
    mtp_exit();
    appletSetMediaPlaybackState(false);
    consoleExit(NULL);
    return 0;
}
