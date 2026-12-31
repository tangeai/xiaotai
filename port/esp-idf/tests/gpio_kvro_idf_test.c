// SPDX-License-Identifier: MIT
/* Host unit tests for port/esp-idf/pins_idf.c (GPIO 1.1 input pull bias +
 * rollback + PWM bus_wave_stop LOW invariant) and port/esp-idf/kv_ro_idf.c
 * (XIAOTAI_CHIP_KV_RO read-only named NVS partition query). */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bus_idf.h"
#include "bus_internal.h"
#include "chip_suite.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_private/esp_gpio_reserve.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/kv_ro.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/pwm.h"

/* ----------------------------------------------------- unused bus_idf hooks */

int bus_i2c_start(uint32_t p) { (void)p; return XIAOTAI_OK; }
int bus_i2c_stop(uint32_t p) { (void)p; return XIAOTAI_OK; }
int bus_i2c_io(xiaotai_i2c_t *d, uint32_t a, const uint8_t *t, uint32_t n,
               uint8_t *r, uint32_t m, bus_budget b)
{
    (void)d; (void)a; (void)t; (void)n; (void)r; (void)m; (void)b;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
int bus_spi_add(xiaotai_spi_t *d, bool f) { (void)d; (void)f; return XIAOTAI_ERR_NOT_SUPPORTED; }
int bus_spi_remove(xiaotai_spi_t *d, bool l) { (void)d; (void)l; return XIAOTAI_OK; }
int bus_spi_io(xiaotai_spi_t *d, const xiaotai_spi_segment_t *s, uint32_t c, bus_budget b)
{
    (void)d; (void)s; (void)c; (void)b;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

/* ----------------------------------------------------- mock IDF GPIO / LEDC */

static struct {
    gpio_config_t last_cfg[64];
    int config_calls[64];
    int reset_calls[64];
    uint32_t level[64];
    bool held[64];
    uint32_t held_pad_level[64];
    int hold_en_calls[64];
    int hold_dis_calls[64];
    bool strict_hold_pair;
    esp_err_t next_config_err;
    esp_err_t next_set_level_err;
    esp_err_t next_hold_dis_err;
    gpio_int_type_t intr_type[64];
    gpio_isr_t isr_fn[64];
    void *isr_arg[64];
    atomic_int isr_add_calls[64];
    atomic_int isr_remove_calls[64];
    atomic_bool hold_in_isr_add;
    atomic_bool in_isr_add;
    atomic_bool hold_in_isr_remove;
    atomic_bool in_isr_remove;
    pthread_mutex_t isr_lock;
    int isr_service_calls;
    uint64_t reserved_mask;
    int gpio_reserve_conflicts;
    int ledc_reserve_conflicts;
    uint64_t ledc_occupied_mask[8];
    int ledc_ch_config_calls;
    int ledc_ch_deconfig_calls;
    int ledc_set_duty_calls;
    int ledc_update_duty_calls;
    int ledc_stop_calls;
    uint32_t ledc_last_duty[8];
    uint32_t ledc_last_idle[8];
    uint32_t timer_sel[8], resolution[8], inverted[8];
    uint32_t ledc_timer_freq[8];
    esp_err_t next_ledc_ch_err;
    esp_err_t next_ledc_duty_err;
    esp_err_t next_ledc_stop_err;
} s_gpio;

enum { MOCK_SHUTDOWN_SLOTS = 5 };
static struct {
    shutdown_handler_t handlers[MOCK_SHUTDOWN_SLOTS];
    int register_calls;
    int active_count;
    esp_err_t next_register_err;
} s_sys;

esp_err_t esp_register_shutdown_handler(shutdown_handler_t handle)
{
    assert(handle != NULL);
    ++s_sys.register_calls;
    if (s_sys.next_register_err != ESP_OK) {
        esp_err_t rc = s_sys.next_register_err;
        s_sys.next_register_err = ESP_OK;
        return rc;
    }
    for (int i = 0; i < MOCK_SHUTDOWN_SLOTS; ++i) {
        if (s_sys.handlers[i] == handle) return ESP_ERR_INVALID_STATE;
    }
    for (int i = 0; i < MOCK_SHUTDOWN_SLOTS; ++i) {
        if (s_sys.handlers[i] == NULL) {
            s_sys.handlers[i] = handle;
            ++s_sys.active_count;
            return ESP_OK;
        }
    }
    return ESP_ERR_NO_MEM;
}

esp_err_t esp_unregister_shutdown_handler(shutdown_handler_t handle)
{
    for (int i = 0; i < MOCK_SHUTDOWN_SLOTS; ++i) {
        if (s_sys.handlers[i] == handle) {
            s_sys.handlers[i] = NULL;
            --s_sys.active_count;
            return ESP_OK;
        }
    }
    return ESP_ERR_INVALID_STATE;
}

static void sim_esp_restart(void)
{
    /* Mirrors ESP-IDF esp_system.c: invokes registered shutdown handlers in reverse order. */
    for (int i = MOCK_SHUTDOWN_SLOTS - 1; i >= 0; --i) {
        if (s_sys.handlers[i]) s_sys.handlers[i]();
    }
}

uint64_t esp_gpio_reserve(uint64_t gpio_mask)
{
    const uint64_t old = s_gpio.reserved_mask;
    s_gpio.reserved_mask |= gpio_mask;
    return old;
}

uint64_t esp_gpio_revoke(uint64_t gpio_mask)
{
    const uint64_t old = s_gpio.reserved_mask;
    s_gpio.reserved_mask &= ~gpio_mask;
    return old;
}

bool esp_gpio_is_reserved(uint64_t gpio_mask)
{
    return (s_gpio.reserved_mask & gpio_mask) != 0U;
}

esp_err_t gpio_config(const gpio_config_t *cfg)
{
    assert(cfg != NULL);
    if (s_gpio.next_config_err != ESP_OK) {
        esp_err_t rc = s_gpio.next_config_err;
        s_gpio.next_config_err = ESP_OK;
        return rc;
    }
    for (int i = 0; i < 64; ++i) {
        const uint64_t bit = UINT64_C(1) << i;
        if (cfg->pin_bit_mask & bit) {
            if (cfg->mode == GPIO_MODE_OUTPUT || cfg->mode == GPIO_MODE_INPUT_OUTPUT) {
                if (esp_gpio_reserve(bit) & bit) {
                    ++s_gpio.gpio_reserve_conflicts;
                }
            }
            s_gpio.last_cfg[i] = *cfg;
            ++s_gpio.config_calls[i];
        }
    }
    return ESP_OK;
}

esp_err_t gpio_hold_en(gpio_num_t pin)
{
    assert(pin >= 0 && pin < 64);
    if (s_gpio.strict_hold_pair) assert(!s_gpio.held[pin]);
    ++s_gpio.hold_en_calls[pin];
    s_gpio.held[pin] = true;
    s_gpio.held_pad_level[pin] = s_gpio.level[pin];
    return ESP_OK;
}
esp_err_t gpio_hold_dis(gpio_num_t pin)
{
    assert(pin >= 0 && pin < 64);
    if (s_gpio.strict_hold_pair) assert(s_gpio.held[pin]);
    ++s_gpio.hold_dis_calls[pin];
    if (s_gpio.next_hold_dis_err != ESP_OK) {
        esp_err_t rc = s_gpio.next_hold_dis_err;
        s_gpio.next_hold_dis_err = ESP_OK;
        return rc;
    }
    s_gpio.held[pin] = false;
    return ESP_OK;
}

esp_err_t gpio_reset_pin(gpio_num_t gpio_num)
{
    assert(gpio_num >= 0 && gpio_num < 64);
    ++s_gpio.reset_calls[gpio_num];
    s_gpio.level[gpio_num] = 0U;
    (void)esp_gpio_revoke(UINT64_C(1) << gpio_num);
    return ESP_OK;
}

esp_err_t gpio_set_level(gpio_num_t gpio_num, uint32_t level)
{
    assert(gpio_num >= 0 && gpio_num < 64);
    if (s_gpio.next_set_level_err != ESP_OK) {
        esp_err_t rc = s_gpio.next_set_level_err;
        s_gpio.next_set_level_err = ESP_OK;
        return rc;
    }
    s_gpio.level[gpio_num] = level;
    return ESP_OK;
}

int gpio_get_level(gpio_num_t gpio_num)
{
    assert(gpio_num >= 0 && gpio_num < 64);
    return (int)s_gpio.level[gpio_num];
}

esp_err_t gpio_set_intr_type(gpio_num_t gpio_num, gpio_int_type_t intr_type)
{
    assert(gpio_num >= 0 && gpio_num < 64);
    s_gpio.intr_type[gpio_num] = intr_type;
    return ESP_OK;
}

esp_err_t gpio_install_isr_service(int intr_alloc_flags)
{
    (void)intr_alloc_flags;
    ++s_gpio.isr_service_calls;
    return ESP_OK;
}

esp_err_t gpio_isr_handler_add(gpio_num_t gpio_num, gpio_isr_t isr_handler, void *args)
{
    assert(gpio_num >= 0 && gpio_num < 64);
    atomic_fetch_add_explicit(&s_gpio.isr_add_calls[gpio_num], 1, memory_order_acq_rel);
    if (atomic_load_explicit(&s_gpio.hold_in_isr_add, memory_order_acquire)) {
        atomic_store_explicit(&s_gpio.in_isr_add, true, memory_order_release);
        while (atomic_load_explicit(&s_gpio.hold_in_isr_add, memory_order_acquire)) {
            xiaotai_delay_ms(1U);
        }
        atomic_store_explicit(&s_gpio.in_isr_add, false, memory_order_release);
    }
    pthread_mutex_lock(&s_gpio.isr_lock);
    s_gpio.isr_fn[gpio_num] = isr_handler;
    s_gpio.isr_arg[gpio_num] = args;
    pthread_mutex_unlock(&s_gpio.isr_lock);
    return ESP_OK;
}

esp_err_t gpio_isr_handler_remove(gpio_num_t gpio_num)
{
    assert(gpio_num >= 0 && gpio_num < 64);
    atomic_fetch_add_explicit(&s_gpio.isr_remove_calls[gpio_num], 1, memory_order_acq_rel);
    if (atomic_load_explicit(&s_gpio.hold_in_isr_remove, memory_order_acquire)) {
        atomic_store_explicit(&s_gpio.in_isr_remove, true, memory_order_release);
        while (atomic_load_explicit(&s_gpio.hold_in_isr_remove, memory_order_acquire)) {
            xiaotai_delay_ms(1U);
        }
        atomic_store_explicit(&s_gpio.in_isr_remove, false, memory_order_release);
    }
    pthread_mutex_lock(&s_gpio.isr_lock);
    s_gpio.isr_fn[gpio_num] = NULL;
    s_gpio.isr_arg[gpio_num] = NULL;
    pthread_mutex_unlock(&s_gpio.isr_lock);
    return ESP_OK;
}

esp_err_t ledc_timer_pause(ledc_mode_t m, uint32_t t) { (void)m; (void)t; return ESP_OK; }
esp_err_t ledc_timer_config(const ledc_timer_config_t *c)
{
    assert(c != NULL && c->timer_num < 8U);
    s_gpio.resolution[c->timer_num] = c->duty_resolution;
    if (c->deconfigure) {
        s_gpio.ledc_timer_freq[c->timer_num] = 0U;
    } else {
        s_gpio.ledc_timer_freq[c->timer_num] = c->freq_hz;
    }
    return ESP_OK;
}
esp_err_t ledc_channel_config(const ledc_channel_config_t *c)
{
    assert(c != NULL && c->channel < 8U);
    if (c->deconfigure) {
        ++s_gpio.ledc_ch_deconfig_calls;
        if (s_gpio.ledc_occupied_mask[c->channel] != 0U) {
            (void)esp_gpio_revoke(s_gpio.ledc_occupied_mask[c->channel]);
            s_gpio.ledc_occupied_mask[c->channel] = 0U;
        }
        return ESP_OK;
    }
    if (s_gpio.next_ledc_ch_err != ESP_OK) {
        esp_err_t rc = s_gpio.next_ledc_ch_err;
        s_gpio.next_ledc_ch_err = ESP_OK;
        return rc;
    }
    ++s_gpio.ledc_ch_config_calls;
    assert(c->gpio_num >= 0 && c->gpio_num < 64);
    const uint64_t bit = UINT64_C(1) << c->gpio_num;
    if (esp_gpio_reserve(bit) & bit) {
        ++s_gpio.ledc_reserve_conflicts;
    }
    s_gpio.ledc_occupied_mask[c->channel] |= bit;
    s_gpio.timer_sel[c->channel] = c->timer_sel;
    s_gpio.inverted[c->channel] = c->flags.output_invert;
    s_gpio.ledc_last_duty[c->channel] = c->duty;
    return ESP_OK;
}
esp_err_t ledc_set_duty(ledc_mode_t m, uint32_t ch, uint32_t duty)
{
    (void)m;
    assert(ch < 8U);
    if (s_gpio.next_ledc_duty_err != ESP_OK) {
        esp_err_t rc = s_gpio.next_ledc_duty_err;
        s_gpio.next_ledc_duty_err = ESP_OK;
        return rc;
    }
    ++s_gpio.ledc_set_duty_calls;
    s_gpio.ledc_last_duty[ch] = duty;
    return ESP_OK;
}
esp_err_t ledc_update_duty(ledc_mode_t m, uint32_t ch)
{
    (void)m;
    assert(ch < 8U);
    ++s_gpio.ledc_update_duty_calls;
    return ESP_OK;
}
esp_err_t ledc_stop(ledc_mode_t m, uint32_t ch, uint32_t lvl)
{
    (void)m;
    assert(ch < 8U);
    if (s_gpio.next_ledc_stop_err != ESP_OK) {
        esp_err_t rc = s_gpio.next_ledc_stop_err;
        s_gpio.next_ledc_stop_err = ESP_OK;
        return rc;
    }
    ++s_gpio.ledc_stop_calls;
    s_gpio.ledc_last_idle[ch] = lvl;
    return ESP_OK;
}
uint32_t ledc_get_freq(ledc_mode_t m, uint32_t t)
{
    (void)m;
    assert(t < 8U);
    return s_gpio.ledc_timer_freq[t] ? s_gpio.ledc_timer_freq[t] : 1000U;
}

int64_t esp_timer_get_time(void) { return xiaotai_time_us(); }

/* Minimal FreeRTOS queue/task stubs for pins_idf.c IRQ dispatcher */
static xiaotai_queue_t s_mock_queue;
static atomic_bool s_mock_stop;
QueueHandle_t xQueueCreate(UBaseType_t length, UBaseType_t item_size)
{
    if (xiaotai_queue_init(&s_mock_queue, length, item_size, XIAOTAI_MEM_INTERNAL) != XIAOTAI_OK) {
        return NULL;
    }
    return &s_mock_queue;
}
void vQueueDelete(QueueHandle_t q)
{
    if (q) xiaotai_queue_deinit((xiaotai_queue_t *)q);
}
BaseType_t xQueueSendFromISR(QueueHandle_t q, const void *item, BaseType_t *woken)
{
    if (woken) *woken = pdFALSE;
    return xiaotai_queue_send((xiaotai_queue_t *)q, item, 0U) ? pdTRUE : pdFALSE;
}
BaseType_t xQueueReceive(QueueHandle_t q, void *buf, TickType_t wait)
{
    while (!atomic_load(&s_mock_stop)) {
        if (xiaotai_queue_receive((xiaotai_queue_t *)q, buf, wait == portMAX_DELAY ? 10U : wait)) {
            return pdTRUE;
        }
        if (wait != portMAX_DELAY) return pdFALSE;
    }
    pthread_exit(NULL);
}
static pthread_t s_irq_thread;
static bool s_irq_thread_started;
typedef struct { TaskFunction_t fn; void *arg; } task_wrap_t;
static task_wrap_t s_task_wrap;
static void *task_trampoline(void *p)
{
    task_wrap_t *w = (task_wrap_t *)p;
    w->fn(w->arg);
    return NULL;
}
BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                       UBaseType_t prio, TaskHandle_t *out)
{
    (void)name; (void)stack; (void)prio;
    s_task_wrap = (task_wrap_t){fn, arg};
    if (pthread_create(&s_irq_thread, NULL, task_trampoline, &s_task_wrap) != 0) return pdFALSE;
    s_irq_thread_started = true;
    if (out) *out = &s_irq_thread;
    return pdPASS;
}

/* Wrap xiaotai_mem_has_external() so we can spawn an external-stack (PSRAM)
 * caller task and verify NVS always runs on an internal-RAM stack worker. */
static atomic_bool s_sim_external_ram;
bool __wrap_xiaotai_mem_has_external(void)
{
    return atomic_load_explicit(&s_sim_external_ram, memory_order_acquire);
}

/* ----------------------------------------------------- mock IDF NVS */

typedef struct {
    bool present;
    bool initialized;
    int init_calls;
    int deinit_calls;
    int erase_calls;
    char name[32];
} mock_part_t;

typedef struct {
    bool used;
    bool is_non_str;
    char part[32];
    char space[32];
    char key[32];
    char value[2100];
    size_t len; /* stored length including NUL */
} mock_nvs_entry_t;

typedef struct {
    bool open;
    char part[32];
    char space[32];
} mock_nvs_handle_t;

static struct {
    mock_part_t parts[4];
    mock_nvs_entry_t entries[16];
    mock_nvs_handle_t handles[8];
    int open_calls;
    int open_rw_calls;
    int close_calls;
    esp_err_t next_init_err;
    esp_err_t next_get_second_err;
    bool corrupt_second_read_buf;
    bool drop_nul_on_second_read;
    atomic_bool hold_in_get;
    atomic_bool in_get;
} s_nvs;

static mock_part_t *find_part(const char *name)
{
    for (int i = 0; i < 4; ++i) {
        if (s_nvs.parts[i].present && strcmp(s_nvs.parts[i].name, name) == 0) {
            return &s_nvs.parts[i];
        }
    }
    return NULL;
}

static bool any_part_inited(void)
{
    for (int i = 0; i < 4; ++i) {
        if (s_nvs.parts[i].present && s_nvs.parts[i].initialized) return true;
    }
    return false;
}

esp_err_t nvs_flash_init_partition(const char *partition_label)
{
    assert(partition_label != NULL);
    /* P0-2: NVS/Flash init must always run on an internal-RAM stack. */
    assert(xiaotai_require_internal_stack("mock_nvs_init") == XIAOTAI_OK);
    if (s_nvs.next_init_err != ESP_OK) {
        esp_err_t rc = s_nvs.next_init_err;
        s_nvs.next_init_err = ESP_OK;
        return rc;
    }
    mock_part_t *p = find_part(partition_label);
    if (!p) return ESP_ERR_NOT_FOUND;
    ++p->init_calls;
    p->initialized = true;
    return ESP_OK;
}

esp_err_t nvs_flash_deinit_partition(const char *partition_label)
{
    mock_part_t *p = find_part(partition_label);
    if (p) ++p->deinit_calls;
    /* P0-1: kv_ro must NEVER deinit a partition (destroys active NVS handles). */
    assert(0 && "kv_ro must never call nvs_flash_deinit_partition");
    return ESP_OK;
}

esp_err_t nvs_flash_erase_partition(const char *part_name)
{
    mock_part_t *p = find_part(part_name);
    if (p) ++p->erase_calls;
    /* KV_RO must NEVER erase any partition. */
    assert(0 && "kv_ro must never call nvs_flash_erase_partition");
    return ESP_OK;
}

esp_err_t nvs_open_from_partition(const char *part_name, const char *namespace_name,
                                  nvs_open_mode_t open_mode, nvs_handle_t *out_handle)
{
    assert(part_name && namespace_name && out_handle);
    assert(xiaotai_require_internal_stack("mock_nvs_open") == XIAOTAI_OK);
    ++s_nvs.open_calls;
    if (open_mode != NVS_READONLY) {
        ++s_nvs.open_rw_calls;
        assert(0 && "kv_ro must only open NVS_READONLY");
    }
    if (!any_part_inited()) return ESP_ERR_NVS_NOT_INITIALIZED;
    mock_part_t *p = find_part(part_name);
    if (!p || !p->initialized) return ESP_ERR_NVS_PART_NOT_FOUND;

    bool ns_exists = false;
    for (int i = 0; i < 16; ++i) {
        if (s_nvs.entries[i].used &&
            strcmp(s_nvs.entries[i].part, part_name) == 0 &&
            strcmp(s_nvs.entries[i].space, namespace_name) == 0) {
            ns_exists = true;
            break;
        }
    }
    if (!ns_exists) return ESP_ERR_NVS_NOT_FOUND;

    for (int i = 0; i < 8; ++i) {
        if (!s_nvs.handles[i].open) {
            s_nvs.handles[i].open = true;
            strcpy(s_nvs.handles[i].part, part_name);
            strcpy(s_nvs.handles[i].space, namespace_name);
            *out_handle = (nvs_handle_t)(i + 1);
            return ESP_OK;
        }
    }
    return ESP_ERR_NO_MEM;
}

esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *out_value, size_t *length)
{
    assert(handle >= 1 && handle <= 8 && s_nvs.handles[handle - 1].open && key && length);
    assert(xiaotai_require_internal_stack("mock_nvs_get_str") == XIAOTAI_OK);
    const mock_nvs_handle_t *h = &s_nvs.handles[handle - 1];
    if (out_value != NULL) {
        atomic_store(&s_nvs.in_get, true);
        while (atomic_load(&s_nvs.hold_in_get)) xiaotai_delay_ms(1U);
        atomic_store(&s_nvs.in_get, false);
        if (s_nvs.corrupt_second_read_buf && *length > 0U) {
            /* Simulate flash read writing partial/corrupt data before failing CRC. */
            memset(out_value, 'X', *length);
            s_nvs.corrupt_second_read_buf = false;
        }
        if (s_nvs.next_get_second_err != ESP_OK) {
            esp_err_t rc = s_nvs.next_get_second_err;
            s_nvs.next_get_second_err = ESP_OK;
            return rc;
        }
    }
    for (int i = 0; i < 16; ++i) {
        const mock_nvs_entry_t *e = &s_nvs.entries[i];
        if (!e->used) continue;
        if (strcmp(e->part, h->part) != 0 || strcmp(e->space, h->space) != 0 || strcmp(e->key, key) != 0) {
            continue;
        }
        if (e->is_non_str) return ESP_ERR_NVS_TYPE_MISMATCH;
        if (!out_value) {
            *length = e->len;
            return ESP_OK;
        }
        if (*length < e->len) {
            *length = e->len;
            return ESP_ERR_NVS_INVALID_LENGTH;
        }
        memcpy(out_value, e->value, e->len);
        if (s_nvs.drop_nul_on_second_read && e->len > 0U) {
            out_value[e->len - 1U] = '!';
            s_nvs.drop_nul_on_second_read = false;
        }
        *length = e->len;
        return ESP_OK;
    }
    return ESP_ERR_NVS_NOT_FOUND;
}

void nvs_close(nvs_handle_t handle)
{
    assert(handle >= 1 && handle <= 8 && s_nvs.handles[handle - 1].open);
    s_nvs.handles[handle - 1].open = false;
    ++s_nvs.close_calls;
}

/* ----------------------------------------------------- tests */

static int s_vpin_configure_calls;
static xiaotai_err_t vpin_cfg(void *ctx, uint32_t off, uint32_t dir, uint32_t init, uint32_t ms)
{
    (void)ctx; (void)off; (void)dir; (void)init; (void)ms;
    ++s_vpin_configure_calls;
    return XIAOTAI_OK;
}
static xiaotai_err_t vpin_read(void *ctx, uint32_t off, uint32_t *lvl, uint32_t ms)
{
    (void)ctx; (void)off; (void)ms; *lvl = 0U; return XIAOTAI_OK;
}
static xiaotai_err_t vpin_write(void *ctx, uint32_t off, uint32_t lvl, uint32_t ms)
{
    (void)ctx; (void)off; (void)lvl; (void)ms; return XIAOTAI_OK;
}

static void dummy_irq(void *ctx, uint32_t lvl, uint64_t ts)
{
    (void)ctx; (void)lvl; (void)ts;
}

static void test_idf_gpio_pull(void)
{
    const xiaotai_chip_cap_t *disc = xiaotai_chip_query(XIAOTAI_CHIP_DISCOVERY);
    assert(disc && disc->major == 1U && disc->minor >= 3U);

    const xiaotai_chip_cap_t *gcap = xiaotai_chip_query(XIAOTAI_CHIP_GPIO);
    assert(gcap && chip_check_cap(gcap, XIAOTAI_CHIP_GPIO, 1U) == XIAOTAI_OK);
    assert((gcap->features & XIAOTAI_GPIO_PULL) != 0U);
    const xiaotai_gpio_ops_t *gpio = (const xiaotai_gpio_ops_t *)gcap->ops;

    xiaotai_gpio_t *sent = (xiaotai_gpio_t *)(uintptr_t)0xCAFEBABEU;
    /* Invalid initial or unknown direction -> INVALID_ARG, handle untouched. */
    assert(gpio->open(5U, XIAOTAI_GPIO_INPUT_NO_PULL, 1U, 100U, &sent) == XIAOTAI_ERR_INVALID_ARG &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0xCAFEBABEU);
    assert(gpio->open(5U, XIAOTAI_GPIO_INPUT_PULL_UP, 1U, 100U, &sent) == XIAOTAI_ERR_INVALID_ARG &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0xCAFEBABEU);
    assert(gpio->open(5U, XIAOTAI_GPIO_INPUT_PULL_DOWN, 1U, 100U, &sent) == XIAOTAI_ERR_INVALID_ARG &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0xCAFEBABEU);
    assert(gpio->open(5U, 5U, 0U, 100U, &sent) == XIAOTAI_ERR_INVALID_ARG &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0xCAFEBABEU);
    assert(gpio->open(5U, XIAOTAI_GPIO_INPUT_PULL_UP, 0U, 100U, NULL) == XIAOTAI_ERR_INVALID_ARG);

    /* Virtual pin (bound) rejects pull modes with NOT_SUPPORTED without invoking provider. */
    xiaotai_gpio_provider_t prov = {sizeof(prov), NULL, vpin_cfg, vpin_read, vpin_write};
    xiaotai_gpio_binding_t *bind = NULL;
    assert(gpio->bind(0x80000000U, 4U, &prov, &bind) == XIAOTAI_OK && bind != NULL);
    assert(gpio->open(0x80000000U, XIAOTAI_GPIO_INPUT_NO_PULL, 0U, 100U, &sent) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(gpio->open(0x80000000U, XIAOTAI_GPIO_INPUT_PULL_UP, 0U, 100U, &sent) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(gpio->open(0x80000000U, XIAOTAI_GPIO_INPUT_PULL_DOWN, 0U, 100U, &sent) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(sent == (xiaotai_gpio_t *)(uintptr_t)0xCAFEBABEU && s_vpin_configure_calls == 0);
    assert(gpio->unbind(bind, 100U) == XIAOTAI_OK);

    /* Input-only pin (GPIO 35: valid GPIO, NOT valid output GPIO):
     * - Plain INPUT and INPUT_NO_PULL succeed.
     * - PULL_UP and PULL_DOWN return NOT_SUPPORTED without calling gpio_config or acquiring handle.
     * - OUTPUT retains v1.0 NOT_FOUND. */
    assert(gpio->open(35U, XIAOTAI_GPIO_OUTPUT, 0U, 100U, &sent) == XIAOTAI_ERR_NOT_FOUND);
    const int cfg_before_35 = s_gpio.config_calls[35];
    assert(gpio->open(35U, XIAOTAI_GPIO_INPUT_PULL_UP, 0U, 100U, &sent) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(gpio->open(35U, XIAOTAI_GPIO_INPUT_PULL_DOWN, 0U, 100U, &sent) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(s_gpio.config_calls[35] == cfg_before_35 && sent == (xiaotai_gpio_t *)(uintptr_t)0xCAFEBABEU);
    xiaotai_gpio_t *in_only = NULL;
    assert(gpio->open(35U, XIAOTAI_GPIO_INPUT_NO_PULL, 0U, 100U, &in_only) == XIAOTAI_OK && in_only != NULL);
    assert(s_gpio.last_cfg[35].mode == GPIO_MODE_INPUT &&
           s_gpio.last_cfg[35].pull_up_en == GPIO_PULLUP_DISABLE &&
           s_gpio.last_cfg[35].pull_down_en == GPIO_PULLDOWN_DISABLE);
    assert(gpio->close(in_only) == XIAOTAI_OK);

    /* Invalid native pin (GPIO 45): NOT_SUPPORTED for pull, NOT_FOUND for plain INPUT. */
    assert(gpio->open(45U, XIAOTAI_GPIO_INPUT_PULL_UP, 0U, 100U, &sent) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(gpio->open(45U, XIAOTAI_GPIO_INPUT, 0U, 100U, &sent) == XIAOTAI_ERR_NOT_FOUND);

    /* Hardware gpio_config failure rolls back cleanly (resets pin & releases reservation). */
    s_gpio.next_config_err = ESP_FAIL;
    const int resets_before = s_gpio.reset_calls[6];
    assert(gpio->open(6U, XIAOTAI_GPIO_INPUT_PULL_UP, 0U, 100U, &sent) == XIAOTAI_FAIL &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0xCAFEBABEU);
    assert(s_gpio.reset_calls[6] == resets_before + 1);

    /* NO_PULL, PULL_UP, PULL_DOWN configure exact gpio_config_t fields, disallow write, allow read. */
    static const struct {
        uint32_t dir;
        gpio_pullup_t pu;
        gpio_pulldown_t pd;
    } cases[] = {
        {XIAOTAI_GPIO_INPUT_NO_PULL, GPIO_PULLUP_DISABLE, GPIO_PULLDOWN_DISABLE},
        {XIAOTAI_GPIO_INPUT_PULL_UP, GPIO_PULLUP_ENABLE, GPIO_PULLDOWN_DISABLE},
        {XIAOTAI_GPIO_INPUT_PULL_DOWN, GPIO_PULLUP_DISABLE, GPIO_PULLDOWN_ENABLE},
    };
    for (size_t i = 0U; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        xiaotai_gpio_t *h = NULL;
        assert(gpio->open(6U, cases[i].dir, 0U, 100U, &h) == XIAOTAI_OK && h != NULL);
        assert(s_gpio.last_cfg[6].pin_bit_mask == (UINT64_C(1) << 6));
        assert(s_gpio.last_cfg[6].mode == GPIO_MODE_INPUT);
        assert(s_gpio.last_cfg[6].pull_up_en == cases[i].pu);
        assert(s_gpio.last_cfg[6].pull_down_en == cases[i].pd);
        assert(s_gpio.last_cfg[6].intr_type == GPIO_INTR_DISABLE);
        assert(gpio->write(h, 1U, 0U) == XIAOTAI_ERR_INVALID_STATE);
        s_gpio.level[6] = 1U;
        uint32_t lvl = 0U;
        assert(gpio->read(h, &lvl, 0U) == XIAOTAI_OK && lvl == 1U);
        assert(gpio->close(h) == XIAOTAI_OK);
    }

    /* Pull-up input supports TASK IRQ subscribe/unsubscribe. */
    xiaotai_gpio_t *btn = NULL;
    assert(gpio->open(7U, XIAOTAI_GPIO_INPUT_PULL_UP, 0U, 100U, &btn) == XIAOTAI_OK && btn != NULL);
    assert(gpio->subscribe(btn, XIAOTAI_GPIO_FALLING, XIAOTAI_GPIO_TASK, dummy_irq, NULL) == XIAOTAI_OK);
    assert(s_gpio.intr_type[7] == GPIO_INTR_NEGEDGE && s_gpio.isr_fn[7] != NULL);
    assert(gpio->unsubscribe(btn, 100U) == XIAOTAI_OK);
    assert(gpio->close(btn) == XIAOTAI_OK);

    /* Plain INPUT preserves v1.0 default behavior. */
    xiaotai_gpio_t *plain = NULL;
    assert(gpio->open(8U, XIAOTAI_GPIO_INPUT, 0U, 100U, &plain) == XIAOTAI_OK && plain != NULL);
    assert(s_gpio.last_cfg[8].mode == GPIO_MODE_INPUT &&
           s_gpio.last_cfg[8].pull_up_en == GPIO_PULLUP_DISABLE &&
           s_gpio.last_cfg[8].pull_down_en == GPIO_PULLDOWN_DISABLE);
    assert(gpio->close(plain) == XIAOTAI_OK);

    /* PWM bus_wave_stop still drives pin LOW (docs/framework/chip-interface.md:105). */
    const xiaotai_pwm_ops_t *pwm = (const xiaotai_pwm_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_PWM)->ops;
    xiaotai_pwm_t *ch = NULL;
    uint32_t hz = 0U, ppm = 0U;
    s_gpio.level[12] = 1U;
    assert(pwm->open(12U, &ch) == XIAOTAI_OK && ch != NULL);
    assert(s_gpio.level[12] == 0U);
    assert(pwm->set(ch, 1000U, 500000U, &hz, &ppm) == XIAOTAI_OK);
    s_gpio.level[12] = 1U;
    assert(pwm->close(ch) == XIAOTAI_OK);
    assert(s_gpio.level[12] == 0U && s_gpio.last_cfg[12].mode == GPIO_MODE_INPUT_OUTPUT);
    assert(s_gpio.ledc_reserve_conflicts == 0);
    assert(s_gpio.gpio_reserve_conflicts == 0);
    assert(!esp_gpio_is_reserved(UINT64_C(1) << 12));
}

static void test_idf_pwm_gpio_reserve(void)
{
    const xiaotai_gpio_ops_t *gpio = (const xiaotai_gpio_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_GPIO)->ops;
    const xiaotai_pwm_ops_t *pwm = (const xiaotai_pwm_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_PWM)->ops;
    const uint32_t pin = 26U;
    const uint64_t bit = UINT64_C(1) << pin;

    s_gpio.ledc_reserve_conflicts = 0;
    s_gpio.gpio_reserve_conflicts = 0;
    s_gpio.ledc_ch_config_calls = 0;
    s_gpio.ledc_ch_deconfig_calls = 0;
    s_gpio.ledc_set_duty_calls = 0;
    s_gpio.ledc_update_duty_calls = 0;
    s_gpio.ledc_stop_calls = 0;

    /* 1. ST7701 active-low backlight lifecycle on GPIO 26:
     *    GPIO HIGH (off) -> close -> PWM open (initial LOW, zero reset glitch)
     *    -> first set (5 kHz 20%) -> brightness update (50%) -> sleep (100% idle HIGH)
     *    -> wake (50%) -> freq change (2 kHz 25%) -> close (drives LOW, releases reserve)
     *    -> re-open GPIO HIGH (off) -> close. Zero GPIO/LEDC reserve conflicts throughout. */
    xiaotai_gpio_t *bl_gpio = NULL;
    assert(gpio->open(pin, XIAOTAI_GPIO_OUTPUT, 1U, 100U, &bl_gpio) == XIAOTAI_OK && bl_gpio != NULL);
    assert(s_gpio.level[pin] == 1U && esp_gpio_is_reserved(bit));
    assert(gpio->close(bl_gpio) == XIAOTAI_OK);
    assert(!esp_gpio_is_reserved(bit));

    xiaotai_pwm_t *ch = NULL;
    uint32_t hz = 0U, ppm = 0U;
    const int resets_before_open = s_gpio.reset_calls[pin];
    assert(pwm->open(pin, &ch) == XIAOTAI_OK && ch != NULL);
    assert(s_gpio.level[pin] == 0U && esp_gpio_is_reserved(bit));
    assert(s_gpio.reset_calls[pin] == resets_before_open);

    /* First pwm->set configures LEDC channel once without gpio_reset_pin() glitch or conflict. */
    assert(pwm->set(ch, 5000U, 200000U, &hz, &ppm) == XIAOTAI_OK && hz == 5000U);
    assert(s_gpio.ledc_ch_config_calls == 1);
    assert(s_gpio.reset_calls[pin] == resets_before_open);
    assert(esp_gpio_is_reserved(bit));
    assert(s_gpio.ledc_reserve_conflicts == 0 && s_gpio.gpio_reserve_conflicts == 0);

    /* Subsequent pwm->set updates duty via ledc_set_duty/ledc_update_duty, never re-calling ledc_channel_config. */
    assert(pwm->set(ch, 5000U, 500000U, &hz, &ppm) == XIAOTAI_OK && hz == 5000U);
    assert(s_gpio.ledc_ch_config_calls == 1);
    assert(s_gpio.ledc_set_duty_calls == 1 && s_gpio.ledc_update_duty_calls == 1);
    assert(s_gpio.ledc_reserve_conflicts == 0 && s_gpio.gpio_reserve_conflicts == 0);

    /* 100% endpoint (active-low OFF / sleep) stops LEDC with idle HIGH without re-reserving. */
    assert(pwm->set(ch, 5000U, 1000000U, &hz, &ppm) == XIAOTAI_OK && ppm == 1000000U);
    assert(s_gpio.ledc_ch_config_calls == 1 && s_gpio.ledc_last_idle[0] == 1U);

    /* Resuming from 100% endpoint and changing frequency also never re-reserves. */
    assert(pwm->set(ch, 2000U, 250000U, &hz, &ppm) == XIAOTAI_OK && hz == 2000U);
    assert(s_gpio.ledc_ch_config_calls == 1 && s_gpio.ledc_update_duty_calls == 2);

    /* Rollback on mid-update duty failure preserves previous freq/duty without conflict. */
    s_gpio.next_ledc_duty_err = ESP_FAIL;
    assert(pwm->set(ch, 1000U, 750000U, &hz, &ppm) == XIAOTAI_FAIL);
    assert(s_gpio.ledc_timer_freq[0] == 2000U);
    assert(s_gpio.ledc_reserve_conflicts == 0 && s_gpio.gpio_reserve_conflicts == 0);

    /* Close stops LEDC, deconfigures channel, drives pin LOW, and releases IDF reserve. */
    s_gpio.level[pin] = 1U;
    assert(pwm->close(ch) == XIAOTAI_OK);
    assert(s_gpio.ledc_ch_deconfig_calls == 1);
    assert(s_gpio.level[pin] == 0U && s_gpio.last_cfg[pin].mode == GPIO_MODE_INPUT_OUTPUT);
    assert(!esp_gpio_is_reserved(bit));
    assert(s_gpio.ledc_reserve_conflicts == 0 && s_gpio.gpio_reserve_conflicts == 0);

    /* Re-opening GPIO on the same pin after pwm->close() has zero conflict. */
    assert(gpio->open(pin, XIAOTAI_GPIO_OUTPUT, 1U, 100U, &bl_gpio) == XIAOTAI_OK && bl_gpio != NULL);
    assert(s_gpio.gpio_reserve_conflicts == 0);
    assert(gpio->close(bl_gpio) == XIAOTAI_OK);

    /* 2. Active-high close/re-open cycle & close-without-set cycle: zero conflicts. */
    assert(pwm->open(pin, &ch) == XIAOTAI_OK && ch != NULL);
    assert(pwm->close(ch) == XIAOTAI_OK);
    assert(s_gpio.level[pin] == 0U && !esp_gpio_is_reserved(bit));
    assert(s_gpio.gpio_reserve_conflicts == 0 && s_gpio.ledc_reserve_conflicts == 0);

    /* 3. First pwm->set failure inside ledc_channel_config restores GPIO reservation cleanly. */
    assert(pwm->open(pin, &ch) == XIAOTAI_OK && ch != NULL);
    s_gpio.next_ledc_ch_err = ESP_FAIL;
    assert(pwm->set(ch, 5000U, 500000U, &hz, &ppm) == XIAOTAI_FAIL);
    assert(esp_gpio_is_reserved(bit));
    assert(pwm->set(ch, 5000U, 500000U, &hz, &ppm) == XIAOTAI_OK);
    assert(pwm->close(ch) == XIAOTAI_OK);
    assert(!esp_gpio_is_reserved(bit));

    /* 4. First pwm->set failure inside ledc_stop (0% endpoint) tears down LEDC and restores GPIO reserve. */
    assert(pwm->open(pin, &ch) == XIAOTAI_OK && ch != NULL);
    s_gpio.next_ledc_stop_err = ESP_FAIL;
    assert(pwm->set(ch, 5000U, 0U, &hz, &ppm) == XIAOTAI_FAIL);
    assert(esp_gpio_is_reserved(bit));
    assert(pwm->close(ch) == XIAOTAI_OK);
    assert(!esp_gpio_is_reserved(bit));
    assert(s_gpio.gpio_reserve_conflicts == 0 && s_gpio.ledc_reserve_conflicts == 0);

    const xiaotai_pwm_config_ops_t *ext = xiaotai_chip_query(XIAOTAI_CHIP_PWM)->ops;
    xiaotai_pwm_config_t cfg = {.active_low = 1, .explicit_route = 1, .timer = 2,
                                 .channel = 3, .resolution_bits = 10};
    assert(!ext->open_config(pin, &cfg, &ch) && s_gpio.level[pin] == 1);
    s_gpio.next_ledc_stop_err = ESP_FAIL;
    assert(pwm->set(ch, 5000, 0, &hz, &ppm) == XIAOTAI_FAIL);
    assert(s_gpio.level[pin] == 1 && !s_gpio.ledc_timer_freq[2] && esp_gpio_is_reserved(bit));
    assert(!pwm->set(ch, 5000, 250000, &hz, &ppm) && hz == 5000 && ppm == 250000);
    assert(s_gpio.timer_sel[3] == 2 && s_gpio.resolution[2] == 10);
    assert(pwm->set(ch, 100000, 500000, &hz, &ppm) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(hz == 5000 && ppm == 250000 && s_gpio.ledc_timer_freq[2] == 5000);
    assert(s_gpio.inverted[3] && s_gpio.ledc_last_duty[3] == 256);
    s_gpio.next_ledc_stop_err = ESP_FAIL;
    assert(ext->close_at(ch, 0) == XIAOTAI_FAIL && esp_gpio_is_reserved(bit));
    assert(!ext->close_at(ch, 0) && !esp_gpio_is_reserved(bit));
    assert(s_gpio.ledc_last_idle[3] == 1 && !s_gpio.level[pin] && !s_gpio.ledc_timer_freq[2]);

    cfg.channel = 8;
    assert(ext->open_config(pin, &cfg, &ch) == XIAOTAI_ERR_NOT_FOUND);
    cfg.channel = 7;
    cfg.timer = 4;
    assert(ext->open_config(pin, &cfg, &ch) == XIAOTAI_ERR_NOT_FOUND);
    cfg.timer = 0;
    cfg.resolution_bits = 15;
    assert(ext->open_config(pin, &cfg, &ch) == XIAOTAI_ERR_NOT_SUPPORTED);
    cfg.resolution_bits = 8;
    assert(!ext->open_config(pin, &cfg, &ch));
    assert(!pwm->set(ch, 100000, 996094, &hz, &ppm) && hz == 100000);
    assert(s_gpio.resolution[0] == 8 && s_gpio.ledc_last_duty[7] == 255);
    xiaotai_pwm_t *other = NULL;
    assert(!pwm->open(27, &other));
    assert(!pwm->set(other, 5000, 500000, &hz, &ppm));
    assert(s_gpio.timer_sel[0] == 1 && !ext->close_at(other, 1));
    s_gpio.next_ledc_duty_err = ESP_FAIL;
    assert(pwm->set(ch, 20000, 750000, &hz, &ppm) == XIAOTAI_FAIL);
    assert(hz == 5000 && ppm == 500000 && s_gpio.ledc_timer_freq[0] == 100000);
    assert(s_gpio.ledc_last_duty[7] == 255);
    assert(!pwm->set(ch, 100000, 0, &hz, &ppm) && s_gpio.ledc_last_idle[7] == 0);
    assert(!pwm->set(ch, 100000, 1000000, &hz, &ppm) && s_gpio.ledc_last_idle[7] == 1);
    s_gpio.strict_hold_pair = true;
    s_gpio.next_config_err = ESP_FAIL;
    assert(pwm->close(ch) == XIAOTAI_FAIL && s_gpio.held[pin]);
    assert(pwm->open(pin, &other) == XIAOTAI_ERR_BUSY);
    assert(!ext->close_at(ch, 1) && !s_gpio.held[pin]);
    s_gpio.strict_hold_pair = false;
    assert(s_gpio.level[pin] == 1 && !esp_gpio_is_reserved(bit));
    assert(!s_gpio.gpio_reserve_conflicts && !s_gpio.ledc_reserve_conflicts);
}

static void test_idf_backlight_shutdown(void)
{
    const xiaotai_gpio_ops_t *gpio = (const xiaotai_gpio_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_GPIO)->ops;
    const xiaotai_pwm_ops_t *pwm = (const xiaotai_pwm_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_PWM)->ops;
    const xiaotai_pwm_config_ops_t *pwm_ext = (const xiaotai_pwm_config_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_PWM)->ops;

    s_gpio.gpio_reserve_conflicts = 0;
    s_gpio.ledc_reserve_conflicts = 0;

    /* 1. No-backlight configuration (pin < 0): safe no-op, touches no GPIO or shutdown slot. */
    assert(bus_register_backlight_shutdown(-1, true) == XIAOTAI_OK);
    assert(bus_register_backlight_shutdown(-1, false) == XIAOTAI_OK);
    assert(s_sys.register_calls == 0 && s_sys.active_count == 0);

    /* 2. Invalid or input-only pins rejected without registering shutdown handler. */
    assert(bus_register_backlight_shutdown(35, true) == XIAOTAI_ERR_INVALID_ARG);
    assert(bus_register_backlight_shutdown(64, false) == XIAOTAI_ERR_INVALID_ARG);
    assert(s_sys.register_calls == 0 && s_sys.active_count == 0);

    /* 3. Shutdown slot exhaustion propagates NO_MEM, stays unarmed, and STILL releases
     *    any cross-reboot pad hold so the board never stays permanently dark. */
    s_gpio.held[26] = true;
    s_gpio.held_pad_level[26] = 1U;
    s_sys.next_register_err = ESP_ERR_NO_MEM;
    assert(bus_register_backlight_shutdown(26, true) == XIAOTAI_ERR_NO_MEM);
    assert(!s_gpio.held[26] && s_gpio.level[26] == 1U && !esp_gpio_is_reserved(UINT64_C(1) << 26));
    assert(s_sys.active_count == 0);
    const int hold_en_before_unarmed = s_gpio.hold_en_calls[26];
    sim_esp_restart();
    assert(!s_gpio.held[26] && s_gpio.hold_en_calls[26] == hold_en_before_unarmed);

    /* 4. Active-low PWM backlight (Waveshare P4 4.3C GPIO26):
     *    Boot 1 releases prior soft-reboot pad hold cleanly while keeping pin HIGH (OFF),
     *    registers exactly one shutdown handler, allows ST7701 GPIO->PWM bring-up with
     *    zero reserve conflicts, ignores duplicate registration while PWM is live, and on
     *    esp_restart() disconnects LEDC, drives HIGH (OFF), and latches gpio_hold_en(26). */
    const uint32_t pin43c = 26U;
    const uint64_t bit43c = UINT64_C(1) << pin43c;
    s_gpio.held[pin43c] = true;
    s_gpio.held_pad_level[pin43c] = 1U;
    s_gpio.level[pin43c] = 0U; /* simulate stale latch before preloading OFF */
    const int dis_before_43c = s_gpio.hold_dis_calls[pin43c];

    assert(bus_register_backlight_shutdown((int)pin43c, true) == XIAOTAI_OK);
    assert(s_gpio.level[pin43c] == 1U);
    assert(!s_gpio.held[pin43c] && s_gpio.hold_dis_calls[pin43c] == dis_before_43c + 1);
    assert(!esp_gpio_is_reserved(bit43c));
    assert(s_sys.active_count == 1);
    assert(s_gpio.gpio_reserve_conflicts == 0);

    /* ST7701 bring-up: GPIO HIGH (OFF) until first frame, then PWM 80% active-low (200000 ppm). */
    xiaotai_gpio_t *bl_gpio = NULL;
    assert(gpio->open(pin43c, XIAOTAI_GPIO_OUTPUT, 1U, 100U, &bl_gpio) == XIAOTAI_OK && bl_gpio != NULL);
    assert(s_gpio.level[pin43c] == 1U && !s_gpio.held[pin43c]);
    assert(gpio->close(bl_gpio) == XIAOTAI_OK);

    xiaotai_pwm_t *bl_pwm = NULL;
    uint32_t hz = 0U, ppm = 0U;
    assert(pwm->open(pin43c, &bl_pwm) == XIAOTAI_OK && bl_pwm != NULL);
    assert(pwm->set(bl_pwm, 5000U, 200000U, &hz, &ppm) == XIAOTAI_OK && hz == 5000U);
    assert(s_gpio.level[pin43c] == 0U && !s_gpio.held[pin43c]);

    /* Duplicate registration for the same (pin, active_low) during live PWM is a safe no-op. */
    const int cfg_before_dup = s_gpio.config_calls[pin43c];
    const int reg_before_dup = s_sys.register_calls;
    assert(bus_register_backlight_shutdown((int)pin43c, true) == XIAOTAI_OK);
    assert(s_gpio.config_calls[pin43c] == cfg_before_dup);
    assert(s_sys.register_calls == reg_before_dup && s_sys.active_count == 1);

    /* Soft reboot (esp_restart): disconnects LEDC -> GPIO OUTPUT HIGH (OFF) -> gpio_hold_en(26). */
    const int hold_en_43c = s_gpio.hold_en_calls[pin43c];
    sim_esp_restart();
    assert(s_gpio.level[pin43c] == 1U);
    assert(s_gpio.last_cfg[pin43c].mode == GPIO_MODE_OUTPUT);
    assert(s_gpio.held[pin43c] && s_gpio.held_pad_level[pin43c] == 1U);
    assert(s_gpio.hold_en_calls[pin43c] == hold_en_43c + 1);
    assert(s_gpio.gpio_reserve_conflicts == 0 && s_gpio.ledc_reserve_conflicts == 0);

    /* Re-invoking shutdown while unarmed is a safe one-shot no-op. */
    sim_esp_restart();
    assert(s_gpio.hold_en_calls[pin43c] == hold_en_43c + 1);

    /* Next boot after soft reboot: bus_register_backlight_shutdown() releases the latched pad
     * hold BEFORE the display driver initializes GPIO/PWM so backlight lights up after first frame. */
    assert(bus_register_backlight_shutdown((int)pin43c, true) == XIAOTAI_OK);
    assert(s_gpio.level[pin43c] == 1U && !s_gpio.held[pin43c]);
    assert(!esp_gpio_is_reserved(bit43c));
    assert(s_sys.active_count == 1);

    /* Clean up previous simulated boot's host PWM handle, then verify next-boot bring-up succeeds. */
    assert(pwm->close(bl_pwm) == XIAOTAI_OK);
    assert(gpio->open(pin43c, XIAOTAI_GPIO_OUTPUT, 1U, 100U, &bl_gpio) == XIAOTAI_OK && bl_gpio != NULL);
    assert(s_gpio.level[pin43c] == 1U && !s_gpio.held[pin43c]);
    assert(gpio->close(bl_gpio) == XIAOTAI_OK);
    assert(pwm->open(pin43c, &bl_pwm) == XIAOTAI_OK && bl_pwm != NULL);
    assert(pwm->set(bl_pwm, 5000U, 200000U, &hz, &ppm) == XIAOTAI_OK);
    assert(!s_gpio.held[pin43c]);
    assert(pwm->close(bl_pwm) == XIAOTAI_OK);
    assert(s_gpio.gpio_reserve_conflicts == 0 && s_gpio.ledc_reserve_conflicts == 0);

    /* 5. Active-high PWM backlight (Waveshare P4 3.5 GPIO28):
     *    OFF level is LOW (0); shutdown handler drives LOW and holds LOW; next boot unlocks hold. */
    const uint32_t pin35 = 28U;
    s_gpio.held[pin35] = true;
    s_gpio.held_pad_level[pin35] = 0U;
    s_gpio.level[pin35] = 1U;
    assert(bus_register_backlight_shutdown((int)pin35, false) == XIAOTAI_OK);
    assert(s_gpio.level[pin35] == 0U && !s_gpio.held[pin35]);
    assert(s_sys.active_count == 1); /* reuses single shutdown handler slot */

    xiaotai_pwm_config_t p35_cfg = {.active_low = 0U, .explicit_route = 1U,
                                    .timer = 1U, .channel = 1U, .resolution_bits = 10U};
    xiaotai_pwm_t *p35_pwm = NULL;
    assert(pwm_ext->open_config(pin35, &p35_cfg, &p35_pwm) == XIAOTAI_OK && p35_pwm != NULL);
    assert(pwm->set(p35_pwm, 5000U, 800000U, &hz, &ppm) == XIAOTAI_OK);
    s_gpio.level[pin35] = 1U; /* active-high ON before reboot */
    sim_esp_restart();
    assert(s_gpio.level[pin35] == 0U);
    assert(s_gpio.last_cfg[pin35].mode == GPIO_MODE_OUTPUT);
    assert(s_gpio.held[pin35] && s_gpio.held_pad_level[pin35] == 0U);

    assert(bus_register_backlight_shutdown((int)pin35, false) == XIAOTAI_OK);
    assert(s_gpio.level[pin35] == 0U && !s_gpio.held[pin35]);
    assert(pwm_ext->close_at(p35_pwm, 0U) == XIAOTAI_OK);
    assert(s_gpio.gpio_reserve_conflicts == 0 && s_gpio.ledc_reserve_conflicts == 0);

    /* 6. Active-low GPIO-only backlight (SZPI-S3 style): ON is LOW, reboot holds HIGH (OFF). */
    const uint32_t pin_gpio_al = 25U;
    assert(bus_register_backlight_shutdown((int)pin_gpio_al, true) == XIAOTAI_OK);
    assert(s_gpio.level[pin_gpio_al] == 1U && !s_gpio.held[pin_gpio_al]);
    xiaotai_gpio_t *g_al = NULL;
    assert(gpio->open(pin_gpio_al, XIAOTAI_GPIO_OUTPUT, 1U, 100U, &g_al) == XIAOTAI_OK);
    assert(gpio->write(g_al, 0U, 100U) == XIAOTAI_OK && s_gpio.level[pin_gpio_al] == 0U);
    sim_esp_restart();
    assert(s_gpio.level[pin_gpio_al] == 1U && s_gpio.held[pin_gpio_al] && s_gpio.held_pad_level[pin_gpio_al] == 1U);
    assert(bus_register_backlight_shutdown((int)pin_gpio_al, true) == XIAOTAI_OK);
    assert(s_gpio.level[pin_gpio_al] == 1U && !s_gpio.held[pin_gpio_al]);
    assert(gpio->write(g_al, 0U, 100U) == XIAOTAI_OK && s_gpio.level[pin_gpio_al] == 0U && !s_gpio.held[pin_gpio_al]);
    assert(gpio->close(g_al) == XIAOTAI_OK);

    /* 7. Active-high GPIO-only backlight: ON is HIGH, reboot holds LOW (OFF). */
    const uint32_t pin_gpio_ah = 24U;
    assert(bus_register_backlight_shutdown((int)pin_gpio_ah, false) == XIAOTAI_OK);
    assert(s_gpio.level[pin_gpio_ah] == 0U && !s_gpio.held[pin_gpio_ah]);
    xiaotai_gpio_t *g_ah = NULL;
    assert(gpio->open(pin_gpio_ah, XIAOTAI_GPIO_OUTPUT, 0U, 100U, &g_ah) == XIAOTAI_OK);
    assert(gpio->write(g_ah, 1U, 100U) == XIAOTAI_OK && s_gpio.level[pin_gpio_ah] == 1U);
    sim_esp_restart();
    assert(s_gpio.level[pin_gpio_ah] == 0U && s_gpio.held[pin_gpio_ah] && s_gpio.held_pad_level[pin_gpio_ah] == 0U);
    assert(bus_register_backlight_shutdown((int)pin_gpio_ah, false) == XIAOTAI_OK);
    assert(s_gpio.level[pin_gpio_ah] == 0U && !s_gpio.held[pin_gpio_ah]);
    assert(gpio->write(g_ah, 1U, 100U) == XIAOTAI_OK && s_gpio.level[pin_gpio_ah] == 1U && !s_gpio.held[pin_gpio_ah]);
    assert(gpio->close(g_ah) == XIAOTAI_OK);

    /* 8. ESP_ERR_NOT_SUPPORTED from gpio_hold_dis is tolerated; unexpected errors propagate. */
    s_gpio.next_hold_dis_err = ESP_ERR_NOT_SUPPORTED;
    assert(bus_register_backlight_shutdown(23, false) == XIAOTAI_OK);
    s_gpio.next_hold_dis_err = ESP_FAIL;
    assert(bus_register_backlight_shutdown(22, false) == XIAOTAI_FAIL);

    /* 9. Atomic single-word state overwrite: switching both pin and polarity while
     *    already armed updates (armed, off_level, pin) in one release store; shutdown
     *    atomically exchanges to 0u, driving only the latest pin and disarming once. */
    const uint32_t pin_old = 21U;
    const uint32_t pin_new = 20U;
    assert(bus_register_backlight_shutdown((int)pin_old, true) == XIAOTAI_OK);
    assert(s_gpio.level[pin_old] == 1U && !s_gpio.held[pin_old]);
    /* Simulate pin_old turned ON (LOW) and pin_new turned ON (HIGH) before overwrite. */
    assert(gpio_set_level((gpio_num_t)pin_old, 0U) == ESP_OK);
    assert(bus_register_backlight_shutdown((int)pin_new, false) == XIAOTAI_OK);
    assert(s_gpio.level[pin_new] == 0U && !s_gpio.held[pin_new]);
    assert(gpio_set_level((gpio_num_t)pin_new, 1U) == ESP_OK);
    const int new_holds_before = s_gpio.hold_en_calls[pin_new];
    const int old_holds_before = s_gpio.hold_en_calls[pin_old];
    sim_esp_restart();
    assert(s_gpio.hold_en_calls[pin_new] == new_holds_before + 1);
    assert(s_gpio.hold_en_calls[pin_old] == old_holds_before);
    assert(s_gpio.held[pin_new] && s_gpio.level[pin_new] == 0U && s_gpio.held_pad_level[pin_new] == 0U);
    assert(!s_gpio.held[pin_old] && s_gpio.level[pin_old] == 0U);
    /* Second restart after atomic consume must be a strict no-op. */
    sim_esp_restart();
    assert(s_gpio.hold_en_calls[pin_new] == new_holds_before + 1);
    assert(s_gpio.hold_en_calls[pin_old] == old_holds_before);
    /* Next boot releases hold on pin_new cleanly. */
    assert(bus_register_backlight_shutdown((int)pin_new, false) == XIAOTAI_OK);
    assert(!s_gpio.held[pin_new] && s_gpio.level[pin_new] == 0U);
    assert(s_gpio.gpio_reserve_conflicts == 0 && s_gpio.ledc_reserve_conflicts == 0);
}

typedef struct {
    const xiaotai_kv_ro_ops_t *ops;
    xiaotai_signal_t done;
    xiaotai_err_t caller_stack_check;
    xiaotai_err_t result;
    char out[32];
} ext_stack_worker_t;

static void ext_stack_task(void *arg)
{
    ext_stack_worker_t *w = (ext_stack_worker_t *)arg;
    /* Prove this caller task really runs on an external (PSRAM) stack. */
    w->caller_stack_check = xiaotai_require_internal_stack("caller_ext_stack");
    w->result = w->ops->get_str("launcher", "wifi", "ssid", w->out, sizeof(w->out), 1000U);
    xiaotai_signal_give(&w->done);
    xiaotai_task_exit();
}

static void add_entry(int idx, const char *part, const char *space, const char *key,
                      const char *val, bool non_str)
{
    s_nvs.entries[idx].used = true;
    s_nvs.entries[idx].is_non_str = non_str;
    strcpy(s_nvs.entries[idx].part, part);
    strcpy(s_nvs.entries[idx].space, space);
    strcpy(s_nvs.entries[idx].key, key);
    const size_t n = strlen(val) + 1U;
    memcpy(s_nvs.entries[idx].value, val, n);
    s_nvs.entries[idx].len = n;
}

static void test_idf_kv_ro(void)
{
    memset(&s_nvs, 0, sizeof(s_nvs));

    /* Default "nvs" is ALREADY initialized; "launcher" and "factory" are uninitialized. */
    s_nvs.parts[0] = (mock_part_t){.present = true, .initialized = true, .name = "nvs"};
    s_nvs.parts[1] = (mock_part_t){.present = true, .initialized = false, .name = "launcher"};
    s_nvs.parts[2] = (mock_part_t){.present = true, .initialized = false, .name = "factory"};

    add_entry(0, "nvs", "wifi", "ssid", "DefaultSsidShouldNeverLeak", false);
    add_entry(1, "launcher", "wifi", "ssid", "LauncherNet", false);
    add_entry(2, "launcher", "wifi", "empty", "", false);
    add_entry(3, "launcher", "wifi", "numkey", "123", true);
    add_entry(4, "factory", "wifi", "ssid", "FactoryNet", false);

    /* Large entry (> 128 B stack buffer, == BUS_KV_RO_LIMIT == 2048 B) and oversized (2049 B). */
    char max_str[BUS_KV_RO_LIMIT];
    memset(max_str, 'M', BUS_KV_RO_LIMIT - 1U);
    max_str[BUS_KV_RO_LIMIT - 1U] = '\0';
    add_entry(5, "factory", "prov", "maxstr", max_str, false);

    char over_str[BUS_KV_RO_LIMIT + 1U];
    memset(over_str, 'O', BUS_KV_RO_LIMIT);
    over_str[BUS_KV_RO_LIMIT] = '\0';
    add_entry(6, "factory", "prov", "over", over_str, false);

    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_KV_RO);
    assert(cap != NULL && chip_check_cap(cap, XIAOTAI_CHIP_KV_RO, 0U) == XIAOTAI_OK);
    assert(cap->features == 0U && cap->limit == BUS_KV_RO_LIMIT);
    const xiaotai_kv_ro_ops_t *kv = (const xiaotai_kv_ro_ops_t *)cap->ops;

    /* 1. Argument validation leaves out unchanged. */
    char buf[64];
    memset(buf, 0x5A, sizeof(buf));
    char expected_untouched[64];
    memset(expected_untouched, 0x5A, sizeof(expected_untouched));

    assert(kv->get_str(NULL, "wifi", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_ERR_INVALID_ARG);
    assert(kv->get_str("launcher", NULL, "ssid", buf, sizeof(buf), 100U) == XIAOTAI_ERR_INVALID_ARG);
    assert(kv->get_str("launcher", "wifi", NULL, buf, sizeof(buf), 100U) == XIAOTAI_ERR_INVALID_ARG);
    assert(kv->get_str("launcher", "wifi", "ssid", NULL, sizeof(buf), 100U) == XIAOTAI_ERR_INVALID_ARG);
    assert(kv->get_str("launcher", "wifi", "ssid", buf, 0U, 100U) == XIAOTAI_ERR_INVALID_ARG);
    assert(kv->get_str("", "wifi", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_ERR_INVALID_ARG);
    assert(kv->get_str("launcher", "", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_ERR_INVALID_ARG);
    assert(kv->get_str("launcher", "wifi", "", buf, sizeof(buf), 100U) == XIAOTAI_ERR_INVALID_ARG);
    assert(kv->get_str("12345678901234567", "wifi", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_ERR_INVALID_ARG);
    assert(kv->get_str("launcher", "1234567890123456", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_ERR_INVALID_ARG);
    assert(kv->get_str("launcher", "wifi", "1234567890123456", buf, sizeof(buf), 100U) == XIAOTAI_ERR_INVALID_ARG);
    assert(memcmp(buf, expected_untouched, sizeof(buf)) == 0);
    assert(s_nvs.open_calls == 0);

    /* 2. P0-1: Reading uninitialized named partition initializes it ONCE, reads
     *    NVS_READONLY, closes its own handle, and NEVER calls nvs_flash_deinit_partition. */
    assert(kv->get_str("launcher", "wifi", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_OK);
    assert(strcmp(buf, "LauncherNet") == 0);
    assert(s_nvs.parts[1].init_calls == 1 && s_nvs.parts[1].deinit_calls == 0 && s_nvs.parts[1].initialized);
    assert(s_nvs.parts[0].initialized && s_nvs.parts[0].deinit_calls == 0);

    /* P0-1 regression: an external active NVS handle on the same partition remains
     * completely valid across kv_ro->get_str() calls (no deinit / handle teardown). */
    nvs_handle_t ext_launcher_h = 0;
    assert(nvs_open_from_partition("launcher", "wifi", NVS_READONLY, &ext_launcher_h) == ESP_OK);
    assert(kv->get_str("launcher", "wifi", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_OK);
    assert(strcmp(buf, "LauncherNet") == 0);
    assert(s_nvs.parts[1].init_calls == 1 && s_nvs.parts[1].deinit_calls == 0 && s_nvs.parts[1].initialized);
    assert(s_nvs.handles[ext_launcher_h - 1].open);
    size_t ext_len = sizeof(buf);
    assert(nvs_get_str(ext_launcher_h, "ssid", buf, &ext_len) == ESP_OK && strcmp(buf, "LauncherNet") == 0);
    nvs_close(ext_launcher_h);

    /* 3. Exact capacity == strlen + 1 succeeds; capacity == strlen fails INVALID_SIZE & preserves out. */
    memset(buf, 0x5A, sizeof(buf));
    assert(kv->get_str("launcher", "wifi", "ssid", buf, 11U, 100U) == XIAOTAI_ERR_INVALID_SIZE);
    assert(memcmp(buf, expected_untouched, sizeof(buf)) == 0);
    assert(kv->get_str("launcher", "wifi", "ssid", buf, 12U, 100U) == XIAOTAI_OK);
    assert(strcmp(buf, "LauncherNet") == 0);

    /* 4. Empty string "" works with capacity == 1. */
    memset(buf, 0x5A, sizeof(buf));
    assert(kv->get_str("launcher", "wifi", "empty", buf, 1U, 100U) == XIAOTAI_OK);
    assert(buf[0] == '\0' && (unsigned char)buf[1] == 0x5AU);

    /* 5. Multi-partition isolation: "factory" initializes once and stays initialized;
     *    missing partition returns NOT_FOUND and NEVER falls back to default "nvs". */
    assert(kv->get_str("factory", "wifi", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_OK);
    assert(strcmp(buf, "FactoryNet") == 0);
    assert(s_nvs.parts[2].init_calls == 1 && s_nvs.parts[2].deinit_calls == 0 && s_nvs.parts[2].initialized);

    memset(buf, 0x5A, sizeof(buf));
    assert(kv->get_str("missing", "wifi", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_ERR_NOT_FOUND);
    assert(kv->get_str("launcher", "missing_ns", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_ERR_NOT_FOUND);
    assert(kv->get_str("launcher", "wifi", "missing_key", buf, sizeof(buf), 100U) == XIAOTAI_ERR_NOT_FOUND);
    assert(kv->get_str("launcher", "wifi", "numkey", buf, sizeof(buf), 100U) == XIAOTAI_ERR_NOT_FOUND);
    assert(memcmp(buf, expected_untouched, sizeof(buf)) == 0);

    /* 6. Reading an ALREADY initialized partition ("nvs") does NOT deinit it afterwards! */
    assert(kv->get_str("nvs", "wifi", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_OK);
    assert(strcmp(buf, "DefaultSsidShouldNeverLeak") == 0);
    assert(s_nvs.parts[0].initialized && s_nvs.parts[0].init_calls == 0 && s_nvs.parts[0].deinit_calls == 0);

    /* 7. Large string == BUS_KV_RO_LIMIT (heap temp buffer, zero leak) & > limit (INVALID_SIZE). */
    char *big = (char *)malloc(BUS_KV_RO_LIMIT + 32U);
    assert(big != NULL);
    memset(big, 0x33, BUS_KV_RO_LIMIT + 32U);
    assert(kv->get_str("factory", "prov", "over", big, BUS_KV_RO_LIMIT + 32U, 100U) == XIAOTAI_ERR_INVALID_SIZE);
    for (size_t i = 0U; i < BUS_KV_RO_LIMIT + 32U; ++i) assert((unsigned char)big[i] == 0x33U);
    assert(kv->get_str("factory", "prov", "maxstr", big, BUS_KV_RO_LIMIT, 100U) == XIAOTAI_OK);
    assert(memcmp(big, max_str, BUS_KV_RO_LIMIT) == 0);
    free(big);

    /* 8. Mid-read flash/CRC error or missing NUL must leave caller out unchanged & close handle cleanly. */
    memset(buf, 0x5A, sizeof(buf));
    s_nvs.corrupt_second_read_buf = true;
    s_nvs.next_get_second_err = ESP_FAIL;
    assert(kv->get_str("launcher", "wifi", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_FAIL);
    assert(memcmp(buf, expected_untouched, sizeof(buf)) == 0);

    s_nvs.drop_nul_on_second_read = true;
    assert(kv->get_str("launcher", "wifi", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_FAIL);
    assert(memcmp(buf, expected_untouched, sizeof(buf)) == 0);

    /* 9. NVS init error on an uninitialized partition (e.g. NO_FREE_PAGES) returns error
     *    and NEVER erases partition. */
    s_nvs.parts[3] = (mock_part_t){.present = true, .initialized = false, .name = "corrupt"};
    s_nvs.next_init_err = ESP_ERR_NVS_NO_FREE_PAGES;
    assert(kv->get_str("corrupt", "wifi", "ssid", buf, sizeof(buf), 100U) == XIAOTAI_FAIL);
    assert(memcmp(buf, expected_untouched, sizeof(buf)) == 0);
    assert(s_nvs.parts[3].erase_calls == 0 && s_nvs.open_rw_calls == 0);

    /* 10. P0-2: Caller on external (PSRAM) stack routes NVS read to internal-RAM-stack worker. */
    ext_stack_worker_t ew = {.ops = kv, .caller_stack_check = XIAOTAI_OK, .result = XIAOTAI_FAIL};
    assert(xiaotai_signal_init(&ew.done) == XIAOTAI_OK);
    atomic_store_explicit(&s_sim_external_ram, true, memory_order_release);
    xiaotai_task_t ext_task;
    const xiaotai_task_config_t ext_cfg = {
        .name = "ext_caller", .entry = ext_stack_task, .arg = &ew,
        .stack_bytes = 4096U, .stack = XIAOTAI_MEM_BULK, .priority = 1U, .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(&ext_cfg, &ext_task) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&ew.done, 2000U));
    atomic_store_explicit(&s_sim_external_ram, false, memory_order_release);
    assert(ew.caller_stack_check == XIAOTAI_ERR_INVALID_STATE);
    assert(ew.result == XIAOTAI_OK && strcmp(ew.out, "LauncherNet") == 0);
    xiaotai_signal_deinit(&ew.done);

    /* 11. P0-2 timeout + caller buffer free safety (no UAF when worker completes late):
     *     Hold worker inside nvs_get_str, time out caller with heap-allocated out,
     *     immediately poison & free caller out, then release worker and confirm ASan/LSan clean
     *     and subsequent reads succeed. */
    atomic_store(&s_nvs.hold_in_get, true);
    char *ephemeral = (char *)malloc(32U);
    assert(ephemeral != NULL);
    memset(ephemeral, 0x5A, 32U);
    assert(kv->get_str("launcher", "wifi", "ssid", ephemeral, 32U, 15U) == XIAOTAI_ERR_TIMEOUT);
    for (size_t i = 0U; i < 32U; ++i) assert((unsigned char)ephemeral[i] == 0x5AU);
    /* Destroy caller output buffer BEFORE releasing the blocked worker! */
    memset(ephemeral, 0xCC, 32U);
    free(ephemeral);
    /* Concurrent second caller while worker is still blocked also times out cleanly. */
    memset(buf, 0x5A, sizeof(buf));
    assert(kv->get_str("factory", "wifi", "ssid", buf, sizeof(buf), 10U) == XIAOTAI_ERR_TIMEOUT);
    assert(memcmp(buf, expected_untouched, sizeof(buf)) == 0);
    /* Release worker and wait for abandoned jobs to drain & wipe cleanly. */
    atomic_store(&s_nvs.hold_in_get, false);
    assert(kv->get_str("factory", "wifi", "ssid", buf, sizeof(buf), 1000U) == XIAOTAI_OK);
    assert(strcmp(buf, "FactoryNet") == 0);

    /* Also test abandoned large (>128 B) read does not leak slot->large under LSan. */
    atomic_store(&s_nvs.hold_in_get, true);
    char *ephemeral_big = (char *)malloc(BUS_KV_RO_LIMIT);
    assert(ephemeral_big != NULL);
    memset(ephemeral_big, 0x5A, BUS_KV_RO_LIMIT);
    assert(kv->get_str("factory", "prov", "maxstr", ephemeral_big, BUS_KV_RO_LIMIT, 15U) == XIAOTAI_ERR_TIMEOUT);
    free(ephemeral_big);
    atomic_store(&s_nvs.hold_in_get, false);
    assert(kv->get_str("launcher", "wifi", "ssid", buf, sizeof(buf), 1000U) == XIAOTAI_OK);
    assert(strcmp(buf, "LauncherNet") == 0);

    /* Every opened handle was closed; deinit was NEVER called on any partition. */
    for (int i = 0; i < 8; ++i) assert(!s_nvs.handles[i].open);
    for (int i = 0; i < 4; ++i) assert(s_nvs.parts[i].deinit_calls == 0);
}

typedef struct {
    xiaotai_signal_t entered;
    xiaotai_signal_t release;
    atomic_bool active;
} blocking_irq_ctx_t;

static void blocking_irq(void *ctx, uint32_t lvl, uint64_t ts)
{
    (void)lvl;
    (void)ts;
    blocking_irq_ctx_t *b = (blocking_irq_ctx_t *)ctx;
    atomic_store_explicit(&b->active, true, memory_order_release);
    xiaotai_signal_give(&b->entered);
    assert(xiaotai_signal_take(&b->release, 5000U));
    atomic_store_explicit(&b->active, false, memory_order_release);
}

typedef struct {
    uint32_t pin;
    uint32_t edges;
    uint32_t timeout_ms;
    int rc;
} pin_op_ctx_t;

static void *watch_thread_fn(void *arg)
{
    pin_op_ctx_t *c = (pin_op_ctx_t *)arg;
    c->rc = bus_watch(c->pin, c->edges, dummy_irq, NULL);
    return NULL;
}

static void *unwatch_thread_fn(void *arg)
{
    pin_op_ctx_t *c = (pin_op_ctx_t *)arg;
    c->rc = bus_unwatch(c->pin, budget_start(c->timeout_ms));
    return NULL;
}

static void test_idf_gpio_watch_unwatch_guards(void)
{
    /* 1. P2-a regression: bus_watch() MUST NOT clobber l->running to false
     * while deliver() is executing an in-flight callback (breaks bus_unwatch
     * drain fence -> UAF). */
    const uint32_t pin_fence = 9U;
    blocking_irq_ctx_t bctx = {0};
    assert(xiaotai_signal_init(&bctx.entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&bctx.release) == XIAOTAI_OK);
    atomic_init(&bctx.active, false);

    assert(bus_watch(pin_fence, XIAOTAI_GPIO_FALLING, blocking_irq, &bctx) == 0);
    pthread_mutex_lock(&s_gpio.isr_lock);
    gpio_isr_t isr = s_gpio.isr_fn[pin_fence];
    void *isr_arg = s_gpio.isr_arg[pin_fence];
    pthread_mutex_unlock(&s_gpio.isr_lock);
    assert(isr != NULL);
    isr(isr_arg);
    assert(xiaotai_signal_take(&bctx.entered, 2000U));
    assert(atomic_load_explicit(&bctx.active, memory_order_acquire));

    const int rem_before_fence = atomic_load(&s_gpio.isr_remove_calls[pin_fence]);
    assert(bus_unwatch(pin_fence, budget_start(15U)) == XIAOTAI_ERR_TIMEOUT);
    assert(atomic_load(&s_gpio.isr_remove_calls[pin_fence]) == rem_before_fence + 1);

    /* Attempting bus_watch while old callback is still draining MUST return BUSY
     * and MUST keep l->running == true intact so bus_unwatch still blocks/times out. */
    assert(bus_watch(pin_fence, XIAOTAI_GPIO_FALLING, dummy_irq, NULL) == XIAOTAI_ERR_BUSY);
    assert(atomic_load_explicit(&bctx.active, memory_order_acquire));
    assert(bus_unwatch(pin_fence, budget_start(15U)) == XIAOTAI_ERR_TIMEOUT);

    /* Once callback completes, bus_unwatch drains cleanly without double-removing ISR. */
    xiaotai_signal_give(&bctx.release);
    assert(bus_unwatch(pin_fence, budget_start(2000U)) == 0);
    assert(!atomic_load_explicit(&bctx.active, memory_order_acquire));
    assert(atomic_load(&s_gpio.isr_remove_calls[pin_fence]) == rem_before_fence + 1);
    assert(bus_watch(pin_fence, XIAOTAI_GPIO_FALLING, dummy_irq, NULL) == 0);
    assert(bus_unwatch(pin_fence, budget_start(500U)) == 0);
    xiaotai_signal_deinit(&bctx.entered);
    xiaotai_signal_deinit(&bctx.release);

    /* 2. P2-b regression: concurrent bus_unwatch() while bus_watch() is inside
     * gpio_isr_handler_add() MUST wait for install to finish and remove the ISR
     * cleanly (never returning early and leaking a dangling ISR). */
    const uint32_t pin_add = 10U;
    atomic_store(&s_gpio.hold_in_isr_add, true);
    atomic_store(&s_gpio.in_isr_add, false);
    pin_op_ctx_t wop = {.pin = pin_add, .edges = XIAOTAI_GPIO_RISING, .rc = -999};
    pin_op_ctx_t uop = {.pin = pin_add, .timeout_ms = 2000U, .rc = -999};
    pthread_t tw, tu;
    assert(pthread_create(&tw, NULL, watch_thread_fn, &wop) == 0);
    while (!atomic_load_explicit(&s_gpio.in_isr_add, memory_order_acquire)) xiaotai_delay_ms(1U);
    assert(pthread_create(&tu, NULL, unwatch_thread_fn, &uop) == 0);
    xiaotai_delay_ms(15U);
    atomic_store_explicit(&s_gpio.hold_in_isr_add, false, memory_order_release);
    assert(pthread_join(tw, NULL) == 0);
    assert(pthread_join(tu, NULL) == 0);
    assert(wop.rc == 0 && uop.rc == 0);
    pthread_mutex_lock(&s_gpio.isr_lock);
    assert(s_gpio.isr_fn[pin_add] == NULL);
    pthread_mutex_unlock(&s_gpio.isr_lock);
    /* Pin must be cleanly unwatched and re-watchable. */
    assert(bus_watch(pin_add, XIAOTAI_GPIO_RISING, dummy_irq, NULL) == 0);
    assert(bus_unwatch(pin_add, budget_start(500U)) == 0);

    /* 3. P2-b regression: concurrent bus_unwatch() + bus_watch() while another
     * bus_unwatch() is inside gpio_isr_handler_remove() MUST remove ISR exactly
     * once and reject concurrent bus_watch() with BUSY. */
    const uint32_t pin_rem = 11U;
    assert(bus_watch(pin_rem, XIAOTAI_GPIO_RISING, dummy_irq, NULL) == 0);
    const int rem_before = atomic_load(&s_gpio.isr_remove_calls[pin_rem]);
    atomic_store(&s_gpio.hold_in_isr_remove, true);
    atomic_store(&s_gpio.in_isr_remove, false);
    pin_op_ctx_t u1 = {.pin = pin_rem, .timeout_ms = 2000U, .rc = -999};
    pin_op_ctx_t u2 = {.pin = pin_rem, .timeout_ms = 2000U, .rc = -999};
    pthread_t tu1, tu2;
    assert(pthread_create(&tu1, NULL, unwatch_thread_fn, &u1) == 0);
    while (!atomic_load_explicit(&s_gpio.in_isr_remove, memory_order_acquire)) xiaotai_delay_ms(1U);
    assert(bus_watch(pin_rem, XIAOTAI_GPIO_RISING, dummy_irq, NULL) == XIAOTAI_ERR_BUSY);
    assert(pthread_create(&tu2, NULL, unwatch_thread_fn, &u2) == 0);
    xiaotai_delay_ms(15U);
    atomic_store_explicit(&s_gpio.hold_in_isr_remove, false, memory_order_release);
    assert(pthread_join(tu1, NULL) == 0);
    assert(pthread_join(tu2, NULL) == 0);
    assert(u1.rc == 0 && u2.rc == 0);
    assert(atomic_load(&s_gpio.isr_remove_calls[pin_rem]) == rem_before + 1);
    pthread_mutex_lock(&s_gpio.isr_lock);
    assert(s_gpio.isr_fn[pin_rem] == NULL);
    pthread_mutex_unlock(&s_gpio.isr_lock);
}

int main(void)
{
    assert(pthread_mutex_init(&s_gpio.isr_lock, NULL) == 0);
    int err = bus_unwatch(40, (bus_budget){0});
    assert(err == XIAOTAI_ERR_NOT_FOUND);
    err = bus_watch(40, 1, NULL, NULL);
    assert(err == XIAOTAI_ERR_NOT_FOUND);
    test_idf_gpio_pull();
    test_idf_gpio_watch_unwatch_guards();
    test_idf_pwm_gpio_reserve();
    test_idf_backlight_shutdown();
    test_idf_kv_ro();
    atomic_store(&s_mock_stop, true);
    if (s_irq_thread_started) {
        assert(pthread_join(s_irq_thread, NULL) == 0);
        vQueueDelete(&s_mock_queue);
    }
    pthread_mutex_destroy(&s_gpio.isr_lock);
    puts("port_gpio_kvro_idf: ok");
    return 0;
}
