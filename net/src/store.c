// SPDX-License-Identifier: MIT
#include <string.h>
#include "store.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/port/log.h"

typedef struct {
    uint8_t version;
    xiaotai_net_credentials_t credentials;
} credentials_record_t;

/* The record 2.x keeps since v1.2.0 in "wifi_cfg" instead of the two strings:
 * uint32 version = 1 (little endian), the same credentials, two bytes of
 * padding. Only ever imported, never written. */
typedef struct {
    uint8_t version[4];
    xiaotai_net_credentials_t credentials;
    uint8_t padding[2];
} credentials_2x_t;

_Static_assert(sizeof(credentials_2x_t) == 104, "2.x credential layout");
_Static_assert(sizeof(xiaotai_net_credentials_t) == 98, "plain credential layout");
_Static_assert(sizeof(credentials_record_t) == 99, "versioned credential layout");

static bool plain(void) { return net_state->config.layout == XIAOTAI_NET_STORE_PLAIN; }
static const char *space(void) { return net_state->config.space; }
static const char *boot_key(void) { return plain() ? "wifi_provision" : "provision"; }
static const char *suppress_import_key(void) { return "no_import"; }

static void report_store_failure(const char *operation, xiaotai_err_t result)
{
    xiaotai_net_diag_t *diag = net_diag_edit();
    if (diag->store_failures != UINT32_MAX) ++diag->store_failures;
    net_diag_done();
    XIAOTAI_LOGW("net", "credentials %s failed (error=0x%x)", operation, (unsigned)result);
}

static bool valid(const xiaotai_net_credentials_t *credentials, bool allow_short)
{
    if (!credentials || !credentials->ssid[0] ||
        !memchr(credentials->ssid, '\0', sizeof(credentials->ssid))) return false;
    const char *end = memchr(credentials->password, '\0', sizeof(credentials->password));
    return end && (allow_short || end == credentials->password || end - credentials->password >= 8);
}

bool xiaotai_net_credentials_valid(const xiaotai_net_credentials_t *credentials)
{
    return valid(credentials, false);
}

bool net_credentials_valid_for(const xiaotai_net_credentials_t *credentials, uint32_t method)
{
    const bool allow_short = net_state && net_state->config.serial_short_passwords &&
                             (method == 0 || method == XIAOTAI_PROVISION_SERIAL);
    return valid(credentials, allow_short);
}

static void copy_canonical(xiaotai_net_credentials_t *to, const xiaotai_net_credentials_t *from)
{
    memset(to, 0, sizeof(*to));
    memcpy(to->ssid, from->ssid, strlen(from->ssid));
    memcpy(to->password, from->password, strlen(from->password));
}

static xiaotai_err_t load_2x(const char *ns, xiaotai_net_credentials_t *credentials)
{
    static const uint8_t version[4] = {1};
    credentials_2x_t record = {.version = {0}};
    size_t size = sizeof(record);
    xiaotai_err_t result = xiaotai_kv_get_blob_strict(ns, "credentials_v1", &record, &size, XIAOTAI_KV_WAIT_MAX_MS);
    if (result == XIAOTAI_OK) {
        if (size != sizeof(record)) result = XIAOTAI_ERR_INVALID_SIZE;
        else if (memcmp(record.version, version, sizeof(version))) result = XIAOTAI_FAIL;
        else *credentials = record.credentials;
    }
    net_store_wipe(&record, sizeof(record));
    return result;
}

static xiaotai_err_t load_plain(const char *ns, xiaotai_net_credentials_t *credentials)
{
    size_t size = sizeof(*credentials);
    const xiaotai_err_t result = xiaotai_kv_get_blob_strict(ns, "wifi", credentials, &size, XIAOTAI_KV_WAIT_MAX_MS);
    return result == XIAOTAI_OK && size != sizeof(*credentials) ? XIAOTAI_ERR_INVALID_SIZE : result;
}

/* The minimum KV interface conflates missing and mistyped strings. A strict
 * blob probe distinguishes true absence without interpreting the value.
 * For present strings, a read bounded by the first terminator rejects any
 * trailing bytes not visible to the legacy join path. */
static xiaotai_err_t boot_text(const char *ns, const char *key, char *out, size_t capacity,
                               xiaotai_err_t *import_error)
{
    xiaotai_kv_read_stage_t stage;
    xiaotai_err_t err = xiaotai_kv_get_str_with_stage(ns, key, out, capacity, &stage, XIAOTAI_KV_WAIT_MAX_MS);
    if (err == XIAOTAI_ERR_NOT_FOUND && stage == XIAOTAI_KV_READ_STAGE_ENTRY) {
        size_t size = 1;
        err = xiaotai_kv_get_blob_strict(ns, key, out, &size, XIAOTAI_KV_WAIT_MAX_MS);
        out[0] = 0;
        if (err == XIAOTAI_OK || err == XIAOTAI_ERR_INVALID_SIZE) err = XIAOTAI_ERR_INVALID_ARG;
        if (!import_error) return err;
        if (err != XIAOTAI_ERR_NOT_FOUND) *import_error = err;
        return XIAOTAI_ERR_NOT_FOUND;
    }
    if (err) return err;
    const size_t span = strlen(out) + 1U;
    if (span == capacity) return XIAOTAI_OK;
    /* Strict checks must not change the original import or its join policy. */
    _Static_assert(XIAOTAI_NET_PASSWORD_MAX >= XIAOTAI_NET_SSID_MAX, "boot text capacity");
    char check[XIAOTAI_NET_PASSWORD_MAX + 1] = {0};
    err = xiaotai_kv_get_str(ns, key, import_error ? check : out, span, XIAOTAI_KV_WAIT_MAX_MS);
    if (import_error) {
        if (err || strlen(check) + 1U != span || memcmp(check, out, span)) *import_error = XIAOTAI_FAIL;
        net_store_wipe(check, sizeof(check));
        return XIAOTAI_OK;
    }
    if (err == XIAOTAI_ERR_INVALID_SIZE || err == XIAOTAI_ERR_NOT_FOUND) return XIAOTAI_FAIL;
    if (err) return err;
    return strlen(out) + 1U == span ? XIAOTAI_OK : XIAOTAI_FAIL;
}

/* The legacy join path treats missing or mistyped keys as absent. Keep that
 * fallback policy, but do not report a damaged pair as an empty store. */
static xiaotai_err_t boot_pair(const char *ns, xiaotai_net_credentials_t *c, xiaotai_err_t *error)
{
    const xiaotai_err_t ssid = boot_text(ns, "ssid", c->ssid, sizeof c->ssid, NULL);
    if (ssid == XIAOTAI_ERR_INVALID_ARG) {
        *error = ssid;
        return XIAOTAI_ERR_NOT_FOUND;
    }
    if (ssid != XIAOTAI_OK && ssid != XIAOTAI_ERR_NOT_FOUND) return ssid;
    const xiaotai_err_t password = boot_text(ns, "password", c->password, sizeof c->password, NULL);
    if (ssid == XIAOTAI_ERR_NOT_FOUND) {
        if (password != XIAOTAI_ERR_NOT_FOUND) *error = password == XIAOTAI_OK ? XIAOTAI_FAIL : password;
        return ssid;
    }
    if (password == XIAOTAI_ERR_INVALID_ARG) {
        *error = password;
        return XIAOTAI_ERR_NOT_FOUND;
    }
    if (password == XIAOTAI_ERR_NOT_FOUND) *error = XIAOTAI_FAIL;
    return password;
}

/* Reads only: from ns in the plain (raw) or the record layout; an import also
 * knows the record of 2.x, which like there wins over the older strings, and
 * last, in a namespace with none of these, the plain record. */
static xiaotai_err_t load_from(const char *ns, bool raw, bool import, xiaotai_net_credentials_t *credentials,
                               xiaotai_err_t *boot_error)
{
    if (!credentials) return XIAOTAI_ERR_INVALID_ARG;
    memset(credentials, 0, sizeof(*credentials));
    credentials_record_t record = {.version = 0};
    xiaotai_err_t result;
    if (raw) {
        result = load_plain(ns, &record.credentials);
    } else {
        size_t size = sizeof(record);
        result = xiaotai_kv_get_blob_strict(ns, "credentials", &record, &size, XIAOTAI_KV_WAIT_MAX_MS);
        if (result == XIAOTAI_OK) {
            if (size != sizeof(record)) result = XIAOTAI_ERR_INVALID_SIZE;
            else if (record.version != 1) result = XIAOTAI_FAIL;
        } else if (import && result == XIAOTAI_ERR_NOT_FOUND) {
            result = load_2x(ns, &record.credentials);
        }
    }
    if (import && result == XIAOTAI_ERR_NOT_FOUND) {
        xiaotai_net_credentials_t *c = &record.credentials;
        result = boot_text(ns, "ssid", c->ssid, sizeof c->ssid, boot_error);
        if (result == XIAOTAI_OK || result == XIAOTAI_ERR_NOT_FOUND) {
            const bool no_ssid = result == XIAOTAI_ERR_NOT_FOUND;
            result = boot_text(ns, "password", c->password, sizeof c->password, boot_error);
            if (no_ssid && result == XIAOTAI_ERR_NOT_FOUND) {
                raw = true;
                result = load_plain(ns, c);
            } else if (no_ssid || result == XIAOTAI_ERR_NOT_FOUND) {
                *boot_error = XIAOTAI_FAIL;
            }
        }
    } else if (!raw && result == XIAOTAI_ERR_NOT_FOUND && boot_error) {
        result = boot_pair(ns, &record.credentials, boot_error);
    } else if (!raw && result == XIAOTAI_ERR_NOT_FOUND) {
        result = xiaotai_kv_get_str(ns, "ssid", record.credentials.ssid,
                                    sizeof(record.credentials.ssid), XIAOTAI_KV_WAIT_MAX_MS);
        if (result == XIAOTAI_OK) {
            result = xiaotai_kv_get_str(ns, "password", record.credentials.password,
                                        sizeof(record.credentials.password), XIAOTAI_KV_WAIT_MAX_MS);
        }
    }

    if (result == XIAOTAI_OK) {
        if (valid(&record.credentials, raw)) copy_canonical(credentials, &record.credentials);
        else result = XIAOTAI_FAIL;
    }
    net_store_wipe(&record, sizeof(record));
    return result;
}

xiaotai_err_t net_store_load(xiaotai_net_credentials_t *credentials)
{
    return load_from(space(), plain(), false, credentials, NULL);
}

xiaotai_err_t net_store_save(const xiaotai_net_credentials_t *credentials, bool confirm)
{
    const bool raw = plain();
    if (!valid(credentials, raw)) return XIAOTAI_ERR_INVALID_ARG;
    credentials_record_t record = {.version = 1};
    copy_canonical(&record.credentials, credentials);
    const xiaotai_kv_op_t ops[] = {
        {.kind = XIAOTAI_KV_OP_SET, .key = raw ? "wifi" : "credentials",
         .data = raw ? (const void *)&record.credentials : (const void *)&record,
         .size = raw ? sizeof(record.credentials) : sizeof(record)},
        {.kind = XIAOTAI_KV_OP_ERASE, .key = boot_key()},
        {.kind = XIAOTAI_KV_OP_ERASE, .key = suppress_import_key()},
    };
    xiaotai_err_t result = xiaotai_kv_commit(space(), ops, 3, XIAOTAI_KV_WAIT_MAX_MS);
    if (result == XIAOTAI_OK && confirm) {
        /* Verify the exact blob written, without legacy fallback or normalization.
         * An inconclusive read is not permission to erase the committed record. */
        credentials_record_t readback;
        size_t size = ops[0].size;
        result = xiaotai_kv_get_blob_strict(space(), ops[0].key, &readback, &size, XIAOTAI_KV_WAIT_MAX_MS);
        if (result == XIAOTAI_OK && (size != ops[0].size || memcmp(&readback, ops[0].data, size)))
            result = XIAOTAI_ERR_INVALID_RESPONSE;
        net_store_wipe(&readback, sizeof(readback));
    }
    net_store_wipe(&record, sizeof(record));
    net_saved_credentials_update(result == XIAOTAI_OK);
    return result;
}

xiaotai_err_t net_store_forget(void)
{
    /* Even an error can occur after erasing. Do not race it with a history write. */
    const bool raw = plain();
    if (!raw) net_history_suspend();
    xiaotai_err_t result = raw ? xiaotai_kv_erase(space(), "wifi", XIAOTAI_KV_WAIT_MAX_MS) :
                                 xiaotai_kv_erase_space(space(), XIAOTAI_KV_WAIT_MAX_MS);
    if (result == XIAOTAI_OK) {
        /* Persistently suppress auto-reimport of launcher/wifi_cfg across reboot
         * until a new network is explicitly saved via net_store_save(). */
        const uint8_t yes = 1;
        const xiaotai_kv_op_t op = {.kind = XIAOTAI_KV_OP_SET_U8, .key = suppress_import_key(), .data = &yes};
        result = xiaotai_kv_commit(space(), &op, 1, XIAOTAI_KV_WAIT_MAX_MS);
    }
    net_saved_credentials_update(false);
    return result;
}

static xiaotai_err_t import_suppressed(bool *suppressed)
{
    *suppressed = false;
    uint8_t marker = 0;
    const xiaotai_err_t result = xiaotai_kv_get_u8(space(), suppress_import_key(), &marker, XIAOTAI_KV_WAIT_MAX_MS);
    if (result == XIAOTAI_OK) *suppressed = marker == 1;
    return result == XIAOTAI_ERR_NOT_FOUND ? XIAOTAI_OK : result;
}

xiaotai_err_t net_store_boot_flag(bool *set)
{
    if (!set) return XIAOTAI_ERR_INVALID_ARG;
    *set = false;
    uint8_t marker = 0;
    const xiaotai_err_t result = xiaotai_kv_get_u8(space(), boot_key(), &marker, XIAOTAI_KV_WAIT_MAX_MS);
    if (result == XIAOTAI_OK) *set = marker == 1;
    return result == XIAOTAI_ERR_NOT_FOUND ? XIAOTAI_OK : result;
}

xiaotai_err_t net_store_request_boot(bool forget)
{
    const uint8_t yes = 1;
    xiaotai_kv_op_t ops[5] = {{.kind = XIAOTAI_KV_OP_SET_U8, .key = boot_key(), .data = &yes}};
    size_t count = 1;
    if (forget) {
        const bool raw = plain();
        ops[count++] = (xiaotai_kv_op_t){.kind = XIAOTAI_KV_OP_SET_U8, .key = suppress_import_key(), .data = &yes};
        ops[count++] = (xiaotai_kv_op_t){.kind = XIAOTAI_KV_OP_ERASE, .key = raw ? "wifi" : "credentials"};
        if (!raw) {
            ops[count++] = (xiaotai_kv_op_t){.kind = XIAOTAI_KV_OP_ERASE, .key = "ssid"};
            ops[count++] = (xiaotai_kv_op_t){.kind = XIAOTAI_KV_OP_ERASE, .key = "password"};
        }
    }
    /* The boot mark is applied first, so a partial erase cannot auto-join. */
    const xiaotai_err_t result = xiaotai_kv_commit(space(), ops, count, XIAOTAI_KV_WAIT_MAX_MS);
    if (forget) net_saved_credentials_update(false);
    return result;
}

xiaotai_err_t net_store_clear_boot(void)
{
    return xiaotai_kv_erase(space(), boot_key(), XIAOTAI_KV_WAIT_MAX_MS);
}

static xiaotai_err_t change_credentials(net_call_t *call)
{
    const bool forget = call->arg != 0;
    xiaotai_net_credentials_t credentials = {.ssid = {0}};
    if (!forget) memcpy(&credentials, call->data, sizeof(credentials));
    net_store_wipe(call->data, call->size);
    call->size = 0;

    xiaotai_err_t result = XIAOTAI_ERR_INVALID_STATE;
    if (net_state->driver_running) {
        xiaotai_net_provision_status_t provision;
        xiaotai_net_provision_status(&provision);
        if (!net_state->link.verifying && provision.state != XIAOTAI_NET_PROVISION_VERIFYING &&
            provision.state != XIAOTAI_NET_PROVISION_STORING &&
            provision.state != XIAOTAI_NET_PROVISION_STORE_FAILED) {
            result = net_gate_config_begin();
            if (result == XIAOTAI_OK) {
                result = forget ? net_store_forget() : net_store_save(&credentials, false);
                if (result == XIAOTAI_OK) {
                    copy_canonical(&net_state->credentials, &credentials);
                    net_state->has_credentials = !forget;
                    if (call->arg == 2) net_restart_required();
                } else report_store_failure(forget ? "erase" : "write", result);
                net_gate_config_end();
            }
        }
        net_store_wipe(&provision, sizeof(provision));
    }
    net_store_wipe(&credentials, sizeof(credentials));
    return result;
}

xiaotai_err_t xiaotai_net_set_credentials(const xiaotai_net_credentials_t *credentials)
{
    if (!net_credentials_valid_for(credentials, 0)) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_net_credentials_t canonical;
    copy_canonical(&canonical, credentials);
    const xiaotai_err_t result = net_call(change_credentials, 0, &canonical, sizeof(canonical),
                                           NULL, 0, NULL, XIAOTAI_KV_WAIT_MAX_MS);
    net_store_wipe(&canonical, sizeof(canonical));
    return result;
}

xiaotai_err_t xiaotai_net_forget_credentials(void)
{
    return net_call(change_credentials, 1, NULL, 0, NULL, 0, NULL, XIAOTAI_KV_WAIT_MAX_MS);
}

#if XIAOTAI_NET_CONSOLE_FORGET
xiaotai_err_t net_store_forget_restart(void)
{
    return net_call(change_credentials, 2, NULL, 0, NULL, 0, NULL, XIAOTAI_KV_WAIT_MAX_MS);
}
#endif

/* Nothing stored at init; the launcher's network is still to be looked at. */
static bool s_launcher_pending;

/* Nothing stored of our own: the network the launcher keeps, if the device has
 * one (xiaotai_network_t.launcher_network). Never saved as this application's
 * network, so a network chosen in the launcher later is followed and a network
 * provisioned here wins; once joined it is a known network like any other.
 * One that cannot be joined fails like a stored one, which opens provisioning;
 * a requested provisioning boot does not use it.
 *
 * Read once, when the driver first started: on the worker, whose stack is
 * internal RAM (the hook reads flash; init runs on the framework's owner,
 * whose stack may be PSRAM), and before the link and provisioning units look
 * at has_credentials (units run in NET_UNIT_LIST order).
 *
 * Then, when the launcher gave none, the configured import namespace: the
 * network earlier firmware kept, read under the same rules and never written
 * (xiaotai_net_config_t.import_space). */
static void launcher_credentials(void)
{
    if (!s_launcher_pending) return;
    s_launcher_pending = false;
    const xiaotai_network_t *part = net_state->part;
    const char *import = net_state->config.import_space;
    /* A runtime replacement cannot prove absence of a boot fallback. */
    if (!part || net_state->has_credentials) {
        net_boot_network_resolve(XIAOTAI_LIVE_BOOT_NET_ERROR);
        return;
    }
    if (!part->launcher_network && !import) {
        net_boot_network_resolve(XIAOTAI_LIVE_BOOT_NET_NONE);
        return;
    }
    bool provisioning_requested = false;
    bool suppressed = false;
    if (net_store_boot_flag(&provisioning_requested) != XIAOTAI_OK ||
        (!provisioning_requested && import_suppressed(&suppressed) != XIAOTAI_OK)) {
        net_boot_network_resolve(XIAOTAI_LIVE_BOOT_NET_ERROR);
        return;
    }
    if (provisioning_requested || suppressed) {
        net_boot_network_resolve(XIAOTAI_LIVE_BOOT_NET_NONE);
        return;
    }
    xiaotai_net_credentials_t credentials = {.ssid = {0}};
    xiaotai_err_t boot_error = XIAOTAI_OK;
    xiaotai_err_t result = XIAOTAI_ERR_NOT_FOUND;
    if (part->launcher_network) {
        result = part->launcher_network(part->self, credentials.ssid, sizeof(credentials.ssid),
                                        credentials.password, sizeof(credentials.password));
        if (result == XIAOTAI_OK && !valid(&credentials, false)) result = XIAOTAI_FAIL;
        if (result != XIAOTAI_ERR_NOT_FOUND && result != XIAOTAI_OK) {
            XIAOTAI_LOGW("net", "launcher network unusable (error=0x%x)", (unsigned)result);
            boot_error = result;
        }
    }
    xiaotai_live_boot_network_t source = XIAOTAI_LIVE_BOOT_NET_LAUNCHER;
    if (result != XIAOTAI_OK && import) {
        /* load_from validates by the read rule of the layout it found. */
        result = load_from(import, false, true, &credentials, &boot_error);
        if (result != XIAOTAI_ERR_NOT_FOUND && result != XIAOTAI_OK) {
            XIAOTAI_LOGW("net", "imported network unusable (error=0x%x)", (unsigned)result);
            boot_error = result;
        }
        source = XIAOTAI_LIVE_BOOT_NET_IMPORTED;
    }
    if (result == XIAOTAI_OK) {
        copy_canonical(&net_state->credentials, &credentials);
        net_state->has_credentials = true;
        net_saved_credentials_update(true);
        XIAOTAI_LOGI("net", "no network stored: using %s",
                     source == XIAOTAI_LIVE_BOOT_NET_LAUNCHER ? "the launcher's" : "the imported one (read only)");
    }
    net_store_wipe(&credentials, sizeof(credentials));
    if (boot_error != XIAOTAI_OK) source = XIAOTAI_LIVE_BOOT_NET_ERROR;
    else if (result == XIAOTAI_ERR_NOT_FOUND) source = XIAOTAI_LIVE_BOOT_NET_NONE;
    net_boot_network_resolve(source);
}

static xiaotai_err_t s_boot_result;

xiaotai_err_t net_store_boot_result(void) { return s_boot_result; }

static xiaotai_err_t initial_credentials(void)
{
    xiaotai_err_t boot_error = XIAOTAI_OK;
    const xiaotai_err_t result = load_from(space(), plain(), false, &net_state->credentials, &boot_error);
    s_boot_result = boot_error == XIAOTAI_OK ? result : boot_error;
    net_state->has_credentials = result == XIAOTAI_OK;
    s_launcher_pending = result == XIAOTAI_ERR_NOT_FOUND;
    net_saved_credentials_update(net_state->has_credentials);
    if (result != XIAOTAI_OK && result != XIAOTAI_ERR_NOT_FOUND) report_store_failure("read", result);
    /* Unusable stored credentials leave provisioning available. */
    return XIAOTAI_OK;
}

static void reset(void) { s_launcher_pending = false; }

const net_unit_t net_store_unit = {.name = "store", .init = initial_credentials,
    .driver_started = launcher_credentials, .reset = reset};
