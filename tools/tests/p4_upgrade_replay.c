#include <assert.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef int esp_err_t, esp_partition_t, nvs_handle_t;
typedef struct { char project_name[32], version[32]; } esp_app_desc_t;
typedef struct { unsigned major1, minor1, patch1; } esp_hosted_coprocessor_fwver_t;
enum { ESP_OK, ESP_ERR_INVALID_STATE, ESP_ERR_NOT_SUPPORTED, ESP_ERR_NVS_NOT_FOUND,
       ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, ESP_PARTITION_SUBTYPE_APP_OTA_1, NVS_READWRITE,
       ESP_RST_SW, ESP_RST_POWERON };
#define RTC_NOINIT_ATTR
#define ESP_LOGI(...)
#define ESP_LOGW(...)
#define ESP_LOGE(...)
#define pdMS_TO_TICKS(x) (x)
static jmp_buf reboot;
static int reason = ESP_RST_POWERON, begins, selected, patch, fail_write;
static bool legacy = true;
asm(".pushsection .rodata\n_binary_c6_bin_start: .space 2048\n_binary_c6_bin_end:\n.popsection");
static const esp_partition_t *esp_partition_find_first(int type, int sub, void *label) {
    static const esp_partition_t product;
    assert(type == ESP_PARTITION_TYPE_APP && sub == ESP_PARTITION_SUBTYPE_APP_OTA_0);
    return &product;
}
static int esp_ota_get_partition_description(const esp_partition_t *p, esp_app_desc_t *d) {
    strcpy(d->project_name, "xiaotai_esp32p4");
    return ESP_OK;
}
static int esp_ota_set_boot_partition(const esp_partition_t *p) { ++selected; return ESP_OK; }
static int esp_reset_reason(void) { return reason; }
static void esp_restart(void) { longjmp(reboot, 1); }
static void vTaskDelay(int ms) {}
static int nvs_flash_init(void) { return ESP_OK; }
static int nvs_open(const char *ns, int mode, int *handle) { return ESP_OK; }
static int nvs_get_u8(int h, const char *k, uint8_t *v) { *v = 1; return ESP_OK; }
static int nvs_set_u8(int h, const char *k, uint8_t v) { return ESP_OK; }
static int nvs_commit(int h) { return ESP_OK; }
static void nvs_close(int h) {}
static int esp_netif_init(void) { return ESP_OK; }
static int esp_event_loop_create_default(void) { return ESP_OK; }
static int esp_hosted_init(void) { return ESP_OK; }
static int esp_hosted_connect_to_slave(void) { return ESP_OK; }
static int esp_hosted_get_coprocessor_fwversion(esp_hosted_coprocessor_fwver_t *v) {
    if (legacy) return ESP_ERR_NOT_SUPPORTED;
    *v = (esp_hosted_coprocessor_fwver_t){2, 13, patch};
    return ESP_OK;
}
bool xt_unversioned_c6(void) { return legacy; }
static int esp_hosted_slave_ota_begin(void) { ++begins; return ESP_OK; }
static int esp_hosted_slave_ota_write(uint8_t *p, size_t n) { return fail_write; }
static int esp_hosted_slave_ota_end(void) { return ESP_OK; }
static int esp_hosted_slave_ota_activate(void) { return ESP_OK; }
#include "upgrade.c"

static void boot(void) {
    if (setjmp(reboot) == 0) app_main();
}

int main(void) {
    fail_write = 1;
    boot();  /* Old updater left attempt_2131 set. */
    assert(begins == 1 && selected == 0);
    fail_write = 0;
    boot();  /* Restore power and retry from byte zero. */
    assert(begins == 2 && selected == 0);
    reason = ESP_RST_SW;
    boot();  /* Completed transfer but C6 still reports legacy. */
    assert(begins == 2 && selected == 0);
    reason = ESP_RST_POWERON;
    boot();
    assert(begins == 3 && selected == 0);
    reason = ESP_RST_SW;
    legacy = false;
    patch = 1;
    boot();
    assert(begins == 3 && selected == 1);
    patch = 2;
    boot();
    assert(begins == 3 && selected == 1);
}
