// SPDX-License-Identifier: MIT
/* The 3.0 fingerprint rule (xiaotai/identity.h): the fingerprint comes from
 * the MAC and the configured spelling alone, so a full erase and reflash of
 * the same chip leaves it unchanged; only the legacy compact form lives in
 * storage, and this test marks its edges.
 *
 * A "full erase" here is what the flash tool's erase does to the storage:
 * every namespace emptied, the engine started again on nothing. */
#include "identity_test.h"

static const uint8_t k_macs[][XIAOTAI_IDENTITY_MAC_BYTES] = {
    {2, 4, 6, 8, 10, 12},                   /* locally administered bit set */
    {0xF0, 0x0D, 0xAB, 0xCD, 0xEF, 0x01},   /* multicast bit clear, high digits */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF},
    {0x01, 0x23, 0x45, 0x67, 0x89, 0xAB},   /* multicast bit set: spelled, not masked */
};
#define MACS (sizeof(k_macs) / sizeof(k_macs[0]))

static void fingerprint(const uint8_t *mac, char out[32])
{
    memset(out, 'x', 32);
    CHECK(xiaotai_identity_fingerprint(mac, out, 32) == XIAOTAI_OK);
}

/* aa:bb:cc:dd:ee:ff in one case, the MAC's own digits. */
static void check_form(const uint8_t *mac, const char *text, bool upper)
{
    static const char lower_digits[] = "0123456789abcdef", upper_digits[] = "0123456789ABCDEF";
    const char *digits = upper ? upper_digits : lower_digits;
    CHECK(strlen(text) == XIAOTAI_IDENTITY_FINGERPRINT_MAX);
    for (size_t i = 0; i < XIAOTAI_IDENTITY_MAC_BYTES; ++i) {
        CHECK(text[i * 3U] == digits[mac[i] >> 4] && text[i * 3U + 1U] == digits[mac[i] & 0x0FU]);
        CHECK(i + 1U == XIAOTAI_IDENTITY_MAC_BYTES || text[i * 3U + 2U] == ':');
    }
}

/* Bound (strings layout) with this stored client id, NULL for none. */
static void bind(const xiaotai_identity_config_t *config, const char *client_id)
{
    test_clear();
    test_set_str("tirtc_cfg", "device_id", "test-id");
    test_set_str("tirtc_cfg", "secret", "test-secret");
    if (client_id) test_set_str("tirtc_cfg", "client_id", client_id);
    CHECK(test_load(config) == XIAOTAI_IDENTITY_VALID);
}

/* The full erase: storage emptied, the engine started on nothing. */
static void erase(const xiaotai_identity_config_t *config)
{
    test_clear();
    CHECK(test_load(config) == XIAOTAI_IDENTITY_ABSENT);
}

static void stable(const xiaotai_identity_config_t *config, bool upper)
{
    /* Stored client ids of every shape that is not the legacy form. */
    static const char *const stored[] = {NULL, "", "custom-device", "host-020406080a0c", "020406080a0c",
                                         "02:04:06:08:0A:0C", "020406080A0", "020406080A0C0", " 020406080A0C",
                                         "FFFFFFFFFFFE", "F00DABCDEF01x"};
    for (size_t m = 0; m < MACS; ++m) {
        const uint8_t *mac = k_macs[m];
        char before_init[32], bound[32], erased[32], again[32], direct[32];
        test_clear();
        CHECK(xiaotai_identity_configure(config) == XIAOTAI_OK);
        fingerprint(mac, before_init);
        check_form(mac, before_init, upper);
        for (size_t i = 0; i < sizeof(stored) / sizeof(stored[0]); ++i) {
            bind(config, stored[i]);
            fingerprint(mac, bound);
            CHECK(xiaotai_identity_mac_fingerprint(mac, direct, sizeof(direct)) == XIAOTAI_OK);
            erase(config);
            fingerprint(mac, erased);
            /* Bound again after the erase, with a new client id: still the same. */
            bind(config, "rebound-client");
            fingerprint(mac, again);
            CHECK(!strcmp(bound, before_init) && !strcmp(erased, before_init) && !strcmp(again, before_init));
            CHECK(!strcmp(direct, before_init));
        }
    }
    /* Different chips, different fingerprints. */
    for (size_t a = 0; a < MACS; ++a)
        for (size_t b = a + 1U; b < MACS; ++b) {
            char x[32], y[32];
            CHECK(xiaotai_identity_mac_fingerprint(k_macs[a], x, sizeof(x)) == XIAOTAI_OK);
            CHECK(xiaotai_identity_mac_fingerprint(k_macs[b], y, sizeof(y)) == XIAOTAI_OK);
            CHECK(strcmp(x, y) != 0);
        }
}

/* The legacy compact form: only an exact upper-case match of this MAC, only
 * while storage keeps it; a full erase ends it. */
static void legacy(void)
{
    const uint8_t *mac = k_macs[1];
    char text[32], direct[32];
    bind(NULL, "F00DABCDEF01");
    fingerprint(mac, text);
    CHECK(!strcmp(text, "F00DABCDEF01"));
    /* The storage-free fingerprint is the 3.0 form even now. */
    CHECK(xiaotai_identity_mac_fingerprint(mac, direct, sizeof(direct)) == XIAOTAI_OK);
    CHECK(!strcmp(direct, "F0:0D:AB:CD:EF:01"));
    /* Another chip with this storage copied over keeps the 3.0 form. */
    fingerprint(k_macs[0], text);
    CHECK(!strcmp(text, "02:04:06:08:0A:0C"));
    /* Development that keeps storage (only the app slot written): the
     * engine starts again on the same storage, the legacy text stays. */
    test_reset();
    CHECK(test_load(NULL) == XIAOTAI_IDENTITY_VALID);
    fingerprint(mac, text);
    CHECK(!strcmp(text, "F00DABCDEF01"));
    /* A full erase: the 3.0 form, which the platform did not bind. */
    erase(NULL);
    fingerprint(mac, text);
    CHECK(!strcmp(text, "F0:0D:AB:CD:EF:01"));
    /* Half an identity (no secret) does not keep the legacy text either. */
    test_clear();
    test_set_str("tirtc_cfg", "device_id", "test-id");
    test_set_str("tirtc_cfg", "client_id", "F00DABCDEF01");
    CHECK(test_load(NULL) == XIAOTAI_IDENTITY_INCOMPLETE);
    fingerprint(mac, text);
    CHECK(!strcmp(text, "F0:0D:AB:CD:EF:01"));
    /* The lower-case configuration keeps the legacy form upper-case. */
    const xiaotai_identity_config_t lower = {.fingerprint = XIAOTAI_FINGERPRINT_LOWER_COLON};
    bind(&lower, "F00DABCDEF01");
    fingerprint(mac, text);
    CHECK(!strcmp(text, "F00DABCDEF01"));
    erase(&lower);
    fingerprint(mac, text);
    CHECK(!strcmp(text, "f0:0d:ab:cd:ef:01"));
}

int main(void)
{
    stable(NULL, true);
    const xiaotai_identity_config_t lower = {.fingerprint = XIAOTAI_FINGERPRINT_LOWER_COLON};
    stable(&lower, false);
    const xiaotai_identity_config_t record = {.layout = XIAOTAI_IDENTITY_LAYOUT_RECORD,
                                              .space = "xmini",
                                              .fingerprint = XIAOTAI_FINGERPRINT_LOWER_COLON,
                                              .client_prefix = "c3"};
    /* The record layout stores no client id: never legacy, always stable. */
    for (size_t m = 0; m < MACS; ++m) {
        char before[32], after[32];
        erase(&record);
        fingerprint(k_macs[m], before);
        check_form(k_macs[m], before, false);
        erase(&record);
        fingerprint(k_macs[m], after);
        CHECK(!strcmp(before, after));
    }
    legacy();

    /* Arguments and capacity of the storage-free form. */
    char out[32];
    memset(out, 'x', sizeof(out));
    CHECK(xiaotai_identity_mac_fingerprint(k_macs[0], out, 17) == XIAOTAI_ERR_INVALID_SIZE && out[0] == '\0');
    CHECK(xiaotai_identity_mac_fingerprint(k_macs[0], out, 18) == XIAOTAI_OK && strlen(out) == 17U);
    CHECK(xiaotai_identity_mac_fingerprint(NULL, out, sizeof(out)) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_identity_mac_fingerprint(k_macs[0], NULL, sizeof(out)) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_identity_mac_fingerprint(k_macs[0], out, 0) == XIAOTAI_ERR_INVALID_ARG);

    test_clear();
    puts("identity_fingerprint_stable: ok");
    return 0;
}
