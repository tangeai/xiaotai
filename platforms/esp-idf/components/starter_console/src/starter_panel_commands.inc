/* The board UI never runs a blocking console command on the LVGL task.
 * Reuse the registered handlers, but keep credentials, dumps and resets on USB. */
static atomic_bool panel_busy, panel_done, panel_ready;
static char panel_line[96], panel_result[256];

static void panel_worker(void *unused)
{
    (void)unused;
    char *argv[8];
    size_t argc = esp_console_split_argv(panel_line, argv, 8);
    const char *name = argc ? argv[0] : "";
    static const char *const permitted[] = {
        "version", "status", "call-status", "room-status", "aquarium-status",
        "ota-status", "ai-start", "ai-stop", "call-hangup", "call-answer",
        "face-animation", "log-level", "call-wideband", "room-sync", "room-leave"
    };
    bool allowed = false;
    for (unsigned i=0; i<sizeof(permitted)/sizeof(*permitted); ++i)
        if (!strcmp(name, permitted[i])) allowed = true;
    if (!strcmp(name, "help")) {
        snprintf(panel_result, sizeof(panel_result), "status version call-status\nroom-status log-level\nai-start ai-stop");
    } else if (!allowed || argc >= 8) {
        snprintf(panel_result, sizeof(panel_result), "USB console only or unknown");
    } else if (!atomic_load(&s_runtime_ready) && strcmp(name, "version")) {
        snprintf(panel_result, sizeof(panel_result), "Runtime not ready");
    } else {
        int result = dispatch_command((int)argc, argv);
        if (!result && !strcmp(name, "version")) {
            snprintf(panel_result, sizeof(panel_result), "Firmware: %.32s", esp_app_get_description()->version);
        } else if (!result && !strcmp(name, "status")) {
            snprintf(panel_result, sizeof(panel_result), "Wi-Fi %d MQTT %d RTC %d\n%s",
                     wifi_manager_connected(), platform_client_mqtt_connected(), starter_tirtc_started(),
                     starter_runtime_state_name(starter_runtime_status_snapshot().state));
        } else if (!result && !strcmp(name, "call-status")) {
            starter_runtime_status_t r = starter_runtime_status_snapshot();
            snprintf(panel_result, sizeof(panel_result), "call: %s\ngeneration %lu",
                     starter_runtime_state_name(r.state), (unsigned long)r.session_generation);
        } else if (!result && !strcmp(name, "room-status")) {
            starter_service_status_t service = {0};
            starter_runtime_service_status(&service);
            snprintf(panel_result, sizeof(panel_result), "phase %u members %u\nonline %u ptt %u",
                     (unsigned)service.room_phase, (unsigned)service.members,
                     (unsigned)service.online, (unsigned)service.ptt);
        } else if (!result && !strcmp(name, "log-level")) {
            snprintf(panel_result, sizeof(panel_result), "app %d tirtc %d",
                     (int)esp_log_level_get("*"), starter_tirtc_log_level());
        } else {
            snprintf(panel_result, sizeof(panel_result), "%.32s: %s\nDetails on USB", name,
                     result ? "failed" : "OK");
        }
    }
    memset(panel_line, 0, sizeof(panel_line));
    atomic_store(&panel_done, true);
    vTaskDelete(NULL);
}

/* One producer and one consumer, both on the LVGL task. */
bool starter_console_panel_send(const char *line)
{
    if (!atomic_load(&panel_ready) || !line || !*line || strlen(line)>=sizeof(panel_line) ||
        strpbrk(line,"\r\n\t") || atomic_exchange(&panel_busy, true)) return false;
    strcpy(panel_line, line);
    if (xTaskCreate(panel_worker, "panel_cmd", 8192, NULL, 2, NULL) == pdPASS) return true;
    memset(panel_line, 0, sizeof(panel_line));
    atomic_store(&panel_busy, false);
    return false;
}

bool starter_console_panel_read(char *out, size_t size)
{
    if (!atomic_exchange(&panel_done, false)) return false;
    snprintf(out, size, "%s", panel_result);
    atomic_store(&panel_busy, false);
    return true;
}
