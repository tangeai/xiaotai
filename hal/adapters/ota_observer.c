// SPDX-License-Identifier: MIT
#include "ota_writer_internal.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/port/ota.h"
#include <string.h>

extern const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);

/* Only the booting target can promote a prepared note to SEEN.
 * An abandoned pre-stage write plus an old rejected slot proves nothing. */
static const char space[] = "ota";
static const char key[] = "handoff_v1";
enum { PREPARED = 1, SEEN = 2, STORE_MS = 500 };
typedef struct {
    uint32_t state, source, target;
    xiaotai_ota_release_t release;
} note_t;
_Static_assert(sizeof(note_t) == 40, "handoff marker layout");

/* A valid slot is not by itself proof that this boot confirmed a trial. */
static note_t witnessed;
static xiaotai_ota_boot_result_t latched;

static bool patch_number(const xiaotai_ota_release_t *r, uint32_t *out)
{
    if (!r || !r->build_number || strncmp(r->version, "3.0.", 4) ||
        !r->version[4] || (r->version[4] == '0' && r->version[5])) return false;
    uint32_t patch = 0;
    for (size_t i = 4; i < sizeof r->version; ++i) {
        if (!r->version[i]) {
            *out = patch;
            return true;
        }
        unsigned d = (unsigned)(r->version[i] - '0');
        if (d > 9 || patch > (UINT32_MAX - d) / 10U) return false;
        patch = patch * 10U + d;
    }
    return false;
}

static xiaotai_err_t sample(xiaotai_ota_observation_t *out)
{
    const xiaotai_chip_cap_t *api = xiaotai_chip_query(XIAOTAI_CHIP_DISCOVERY);
    if (!api || api->struct_size < sizeof *api || api->id != XIAOTAI_CHIP_DISCOVERY ||
        api->major != XIAOTAI_CHIP_API_VERSION_MAJOR) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_OTA);
    if (!cap || cap->struct_size < sizeof *cap || cap->id != XIAOTAI_CHIP_OTA ||
        cap->major != XIAOTAI_OTA_API_VERSION_MAJOR || cap->minor < 2 ||
        !(cap->features & XIAOTAI_OTA_OBSERVE) || !cap->ops ||
        cap->ops_size < sizeof(xiaotai_ota_observe_ops_t)) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_ota_observe_ops_t *ops = cap->ops;
    if (!ops->observe) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_err_t err = ops->observe(out);
    if (err) return err;
    if (!out->running_id || !out->other_id || out->running_id == out->other_id ||
        out->selected_id != out->running_id) return XIAOTAI_ERR_INVALID_STATE;
    return XIAOTAI_OK;
}

static xiaotai_err_t load(note_t *note)
{
    size_t bytes = sizeof *note;
    const xiaotai_err_t err = xiaotai_kv_get_blob_strict(space, key, note, &bytes, STORE_MS);
    if (err) return err;
    if (bytes != sizeof *note) return XIAOTAI_ERR_INVALID_SIZE;
    return XIAOTAI_OK;
}

static xiaotai_err_t save(const note_t *note)
{
    const xiaotai_kv_op_t op = {.kind = XIAOTAI_KV_OP_SET, .key = key, .data = note, .size = sizeof *note};
    const xiaotai_err_t err = xiaotai_kv_commit(space, &op, 1, STORE_MS);
    if (err && err != XIAOTAI_ERR_TIMEOUT) return err;
    note_t actual;
    const xiaotai_err_t read = load(&actual);
    if (read || memcmp(&actual, note, sizeof actual)) return err ? err : XIAOTAI_FAIL;
    return XIAOTAI_OK;
}

static xiaotai_err_t record(xiaotai_ota_txn_t *txn, const xiaotai_ota_release_t *candidate)
{
    uint32_t patch;
    if (!txn || !patch_number(candidate, &patch)) return XIAOTAI_ERR_INVALID_ARG;
    if (!ota_writer_claim_note(txn)) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_ota_observation_t slots = {0};
    const xiaotai_err_t err = sample(&slots);
    if (err) return err;
    note_t note = {.state = PREPARED, .source = slots.running_id, .target = slots.other_id};
    note.release.build_number = candidate->build_number;
    memcpy(note.release.version, candidate->version, strlen(candidate->version) + 1);
    return save(&note);
}

static xiaotai_ota_boot_result_t consume(xiaotai_ota_boot_result_t result)
{
    const xiaotai_err_t err = xiaotai_kv_erase(space, key, STORE_MS);
    note_t unused;
    if ((err && err != XIAOTAI_ERR_TIMEOUT) || load(&unused) != XIAOTAI_ERR_NOT_FOUND)
        return XIAOTAI_OTA_BOOT_UNKNOWN;
    latched = result;
    return result;
}

static xiaotai_ota_boot_result_t read_boot(const xiaotai_ota_release_t *running)
{
    uint32_t current, target;
    if (!patch_number(running, &current)) return XIAOTAI_OTA_BOOT_UNKNOWN;
    if (latched) return latched;
    xiaotai_ota_observation_t slots = {0};
    const xiaotai_err_t err = sample(&slots);
    if (err == XIAOTAI_ERR_NOT_SUPPORTED) return XIAOTAI_OTA_BOOT_UNSUPPORTED;
    if (err || !slots.running_state || slots.running_state > XIAOTAI_OTA_RAW_ABORTED)
        return XIAOTAI_OTA_BOOT_UNKNOWN;
    const bool trial = slots.running_state == XIAOTAI_OTA_RAW_PENDING_VERIFY;
    const bool stable = slots.running_state == XIAOTAI_OTA_RAW_VALID ||
                        slots.running_state == XIAOTAI_OTA_RAW_NO_ENTRY ||
                        slots.running_state == XIAOTAI_OTA_RAW_UNDEFINED;
    if (!trial && !stable) return XIAOTAI_OTA_BOOT_UNKNOWN;

    note_t note;
    const xiaotai_err_t status = load(&note);
    if (status == XIAOTAI_ERR_NOT_FOUND)
        return trial ? XIAOTAI_OTA_BOOT_TRIAL_PENDING : XIAOTAI_OTA_BOOT_NORMAL;
    if (status || !patch_number(&note.release, &target) ||
        !slots.other_state || slots.other_state > XIAOTAI_OTA_RAW_ABORTED)
        return trial ? XIAOTAI_OTA_BOOT_TRIAL_PENDING : XIAOTAI_OTA_BOOT_UNKNOWN;

    const bool candidate = slots.running_id == note.target && slots.other_id == note.source &&
                           current == target && running->build_number == note.release.build_number;
    if (trial) {
        if (candidate && note.state == PREPARED) {
            note.state = SEEN;
            if (!save(&note)) witnessed = note;
        }
        return XIAOTAI_OTA_BOOT_TRIAL_PENDING;
    }
    if (note.state != SEEN) return XIAOTAI_OTA_BOOT_UNKNOWN;
    if (candidate && slots.running_state == XIAOTAI_OTA_RAW_VALID &&
        !memcmp(&note, &witnessed, sizeof note))
        return consume(XIAOTAI_OTA_BOOT_TRIAL_CONFIRMED);
    const bool newer = target > current ||
                       (target == current && note.release.build_number > running->build_number);
    if (newer && slots.running_id == note.source && slots.other_id == note.target &&
        (slots.other_state == XIAOTAI_OTA_RAW_ABORTED || slots.other_state == XIAOTAI_OTA_RAW_INVALID))
        return consume(XIAOTAI_OTA_BOOT_ROLLED_BACK);
    return XIAOTAI_OTA_BOOT_UNKNOWN;
}

const xiaotai_ota_observer_t *xiaotai_hal_ota_observer(void)
{
    static const xiaotai_ota_observer_t observer = {.read = read_boot, .record = record};
    return &observer;
}
