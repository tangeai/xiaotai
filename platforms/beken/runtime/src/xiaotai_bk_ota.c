#include "xiaotai_bk_ota.h"
#include "xiaotai_build_identity.h"
#include "xiaotai_ota_offer.h"
#include "xiaotai_log.h"
#include "xiaotai_ui.h"
#include <components/system.h>
#include <components/webclient.h>
#include <driver/flash.h>
#include <driver/flash_partition.h>
#include <os/mem.h>
#include <os/os.h>
#include <psa/crypto.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <easyflash.h>

#define TAG "bk_ota"
#define SECTOR_BYTES 4096U
#define HEADER_BYTES 96U
#define NOTICE_MS 1500U

enum ota_phase { IDLE, CHECKING, DOWNLOAD, VERIFIED, NOTICE, INSTALL, CANCEL };
static atomic_int phase;
static atomic_bool available;
static _Atomic(const char *) last = "idle";
static uint32_t notice_since;

bool xiaotai_bk_ota_service(bool idle, bool queue_empty)
{
    atomic_store(&available, idle);
    int state = atomic_load(&phase);
    if (!idle) {
        while ((state == DOWNLOAD || state == VERIFIED || state == NOTICE) &&
               !atomic_compare_exchange_weak(&phase, &state, CANCEL)) {}
    } else if (queue_empty && state == VERIFIED &&
               atomic_compare_exchange_strong(&phase, &state, NOTICE)) {
        notice_since = rtos_get_time();
        xiaotai_ui_show_status("Firmware update: restarting...");
    } else if (queue_empty && state == NOTICE && rtos_get_time() - notice_since >= NOTICE_MS) {
        atomic_compare_exchange_strong(&phase, &state, INSTALL);
    }
    return atomic_load(&phase) == INSTALL;
}

const char *xiaotai_bk_ota_status(void)
{
    switch (atomic_load(&phase)) {
    case DOWNLOAD: return "downloading";
    case VERIFIED: case NOTICE: return "verified";
    case INSTALL: return "installing";
    default: return atomic_load(&last);
    }
}

static uint32_t read_u32(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool valid_header(const uint8_t *header, uint32_t size)
{
    uint32_t unpacked = read_u32(header + 84);
    return header[4] == 2 && header[5] == 1 && unpacked && unpacked <= 3840U * 1024U &&
           !memcmp(header, "RBL", 4) && !memcmp(header + 12, "app", 4) &&
           read_u32(header + 88) == size - HEADER_BYTES &&
           read_u32(header + 92) == ef_calc_crc32(0, header, 92);
}

static bool read_block(struct webclient_session *http, uint8_t *buf, size_t size)
{
    size_t pos = 0;
    while (pos < size && atomic_load(&phase) == DOWNLOAD) {
        int n = webclient_read(http, buf + pos, size - pos);
        if (n <= 0 || (size_t)n > size - pos) return false;
        pos += n;
    }
    return pos == size && atomic_load(&phase) == DOWNLOAD;
}

static bool stage(const bk_logic_partition_t *part, const xiaotai_ota_offer_t *offer,
                  uint8_t header[HEADER_BYTES], uint8_t *buf)
{
    struct webclient_session *http = webclient_session_create(2048);
    if (!http) return false;
    psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
    bool ok = false;
    webclient_set_timeout(http, 3000);
    if (webclient_get(http, offer->url) != 200) goto done;
    int length = webclient_content_length_get(http);
    if ((length >= 0 && (uint32_t)length != offer->size) ||
        psa_crypto_init() != PSA_SUCCESS ||
        psa_hash_setup(&hash, PSA_ALG_SHA_256) != PSA_SUCCESS) goto done;
    unsigned next = 10;
    for (uint32_t pos = 0; pos < offer->size;) {
        size_t n = offer->size - pos;
        if (n > SECTOR_BYTES) n = SECTOR_BYTES;
        if (!read_block(http, buf, n)) goto done;
        size_t skip = 0;
        if (!pos) {
            if (!valid_header(buf, offer->size)) goto done;
            memcpy(header, buf, HEADER_BYTES);
            skip = HEADER_BYTES;
        }
        uint32_t address = part->partition_start_addr + pos;
        if (bk_flash_erase_sector(address) != BK_OK ||
            bk_flash_write_bytes(address + skip, buf + skip, n - skip) != BK_OK ||
            bk_flash_read_bytes(address, buf, n) != BK_OK) goto done;
        if (!pos) {
            for (unsigned i = 0; i < HEADER_BYTES; ++i)
                if (buf[i] != 0xff) goto done;
            memcpy(buf, header, HEADER_BYTES);
        }
        if (psa_hash_update(&hash, buf, n) != PSA_SUCCESS) goto done;
        pos += n;
        while ((uint64_t)pos * 100 >= (uint64_t)offer->size * next) {
            BK_LOGI(TAG, "OTA download %u%%\n", next);
            next += 10;
        }
    }
    uint8_t digest[32];
    size_t digest_len = 0;
    ok = webclient_read(http, buf, 1) == 0 &&
         psa_hash_finish(&hash, digest, sizeof(digest), &digest_len) == PSA_SUCCESS &&
         digest_len == sizeof(digest) && !memcmp(digest, offer->digest, sizeof(digest));
done:
    psa_hash_abort(&hash);
    webclient_close(http);
    return ok;
}

void xiaotai_bk_ota_offer(const char *response)
{
    const bk_logic_partition_t *part = bk_flash_partition_get_info(BK_PARTITION_OTA);
    if (!part || part->partition_start_addr != 0x59c000 || part->partition_length != 2424 * 1024)
        return;
    int state = IDLE;
    if (!atomic_compare_exchange_strong(&phase, &state, CHECKING)) return;

    xiaotai_ota_offer_t offer;
    int found = xiaotai_ota_parse_offer(response, XIAOTAI_FIRMWARE_VERSION,
                                        strtoul(XIAOTAI_BUILD_ID, NULL, 10),
                                        part->partition_length, &offer);
    BK_LOGI(TAG, "OTA check result=%d\n", found);
    if (found != 1 || offer.size <= HEADER_BYTES || !atomic_load(&available)) {
        atomic_store(&last, found == 0 ? "up_to_date" :
                     found != 1 || offer.size <= HEADER_BYTES ? "invalid_offer" : "busy");
        atomic_store(&phase, IDLE);
        return;
    }
    atomic_store(&phase, DOWNLOAD);
    BK_LOGI(TAG, "OTA downloading build=%u size=%u\n", (unsigned)offer.build, (unsigned)offer.size);
    uint8_t header[HEADER_BYTES];
    uint8_t *buf = psram_malloc(SECTOR_BYTES);
    bool ok = atomic_load(&available) && buf && stage(part, &offer, header, buf);
    if (buf) psram_free(buf);
    state = DOWNLOAD;
    if (ok && atomic_compare_exchange_strong(&phase, &state, VERIFIED)) {
        BK_LOGI(TAG, "OTA flash payload verified; waiting for idle installation\n");
        while ((state = atomic_load(&phase)) == VERIFIED || state == NOTICE)
            rtos_delay_milliseconds(25);
        if (state == INSTALL) {
            uint8_t check[HEADER_BYTES];
            uint32_t addr = part->partition_start_addr;
            /* Publish the RBL magic only after the rest of the header is durable. */
            if (bk_flash_write_bytes(addr + 4, header + 4, HEADER_BYTES - 4) == BK_OK &&
                bk_flash_read_bytes(addr + 4, check + 4, HEADER_BYTES - 4) == BK_OK &&
                !memcmp(header + 4, check + 4, HEADER_BYTES - 4) &&
                bk_flash_write_bytes(addr, header, 4) == BK_OK &&
                bk_flash_read_bytes(addr, check, HEADER_BYTES) == BK_OK &&
                !memcmp(check, header, HEADER_BYTES)) {
                BK_LOGI(TAG, "OTA installing via bootloader\n");
                bk_reboot();
            }
        }
    }
    const char *result = atomic_load(&phase) == CANCEL ? "interrupted" : "failed";
    atomic_store(&last, result);
    BK_LOGW(TAG, "OTA %s\n", result);
    atomic_store(&phase, IDLE);
}
