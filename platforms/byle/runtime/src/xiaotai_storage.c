#include "xiaotai_storage.h"

#include "byle_compat.h"

#include <stdint.h>
#include <string.h>

#include "xiaotai_audio_policy.h"

#define XIAOTAI_RECORD_MAGIC 0x5849414FU
#define XIAOTAI_RECORD_VERSION 1U
/* syscfg VM item ids in the user range (1..49). */
#define XIAOTAI_VM_WIFI 41
#define XIAOTAI_VM_DEVICE 42
#define XIAOTAI_VM_SETTINGS 43
#define XIAOTAI_VM_ENDPOINT 44

static uint32_t xt_crc32(uint32_t crc, const void *data, size_t size)
{
    const uint8_t *p = (const uint8_t *)data;
    crc = ~crc;
    while (size-- > 0U) {
        crc ^= *p++;
        for (unsigned bit = 0; bit < 8U; ++bit) {
            crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U)));
        }
    }
    return ~crc;
}

static int xt_vm_read(uint16_t id, void *buffer, size_t capacity, size_t *saved)
{
    int rc = syscfg_read(id, buffer, (uint16_t)capacity);
    if (rc < 0) {
        *saved = 0;
        return 0;
    }
    *saved = (size_t)rc;
    return rc;
}

static int xt_vm_write(uint16_t id, const void *buffer, size_t size)
{
    int rc = syscfg_write(id, (void *)buffer, (uint16_t)size);
    return rc == (int)size ? 0 : -1;
}

static int xt_vm_delete(uint16_t id)
{
    uint8_t marker = 0;
    return xt_vm_write(id, &marker, sizeof(marker));
}

static bool endpoint_valid(const char *url)
{
    if (url == NULL) return false;
    const char *host = NULL;
    if (strncmp(url, "http://", 7) == 0) host = url + 7;
    else if (strncmp(url, "https://", 8) == 0) host = url + 8;
    else return false;
    size_t length = 0;
    while (length < XIAOTAI_ENDPOINT_MAX && url[length] != '\0') ++length;
    if (length >= XIAOTAI_ENDPOINT_MAX - sizeof("/services") || *host == '\0') return false;
    const char *p = host;
    while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
           (*p >= '0' && *p <= '9') || *p == '.' || *p == '-') ++p;
    if (p == host) return false;
    if (*p == ':') {
        unsigned port = 0;
        if (*++p < '0' || *p > '9') return false;
        while (*p >= '0' && *p <= '9') {
            port = port * 10U + (unsigned)(*p++ - '0');
            if (port > 65535U) return false;
        }
        if (port == 0U) return false;
    }
    if (*p == '/') {
        for (; *p != '\0'; ++p) {
            unsigned char c = (unsigned char)*p;
            if (c <= 0x20 || c >= 0x7f || c == '?' || c == '#' || c == '\\') return false;
        }
    }
    return *p == '\0';
}

bool xiaotai_storage_format_discovery_url(const char *base, char *output, size_t capacity)
{
    if (base == NULL || output == NULL || capacity == 0) return false;
    size_t length = strlen(base);
    while (length > 0 && base[length - 1] == '/') --length;
    static const char suffix[] = "/services";
    if (length == 0 || length + sizeof(suffix) > capacity) return false;
    memcpy(output, base, length);
    memcpy(output + length, suffix, sizeof(suffix));
    return true;
}

/* syscfg writes are serialized by the SDK. Keep the reset gate in a critical
 * section so a late save cannot repopulate user data after a factory reset. */
static volatile bool s_storage_reset_pending;
static volatile unsigned s_storage_writers;

static bool storage_write_begin(void)
{
    bool allowed;
    CPU_CRITICAL_ENTER();
    allowed = !s_storage_reset_pending;
    if (allowed) ++s_storage_writers;
    CPU_CRITICAL_EXIT();
    return allowed;
}

static int storage_write_blob(uint16_t id, const void *value, size_t size)
{
    if (!storage_write_begin()) return BK_FAIL;
    int rc = xt_vm_write(id, value, size);
    CPU_CRITICAL_ENTER();
    --s_storage_writers;
    CPU_CRITICAL_EXIT();
    return rc == 0 ? BK_OK : BK_FAIL;
}

static int storage_delete(uint16_t id)
{
    if (!storage_write_begin()) return BK_FAIL;
    int rc = xt_vm_delete(id);
    CPU_CRITICAL_ENTER();
    --s_storage_writers;
    CPU_CRITICAL_EXIT();
    return rc == 0 ? BK_OK : BK_FAIL;
}

int xiaotai_storage_reset_user_data(void)
{
    CPU_CRITICAL_ENTER();
    if (s_storage_reset_pending || s_storage_writers != 0U) {
        CPU_CRITICAL_EXIT();
        return BK_FAIL;
    }
    s_storage_reset_pending = true;
    CPU_CRITICAL_EXIT();
    const uint16_t ids[] = {XIAOTAI_VM_DEVICE, XIAOTAI_VM_WIFI,
                            XIAOTAI_VM_SETTINGS, XIAOTAI_VM_ENDPOINT};
    int result = BK_OK;
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) {
        if (xt_vm_delete(ids[i]) != 0) result = BK_FAIL;
    }
    /* Success retains the gate until reboot; late saves cannot repopulate it. */
    if (result != BK_OK) s_storage_reset_pending = false;
    return result;
}

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t payload_size;
    uint32_t payload_crc;
} xiaotai_record_header_t;

typedef struct {
    xiaotai_record_header_t header;
    xiaotai_wifi_credentials_t payload;
} xiaotai_wifi_record_t;

typedef struct {
    xiaotai_record_header_t header;
    xiaotai_device_credentials_t payload;
} xiaotai_device_record_t;

typedef struct {
    xiaotai_record_header_t header;
    xiaotai_product_settings_t payload;
} xiaotai_settings_record_t;

typedef struct {
    uint8_t volume;
    bool speaker_muted;
    bool microphone_muted;
    uint8_t screen_timeout_index;
    uint8_t home_face;
} xiaotai_product_settings_v1_t;

static bool terminated(const char *text, size_t capacity)
{
    return text != NULL && memchr(text, '\0', capacity) != NULL;
}

bool xiaotai_wifi_credentials_valid(const xiaotai_wifi_credentials_t *value)
{
    if (value == NULL ||
        !terminated(value->ssid, sizeof(value->ssid)) ||
        !terminated(value->password, sizeof(value->password))) {
        return false;
    }
    size_t ssid_length = strlen(value->ssid);
    size_t password_length = strlen(value->password);
    return ssid_length >= 1U && ssid_length <= XIAOTAI_WIFI_SSID_MAX &&
           (password_length == 0U ||
            (password_length >= 8U &&
             password_length <= XIAOTAI_WIFI_PASSWORD_MAX));
}

static bool device_credentials_valid(const xiaotai_device_credentials_t *value)
{
    return value != NULL &&
           terminated(value->device_id, sizeof(value->device_id)) &&
           terminated(value->device_secret, sizeof(value->device_secret)) &&
           terminated(value->client_id, sizeof(value->client_id)) &&
           value->device_id[0] != '\0' && value->device_secret[0] != '\0';
}

static void make_header(xiaotai_record_header_t *header,
                        const void *payload,
                        size_t payload_size)
{
    header->magic = XIAOTAI_RECORD_MAGIC;
    header->version = XIAOTAI_RECORD_VERSION;
    header->payload_size = (uint16_t)payload_size;
    header->payload_crc = xt_crc32(0, payload, payload_size);
}

static bool header_valid(const xiaotai_record_header_t *header,
                         const void *payload,
                         size_t payload_size)
{
    return header->magic == XIAOTAI_RECORD_MAGIC &&
           header->version == XIAOTAI_RECORD_VERSION &&
           header->payload_size == payload_size &&
           header->payload_crc == xt_crc32(0, payload, payload_size);
}

int xiaotai_storage_load_wifi(xiaotai_wifi_credentials_t *out)
{
    if (out == NULL) return BK_ERR_PARAM;
    xiaotai_wifi_record_t record = {0};
    size_t saved = 0;
    size_t read = xt_vm_read(XIAOTAI_VM_WIFI, &record, sizeof(record), &saved);
    if (read != sizeof(record) || saved != sizeof(record) ||
        !header_valid(&record.header, &record.payload, sizeof(record.payload)) ||
        !xiaotai_wifi_credentials_valid(&record.payload)) {
        memset(out, 0, sizeof(*out));
        return BK_FAIL;
    }
    *out = record.payload;
    return BK_OK;
}

int xiaotai_storage_save_wifi(const xiaotai_wifi_credentials_t *value)
{
    if (!xiaotai_wifi_credentials_valid(value)) return BK_ERR_PARAM;
    xiaotai_wifi_record_t record = {0};
    record.payload = *value;
    make_header(&record.header, &record.payload, sizeof(record.payload));
    return storage_write_blob(XIAOTAI_VM_WIFI, &record, sizeof(record));
}

int xiaotai_storage_clear_wifi(void)
{
    return storage_delete(XIAOTAI_VM_WIFI);
}

int xiaotai_storage_load_device(xiaotai_device_credentials_t *out)
{
    if (out == NULL) return BK_ERR_PARAM;
    xiaotai_device_record_t record = {0};
    size_t saved = 0;
    size_t read = xt_vm_read(XIAOTAI_VM_DEVICE, &record, sizeof(record), &saved);
    if (read != sizeof(record) || saved != sizeof(record) ||
        !header_valid(&record.header, &record.payload, sizeof(record.payload)) ||
        !device_credentials_valid(&record.payload)) {
        memset(out, 0, sizeof(*out));
        return BK_FAIL;
    }
    *out = record.payload;
    return BK_OK;
}

int xiaotai_storage_save_device(const xiaotai_device_credentials_t *value)
{
    if (!device_credentials_valid(value)) return BK_ERR_PARAM;
    xiaotai_device_record_t record = {0};
    record.payload = *value;
    make_header(&record.header, &record.payload, sizeof(record.payload));
    return storage_write_blob(XIAOTAI_VM_DEVICE, &record, sizeof(record));
}

int xiaotai_storage_clear_device(void)
{
    return storage_delete(XIAOTAI_VM_DEVICE);
}

bool xiaotai_storage_device_cleared(void)
{
    /* Allow room for an old full record if the backend ignored the write. */
    uint8_t data[sizeof(xiaotai_device_record_t)];
    data[0] = 0xff;
    int n = syscfg_read(XIAOTAI_VM_DEVICE, data, sizeof(data));
    return n == 1 && data[0] == 0;
}

int xiaotai_storage_load_endpoint(char *output, size_t capacity)
{
    if (output == NULL || capacity < XIAOTAI_ENDPOINT_MAX) return BK_ERR_PARAM;
    output[0] = '\0';
    size_t saved = 0;
    size_t read = xt_vm_read(XIAOTAI_VM_ENDPOINT, output, XIAOTAI_ENDPOINT_MAX, &saved);
    if (read == 0 || saved != read || read >= XIAOTAI_ENDPOINT_MAX ||
        output[read - 1] != '\0' || !endpoint_valid(output)) {
        output[0] = '\0';
        return BK_FAIL;
    }
    return BK_OK;
}

int xiaotai_storage_save_endpoint(const char *url)
{
    if (!endpoint_valid(url)) return BK_ERR_PARAM;
    return storage_write_blob(XIAOTAI_VM_ENDPOINT, url, strlen(url) + 1U);
}

int xiaotai_storage_clear_endpoint(void)
{
    return storage_delete(XIAOTAI_VM_ENDPOINT);
}

void xiaotai_product_settings_default(xiaotai_product_settings_t *out)
{
    if (out == NULL) return;
    *out = (xiaotai_product_settings_t){
        .volume = 7,
        .screen_timeout_index = 1, /* 5 minutes */
        .microphone_sensitivity = XIAOTAI_MIC_SENSITIVITY_DEFAULT,
    };
}

static bool settings_valid(const xiaotai_product_settings_t *value)
{
    return value != NULL && value->volume <= 10U &&
           value->screen_timeout_index <= 4U && value->home_face <= 2U &&
           value->microphone_sensitivity >= XIAOTAI_MIC_SENSITIVITY_MIN &&
           value->microphone_sensitivity <= XIAOTAI_MIC_SENSITIVITY_MAX &&
           value->expression_index < 21U;
}

int xiaotai_storage_load_settings(xiaotai_product_settings_t *out)
{
    if (out == NULL) return BK_ERR_PARAM;
    xiaotai_settings_record_t record = {0};
    size_t saved = 0;
    size_t read = xt_vm_read(XIAOTAI_VM_SETTINGS, &record, sizeof(record), &saved);
    /* v1 had five bytes, v2 added sensitivity. Their padded record sizes
     * equal v3; use payload_size and CRC, never reinterpret padding as fields. */
    size_t legacy_size = record.header.payload_size;
    if (read >= sizeof(record.header) + legacy_size &&
        saved == sizeof(record) &&
        record.header.magic == XIAOTAI_RECORD_MAGIC &&
        record.header.version == XIAOTAI_RECORD_VERSION &&
        (legacy_size == sizeof(xiaotai_product_settings_v1_t) || legacy_size == 6U) &&
        record.header.payload_crc == xt_crc32(0, &record.payload, legacy_size)) {
        xiaotai_product_settings_default(out);
        memcpy(out, &record.payload, legacy_size);
        if (settings_valid(out)) return BK_OK;
        xiaotai_product_settings_default(out);
        return BK_FAIL;
    }
    if (read != sizeof(record) || saved != sizeof(record) ||
        !header_valid(&record.header, &record.payload, sizeof(record.payload)) ||
        !settings_valid(&record.payload)) {
        xiaotai_product_settings_default(out);
        return BK_FAIL;
    }
    *out = record.payload;
    return BK_OK;
}

int xiaotai_storage_save_settings(const xiaotai_product_settings_t *value)
{
    if (!settings_valid(value)) return BK_ERR_PARAM;
    xiaotai_settings_record_t record = {0};
    record.payload = *value;
    make_header(&record.header, &record.payload, sizeof(record.payload));
    return storage_write_blob(XIAOTAI_VM_SETTINGS, &record, sizeof(record));
}
