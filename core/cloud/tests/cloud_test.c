// SPDX-License-Identifier: MIT
/* Cloud business (xiaotai/cloud.h) on the host, over the API's loopback
 * server and the port's host HTTP client.
 * Contacts: a good list fills the book; 401, 404, 500, a timeout, a body that
 * is not JSON, a body cut short, one too long and a business code other than
 * 200 each fail and leave the book's entries and revision as they were.
 * Profile: the frame carries the firmware's facts; refused facts send nothing.
 * Binding: retries back off 1 s, 2 s, 4 s on lost or refused reports and 40901,
 * fails when reports run out or a report cannot be sent, shows the code,
 * takes the first usable grant only, ignores grants in other phases.
 * Self-test: the whole flow passes with example and with given bases. */
#include <stdio.h>
#include <string.h>

#include "xiaotai/cloud.h"
#include "xiaotai_http_host.h"

static int failures;

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

#define FINGERPRINT "02:00:00:00:00:01"

static char s_body[1536];
static xiaotai_api_loopback_t s_lb = {.device_id = "dev-1", .device_key = "key-1", .fingerprint = FINGERPRINT,
                                      .session = "session-1"};
static const xiaotai_cloud_t CLOUD = {
    .api = {.transport = xiaotai_api_loopback_transport, .transport_ctx = &s_lb, .body = s_body,
            .capacity = sizeof s_body},
    .device_base = "http://device.example.test",
    .call_base = "http://call.example.test",
};

static void contacts(void)
{
    static xiaotai_contact_t storage[8];
    static xiaotai_json_token_t tokens[96];
    xiaotai_contacts_t book;
    CHECK(xiaotai_contacts_init(&book, storage, 8) == XIAOTAI_OK);
    CHECK(xiaotai_cloud_contacts(&CLOUD, "session-1", &book, tokens, 96, NULL) == XIAOTAI_OK);
    CHECK(book.count == 4 && xiaotai_contacts_count(&book, XIAOTAI_CONTACT_DEVICE) == 2);
    const uint32_t revision = book.revision;
    char first[sizeof storage[0].id];
    strcpy(first, storage[0].id);

    for (unsigned f = XIAOTAI_API_FAULT_401; f < XIAOTAI_API_FAULTS; ++f) {
        s_lb.fault = (xiaotai_api_fault_t)f;
        const xiaotai_err_t err = xiaotai_cloud_contacts(&CLOUD, "session-1", &book, tokens, 96, NULL);
        if (err == XIAOTAI_OK || book.revision != revision || book.count != 4 || strcmp(storage[0].id, first)) {
            fprintf(stderr, "contacts fault %u: %d\n", f, (int)err);
            ++failures;
        }
    }
    /* a wrong session is refused by the service; too small a token table by the reader */
    CHECK(xiaotai_cloud_contacts(&CLOUD, "session-2", &book, tokens, 96, NULL) == XIAOTAI_FAIL);
    CHECK(xiaotai_cloud_contacts(&CLOUD, "session-1", &book, tokens, 8, NULL) == XIAOTAI_ERR_INVALID_SIZE);
    CHECK(book.revision == revision && book.count == 4);
    s_lb.refused = 0;
}

static void profile(void)
{
    xiaotai_api_result_t r;
    CHECK(xiaotai_cloud_profile(&CLOUD, "session-1", "3.0.0-rc.2", "esp32p4", "board-a", "v3", NULL, &r) ==
          XIAOTAI_OK && r.status == 200);
    const unsigned before = s_lb.requests;
    CHECK(xiaotai_cloud_profile(&CLOUD, "session-1", "unknown", "esp32p4", "board-a", NULL, NULL, &r) ==
          XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_cloud_profile(&CLOUD, "session-1", "3.0.0", "", "board-a", NULL, NULL, &r) ==
          XIAOTAI_ERR_INVALID_ARG);
    CHECK(s_lb.requests == before);
}

static void binding(void)
{
    static xiaotai_cloud_bind_t bind;
    const xiaotai_api_binding_t got = {.code = "111222", .temp_token = "t", .temp_client_id = "g"};

    xiaotai_cloud_bind_start(&bind, 100, 4);
    CHECK(xiaotai_cloud_bind_due(&bind, 100) && !xiaotai_cloud_bind_due(&bind, 99));
    xiaotai_cloud_bind_reported(&bind, 100, XIAOTAI_ERR_TIMEOUT, NULL);
    CHECK(bind.phase == XIAOTAI_CLOUD_BIND_REPORTING && bind.next_ms == 1100 && !xiaotai_cloud_bind_due(&bind, 1099));
    xiaotai_cloud_bind_reported(&bind, 1100, XIAOTAI_ERR_BUSY, NULL);
    CHECK(bind.next_ms == 3100);
    xiaotai_cloud_bind_reported(&bind, 3100, XIAOTAI_FAIL, NULL);
    CHECK(bind.next_ms == 7100);
    xiaotai_cloud_bind_reported(&bind, 7100, XIAOTAI_ERR_INVALID_RESPONSE, NULL);
    CHECK(bind.phase == XIAOTAI_CLOUD_BIND_FAILED && bind.reports == 4 && !xiaotai_cloud_bind_due(&bind, 99999));

    xiaotai_cloud_bind_start(&bind, 0, 4);
    xiaotai_cloud_bind_reported(&bind, 0, XIAOTAI_ERR_INVALID_SIZE, NULL);
    CHECK(bind.phase == XIAOTAI_CLOUD_BIND_FAILED && bind.reports == 1);

    /* backoff caps at 30 s */
    xiaotai_cloud_bind_start(&bind, 0, 20);
    uint32_t now = 0;
    for (int i = 0; i < 10; ++i) {
        xiaotai_cloud_bind_reported(&bind, now, XIAOTAI_ERR_TIMEOUT, NULL);
        now = bind.next_ms;
    }
    CHECK(bind.delay_ms == XIAOTAI_CLOUD_BIND_RETRY_MAX_MS);

    xiaotai_cloud_bind_start(&bind, 0, 2);
    CHECK(xiaotai_cloud_bind_grant(&bind, "auth_grant", "{}", 2) == XIAOTAI_API_GRANT_OTHER); /* not showing */
    xiaotai_cloud_bind_reported(&bind, 0, XIAOTAI_OK, &got);
    CHECK(bind.phase == XIAOTAI_CLOUD_BIND_SHOWING && !strcmp(bind.binding.code, "111222"));
    static const char BAD[] = "{\"payload\":{\"device_id\":\"d\"}}";
    static const char GOOD[] = "{\"payload\":{\"device_id\":\"d9\",\"device_key\":\"k9\"}}";
    static const char LATER[] = "{\"payload\":{\"device_id\":\"other\",\"device_key\":\"other\"}}";
    CHECK(xiaotai_cloud_bind_grant(&bind, "call.incoming", GOOD, sizeof GOOD - 1) == XIAOTAI_API_GRANT_OTHER);
    CHECK(xiaotai_cloud_bind_grant(&bind, "auth_grant", BAD, sizeof BAD - 1) == XIAOTAI_API_GRANT_MALFORMED);
    CHECK(bind.phase == XIAOTAI_CLOUD_BIND_SHOWING && bind.malformed == 1);
    CHECK(xiaotai_cloud_bind_grant(&bind, "auth_grant", GOOD, sizeof GOOD - 1) == XIAOTAI_API_GRANT_IDENTITY);
    CHECK(bind.phase == XIAOTAI_CLOUD_BIND_BOUND && !bind.keep && !strcmp(bind.device_id, "d9"));
    CHECK(xiaotai_cloud_bind_grant(&bind, "auth_grant", LATER, sizeof LATER - 1) == XIAOTAI_API_GRANT_OTHER);
    CHECK(!strcmp(bind.device_id, "d9") && !strcmp(bind.device_key, "k9"));
    xiaotai_cloud_bind_stop(&bind);
    CHECK(bind.phase == XIAOTAI_CLOUD_BIND_IDLE && bind.device_key[0] == '\0' && bind.binding.code[0] == '\0');

    /* a keeping grant */
    xiaotai_cloud_bind_start(&bind, 0, 2);
    xiaotai_cloud_bind_reported(&bind, 0, XIAOTAI_OK, &got);
    CHECK(xiaotai_cloud_bind_grant(&bind, "auth_grant", "{\"payload\":null}", 16) == XIAOTAI_API_GRANT_KEEP);
    CHECK(bind.phase == XIAOTAI_CLOUD_BIND_BOUND && bind.keep);

    /* step: over the loopback, signed and unsigned */
    const xiaotai_api_auth_t first = {.fingerprint = FINGERPRINT, .unix_s = 1};
    xiaotai_cloud_bind_start(&bind, 0, 2);
    CHECK(xiaotai_cloud_bind_step(&CLOUD, &bind, &first, 0, NULL) == XIAOTAI_OK);
    CHECK(bind.phase == XIAOTAI_CLOUD_BIND_SHOWING && !strcmp(bind.binding.code, "482913"));
    CHECK(xiaotai_cloud_bind_step(&CLOUD, &bind, &first, 0, NULL) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_cloud_bind_start(&bind, 0, 2);
    s_lb.fault = XIAOTAI_API_FAULT_500;
    CHECK(xiaotai_cloud_bind_step(&CLOUD, &bind, &first, 0, NULL) == XIAOTAI_FAIL);
    CHECK(xiaotai_cloud_bind_step(&CLOUD, &bind, &first, 999, NULL) == XIAOTAI_ERR_INVALID_STATE);
    const xiaotai_api_auth_t signed_auth = {.device_id = "dev-1", .device_key = "key-1", .fingerprint = FINGERPRINT,
                                            .unix_s = 2, .nonce_high = 3, .nonce_low = 4};
    CHECK(xiaotai_cloud_bind_step(&CLOUD, &bind, &signed_auth, 1000, NULL) == XIAOTAI_OK);
    CHECK(bind.phase == XIAOTAI_CLOUD_BIND_SHOWING && s_lb.refused == 0);
    xiaotai_cloud_bind_stop(&bind);
}

static void selftest(void)
{
    static xiaotai_cloud_selftest_work_t work;
    xiaotai_cloud_report_t report;
    const xiaotai_cloud_selftest_t in = {.version = "3.0.0-dev", .chip = "host", .board = "virtual", .unix_s = 1};
    CHECK(xiaotai_cloud_selftest(&in, &work, &report) == XIAOTAI_OK);
    CHECK(!strcmp(report.code, "482913") && report.bind_reports == 2 && report.granted && report.logged_in &&
          report.profiled);
    CHECK(report.contacts == 4 && report.devices == 2 && report.wechat == 2);
    CHECK(report.faults_total == 16 && report.faults_safe == 16 && report.refused == 0);
    const xiaotai_cloud_selftest_t given = {.device_base = "http://10.0.0.1:8080", .call_base = "http://call.test",
                                            .fingerprint = "AA:BB:CC:00:11:22", .version = "3.0.0",
                                            .chip = "esp32p4", .board = "b", .unix_s = 2};
    CHECK(xiaotai_cloud_selftest(&given, &work, &report) == XIAOTAI_OK && report.faults_safe == 16);
    const xiaotai_cloud_selftest_t bad_base = {.device_base = "ftp://x", .version = "3.0.0", .chip = "c",
                                               .board = "b"};
    CHECK(xiaotai_cloud_selftest(&bad_base, &work, &report) == XIAOTAI_FAIL && !report.granted);
    const xiaotai_cloud_selftest_t bad_version = {.version = "next", .chip = "c", .board = "b"};
    CHECK(xiaotai_cloud_selftest(&bad_version, &work, &report) == XIAOTAI_FAIL && !report.profiled && report.logged_in);
    CHECK(work.token[0] == '\0' && work.bind.device_key[0] == '\0' && work.book.count == 0); /* wiped */
    CHECK(xiaotai_cloud_selftest(&in, NULL, &report) == XIAOTAI_ERR_INVALID_ARG);
}

int main(void)
{
    contacts();
    profile();
    binding();
    selftest();
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    puts("cloud: all checks passed");
    return 0;
}
