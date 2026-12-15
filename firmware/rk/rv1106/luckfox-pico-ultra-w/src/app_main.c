#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "app_control.h"
#include "app_config.h"
#include "app_identity.h"
#include "device_adapter.h"
#include "device_reference.h"
#include "linux_device_adapter.h"
#include "rv1106_media.h"
#include "vision_monitor.h"
#ifdef APP_WITH_UI
#include "app_video.h"
#endif
#include "app_model.h"
#include "app_recognition.h"
#include "app_wakeword.h"
#include "app_network.h"
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/prctl.h>
#include <time.h>
#include <unistd.h>

static AppIdentity identity = {.dirfd = -1};
static int no_insecure_transport(void *unused) { (void)unused; return 0; }

int device_product_adapter_install(void) {
    DeviceAdapterV1 adapter;
    if (linux_device_adapter_build(&adapter)) return -1;
    app_identity_install(&identity, &adapter);
    app_control_install(&adapter);
    adapter.security.allow_insecure_transport = no_insecure_transport;
    if (rv1106_media_install(&adapter)) return -1;
    return device_adapter_install(&adapter);
}

static int read_mac(const char *interface, char mac[18]) {
    for (const char *p = interface; *p; ++p)
        if (!isalnum((unsigned char)*p) && *p != '_' && *p != '-') return -EINVAL;
    char path[128];
    if (!interface[0] || snprintf(path, sizeof(path), "/sys/class/net/%s/address", interface) >= (int)sizeof(path)) return -EINVAL;
    FILE *file = fopen(path, "r");
    if (!file) return -errno;
    unsigned char b[6]; char extra;
    int n = fscanf(file, "%2hhx:%2hhx:%2hhx:%2hhx:%2hhx:%2hhx %c", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5], &extra);
    int read_error = ferror(file);
    fclose(file);
    if (read_error) return -EIO;
    if (n != 6 || (b[0] & 1) || !(b[0]|b[1]|b[2]|b[3]|b[4]|b[5])) return -EINVAL;
    snprintf(mac, 18, "%02X:%02X:%02X:%02X:%02X:%02X", b[0],b[1],b[2],b[3],b[4],b[5]);
    return 0;
}

static void usage(void) {
    puts("Luckfox TiRTC application\n"
         "  luckfox-tirtc [--state-dir DIR] [--run-dir DIR] [--ca-file PEM]\n"
         "                 [--mac-interface wlan0] [--log-level info|warn|error]\n"
         "                 [--check-config]\n"
         "  luckfox-tirtc --recover-media (recover after an abnormal exit)\n"
         "  tirtcctl [--socket PATH] status|ai|interrupt|accept|reject|hangup|cancel|exit\n"
         "  tirtcctl [--socket PATH] contacts|wxcontacts\n"
         "  tirtcctl [--socket PATH] call|wxcall INDEX audio|video\n"
         "Commands acknowledge queue admission, not successful connection.\n"
         "Binding code and contact lists are in the private service log.\n"
         "No screen is required. A phone must bind and authorize WeChat contacts.");
}

int main(int argc, char **argv) {
    /* This firmware pipes core dumps to external storage. Disable dumping
     * before loading long-lived keys or short-lived service tokens. */
    if (prctl(PR_SET_DUMPABLE, 0)) { perror("Disable core dumps"); return 78; }
    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IOLBF, 0);
    setenv("LUCKFOX_VQE_CONFIG", "/userdata/luckfox-tirtc/current/config/config_aivqe.json", 0);
    if (argc == 2 && !strcmp(argv[1], "--recover-media")) {
        int rc = rv1106_media_recover();
        if (rc) fprintf(stderr, "Media recovery failed: %d\n", rc);
        return rc ? 75 : 0;
    }
    const char *base = strrchr(argv[0], '/');
    base = base ? base + 1 : argv[0];
    if (!strcmp(base, "tirtcctl")) {
        const char *path = "/run/luckfox-tirtc/control.sock";
        int first = 1;
        if (argc > 3 && !strcmp(argv[1], "--socket")) { path = argv[2]; first = 3; }
        if (argc <= first || !strcmp(argv[first], "--help")) { usage(); return argc <= first ? 2 : 0; }
        return app_control_client(path, argc - first, argv + first);
    }
    const char *state = "/userdata/tirtc";
    const char *run = "/run/luckfox-tirtc";
    const char *ca = "/userdata/luckfox-tirtc/current/config/trust/cacert.pem";
    const char *interface = "wlan0";
    const char *level = "info";
    int check_config = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--help")) { usage(); return 0; }
        if (!strcmp(argv[i], "--check-config")) { check_config = 1; continue; }
        if (i + 1 >= argc) { usage(); return 2; }
        if (!strcmp(argv[i], "--state-dir")) state = argv[++i];
        else if (!strcmp(argv[i], "--run-dir")) run = argv[++i];
        else if (!strcmp(argv[i], "--ca-file")) ca = argv[++i];
        else if (!strcmp(argv[i], "--mac-interface")) interface = argv[++i];
        else if (!strcmp(argv[i], "--log-level")) level = argv[++i];
        else { usage(); return 2; }
    }
    if (strcmp(level,"info") && strcmp(level,"warn") && strcmp(level,"error")) return 2;
    umask(0077);
    char mac[18] = "", identity_path[PATH_MAX];
    if (access(ca, R_OK)) { perror("CA bundle"); return 78; }
    if (app_config_validate(ca, getenv("LUCKFOX_VQE_CONFIG"))) return 78;
    if (snprintf(identity_path, sizeof(identity_path), "%s/identity.json", state) >= (int)sizeof(identity_path)) return 78;
    if (app_identity_open(&identity, state)) { fprintf(stderr, "Identity directory or stored credentials invalid; retained for diagnosis\n"); return 78; }
    app_control_set_exit_handler(device_reference_request_stop);
    app_control_set_ready(0);
    if (app_control_start(run)) { fprintf(stderr, "Control socket unavailable or application already running\n"); app_identity_close(&identity); return 78; }
    if (!check_config) {
        int rc = rv1106_media_recover();
        if (rc) {
            fprintf(stderr, "Media recovery failed: %d; retry after owner exits or inspect the private recovery marker\n", rc);
            app_control_stop(); app_identity_close(&identity); return 75;
        }
    }
    /* This product uses only its own durable identity; inherited demo settings
       must not select a different device or weaken transport verification. */
    const char *clear[] = {"DEVICE_ID","DEVICE_KEY","DEVICE_MAC","TIRTC_INSECURE",
        "TIRTC_ENDPOINT","UP_AUDIO_FILE","UP_VIDEO_FILE","AI_AUDIO_FILE",NULL};
    for (int i = 0; clear[i]; ++i) unsetenv(clear[i]);
    setenv("TIRTC_CA_FILE", ca, 1);
    if (device_reference_init()) { app_control_stop(); app_identity_close(&identity); return 78; }
    char *core_args[] = {
        "luckfox-tirtc", "--endpoint", "https://ep-open.tangeopen.com",
        "--mac", mac, "--creds-file", identity_path, "--ca-cert", (char *)ca,
        "--log-level", (char *)level,
        "--up-audio-file", "rkmpi://microphone", "--up-video-file", "rkmpi://camera0",
        "--ai-audio-file", "rkmpi://microphone-ai",
        "--up-audio-format", "alaw_8khz", "--down-audio-format", "opus_16khz",
        "--ai-up-audio-format", "opus_16khz", "--up-video-format", "h264",
        "--down-video-format",
#ifdef APP_WITH_UI
        "mjpeg",
#else
        "none",
#endif
        "--timeout", "300", check_config ? "--check-config" : NULL, NULL
    };
    int core_argc = 0;
    while (core_args[core_argc]) ++core_argc;
    int result = 0;
    if (check_config) {
        int mac_status = read_mac(interface, mac);
        if (mac_status) {
            fprintf(stderr, "Cannot read a usable MAC address for interface '%s': %s. "
                            "Check the Wi-Fi module and driver, then retry.\n",
                    interface, strerror(-mac_status));
            result = 75;
        } else {
            result = device_reference_run(core_argc, core_args);
        }
        goto finish;
    }
    int recognition_status=app_recognition_init();
    if(recognition_status)
        fprintf(stderr,"[recognition] optional service unavailable (%d); RTC remains available\n",recognition_status);
    int wakeword_status=app_wakeword_init(state);
    if(wakeword_status)
        fprintf(stderr,"[wakeword] optional service unavailable (%d); RTC remains available\n",wakeword_status);
    if (app_model_start(state)) { result = 78; goto finish; }
    identity.before_save=app_model_prepare_identity_save;
#ifdef APP_WITH_UI
    if (app_video_init(15)) { result=75; goto finish; }
#endif
    AppNetworkOptions network = {.interface_name=interface,.state_directory=state,.run_directory=run};
    if (app_network_start(&network)) {
        result=75; goto finish;
    }
#ifdef APP_WITH_UI
    if (app_ui_start()) fprintf(stderr,"[ui] display unavailable; service remains controllable over local socket\n");
#endif
    unsigned backoff = 5;
    while (!device_reference_should_exit()) {
        AppNetworkSnapshot net;
        app_network_snapshot(&net);
        if (read_mac(interface,mac) || !net.has_ip || net.connecting) {
            app_model_phase(APP_UI_OFFLINE,"请连接 WiFi","");
            usleep(200000); continue;
        }
        if (time(NULL)<1704067200) {
            app_model_phase(APP_UI_TIME_SYNC,"等待网络校准时间","");
            usleep(200000); continue;
        }
        app_model_phase(APP_UI_CONNECTING,"正在连接小钛服务","");
        app_control_clear_actions();
        result = device_reference_run(core_argc, core_args);
        AppUiSnapshot last;
        app_ui_snapshot(&last);
        app_model_runtime_reset();
        if (device_reference_should_exit()) break;
        app_model_phase(APP_UI_ERROR,"服务暂不可用，将自动重试",
                        last.error[0] ? last.error : "连接失败，请检查网络或服务状态");
        /* UI and WiFi workers stay alive across credential/TLS/server errors.
         * No process restart, secret reload or framebuffer flicker is needed. */
        for (unsigned i=0;i<backoff*5 && !device_reference_should_exit() &&
             !device_reference_reconnect_pending();++i) usleep(200000);
        if (backoff<60) backoff=backoff<30?backoff*2:60;
    }
    result = 0;
finish:
    app_control_quiesce();
#ifdef APP_WITH_UI
    app_ui_stop();
#endif
    app_network_stop();
    app_model_stop();
    app_wakeword_shutdown();
    app_recognition_shutdown();
    vision_monitor_shutdown();
    rv1106_media_shutdown();
#ifdef APP_WITH_UI
    app_video_stop();
#endif
    app_identity_close(&identity);
    app_control_stop();
    return result;
}
