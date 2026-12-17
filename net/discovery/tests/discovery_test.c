// SPDX-License-Identifier: MIT
/* Discovery URL, documents and fetching (xiaotai/discovery.h) on the host.
 * Documents: a deployed-shape document is read, required services are
 * enforced, optional services with refused addresses are counted, keys that
 * are not services are ignored, the first of two equal names counts, and
 * malformed texts are refused. URL: the built-in URL, an override base, a
 * refused override that never falls back, and no URL at all. Fetching runs
 * through the port's host HTTP client with a scripted peer: success, a
 * timeout, an error status, a redirect, a bad body, a missing field and a
 * body too long for the buffer. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/discovery.h"
#include "xiaotai_http_host.h"

static int failures;

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

static const char *const REQUIRED[] = {"device", "mqtt"};

static const char DOCUMENT[] =
    "{\n"
    "  \"device-srv\": \"HTTPS://dev.example.test/\",\n"
    "  \"voip-srv\": \"http://voip.example.test:8080\",\n"
    "  \"mqtt-srv\": \"mqtt://broker.example.test:8884\",\n"
    "  \"tirtc-srv\": \"http://bad host\",\n"
    "  \"device-srv\": \"http://second.example.test\",\n"
    "  \"Upper-srv\": \"http://ignored.example.test\",\n"
    "  \"-srv\": \"http://ignored.example.test\",\n"
    "  \"version\": 3,\n"
    "  \"meta\": {\"a-srv\": \"http://nested.example.test\"}\n"
    "}\n";

static xiaotai_err_t parse(const char *text, xiaotai_discovery_t *d)
{
    /* An exact copy, not terminated, so a read past the end shows. */
    const size_t size = strlen(text);
    char *copy = malloc(size ? size : 1);
    if (!copy) abort();
    memcpy(copy, text, size);
    const xiaotai_err_t err = xiaotai_discovery_parse(copy, size, REQUIRED, 2, d);
    free(copy);
    return err;
}

static void documents(void)
{
    static xiaotai_discovery_t d;
    CHECK(parse(DOCUMENT, &d) == XIAOTAI_OK);
    CHECK(d.count == 4 && d.rejected == 1);
    CHECK(!strcmp(xiaotai_discovery_find(&d, "device"), "http://dev.example.test"));
    CHECK(!strcmp(xiaotai_discovery_find(&d, "voip"), "http://voip.example.test:8080"));
    CHECK(!strcmp(xiaotai_discovery_find(&d, "mqtt"), "mqtt://broker.example.test:8884"));
    CHECK(xiaotai_discovery_find(&d, "tirtc") == NULL);
    CHECK(xiaotai_discovery_find(&d, "a") == NULL && xiaotai_discovery_find(&d, "Upper") == NULL);
    CHECK(xiaotai_discovery_find(&d, "version") == NULL && xiaotai_discovery_find(NULL, "device") == NULL);

    /* A byte-order mark and blanks around the object are read. */
    CHECK(parse("\xEF\xBB\xBF {\"device-srv\":\"http://d\",\"mqtt-srv\":\"mqtts://m\"}\n", &d) == XIAOTAI_OK);
    /* Escapes in keys and values are decoded. */
    CHECK(parse("{\"dev\\u0069ce-srv\":\"http:\\/\\/d\",\"mqtt-srv\":\"mqtt://m\"}", &d) == XIAOTAI_OK &&
          !strcmp(xiaotai_discovery_find(&d, "device"), "http://d"));

    /* Required services. */
    CHECK(parse("{\"device-srv\":\"http://d\"}", &d) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(parse("{\"device-srv\":\"http://d\",\"mqtt-srv\":\"http://not-a-broker\"}", &d) == XIAOTAI_FAIL);
    CHECK(parse("{\"device-srv\":\"ftp://d\",\"mqtt-srv\":\"mqtt://m\"}", &d) == XIAOTAI_FAIL);
    CHECK(parse("{\"device-srv\":42,\"mqtt-srv\":\"mqtt://m\"}", &d) == XIAOTAI_FAIL);
    CHECK(parse("{\"device-srv\":\"http://user@d\",\"mqtt-srv\":\"mqtt://m\"}", &d) == XIAOTAI_FAIL);
    /* An optional service that is not a string is counted, not fatal. */
    CHECK(parse("{\"device-srv\":\"http://d\",\"mqtt-srv\":\"mqtt://m\",\"x-srv\":null}", &d) == XIAOTAI_OK &&
          d.rejected == 1 && d.count == 3);
    /* Without required names, an empty object is a document. */
    CHECK(xiaotai_discovery_parse("{}", 2, NULL, 0, &d) == XIAOTAI_OK && d.count == 0);

    /* Malformed texts. */
    static const char *const bad[] = {
        "", "   ", "[]", "\"text\"", "{", "{\"device-srv\":\"http://d\",}", "{\"device-srv\" \"http://d\"}",
        "{\"device-srv\":\"http://d\"} {}", "{'device-srv':'http://d'}", "{\"a\":01}",
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        const xiaotai_err_t err = parse(bad[i], &d);
        if (err != XIAOTAI_ERR_INVALID_ARG) fprintf(stderr, "bad document %zu: 0x%x\n", i, (unsigned)err);
        CHECK(err == XIAOTAI_ERR_INVALID_ARG);
    }
    static const char with_nul[] = "{\"device-srv\":\"http://d\",\"mqtt-srv\":\"mqtt://m\"}\0";
    CHECK(xiaotai_discovery_parse(with_nul, sizeof with_nul - 2U, REQUIRED, 2, &d) == XIAOTAI_OK);
    CHECK(xiaotai_discovery_parse(with_nul, sizeof with_nul - 1U, REQUIRED, 2, &d) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_discovery_parse(NULL, 0, NULL, 0, &d) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_discovery_parse("{}", 2, NULL, 1, &d) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_discovery_parse("{}", 2, NULL, 0, NULL) == XIAOTAI_ERR_INVALID_ARG);

    /* Capacity: more services than the table holds. */
    static char many[8192];
    size_t used = (size_t)snprintf(many, sizeof many, "{");
    for (unsigned i = 0; i <= XIAOTAI_DISCOVERY_SERVICES_MAX; ++i)
        used += (size_t)snprintf(many + used, sizeof many - used, "%s\"s%u-srv\":\"http://h%u\"", i ? "," : "", i, i);
    snprintf(many + used, sizeof many - used, "}");
    CHECK(xiaotai_discovery_parse(many, strlen(many), NULL, 0, &d) == XIAOTAI_ERR_INVALID_SIZE);
}

static void urls(void)
{
    char out[XIAOTAI_ENDPOINT_URL_MAX];
    bool overridden = true;
    /* The built-in URL, written as http://. */
    CHECK(xiaotai_discovery_url(NULL, "HTTPS://ep.example.test/services", out, sizeof out, &overridden) ==
              XIAOTAI_OK &&
          !strcmp(out, "http://ep.example.test/services") && !overridden);
    CHECK(xiaotai_discovery_url("", "http://ep.example.test/services", out, sizeof out, &overridden) == XIAOTAI_OK &&
          !overridden);
    /* An override base: normalized, joined with /services. */
    CHECK(xiaotai_discovery_url("https://alt.example.test:8080/tenant//", "http://ep.example.test/services", out,
                                sizeof out, &overridden) == XIAOTAI_OK &&
          !strcmp(out, "http://alt.example.test:8080/tenant/services") && overridden);
    /* A refused override never falls back to the built-in URL. */
    static const char *const refused[] = {"ftp://alt", "http://user:pw@alt", "http://alt?x=1", "http://alt:0",
                                          "http://a lt", "alt.example.test"};
    for (size_t i = 0; i < sizeof refused / sizeof refused[0]; ++i) {
        CHECK(xiaotai_discovery_url(refused[i], "http://ep.example.test/services", out, sizeof out, &overridden) ==
                  XIAOTAI_ERR_INVALID_ARG &&
              out[0] == '\0' && !overridden);
    }
    /* No URL at all, or a built-in one that is not admissible. */
    CHECK(xiaotai_discovery_url(NULL, NULL, out, sizeof out, NULL) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(xiaotai_discovery_url(NULL, "mqtt://ep", out, sizeof out, NULL) == XIAOTAI_ERR_NOT_FOUND);
    /* Too small for the result. */
    CHECK(xiaotai_discovery_url("http://alt.example.test", NULL, out, 20, NULL) == XIAOTAI_ERR_INVALID_SIZE &&
          out[0] == '\0');
    CHECK(xiaotai_discovery_url(NULL, NULL, NULL, 0, NULL) == XIAOTAI_ERR_INVALID_ARG);
    /* Bases: the longest accepted, one longer refused. */
    char base[XIAOTAI_ENDPOINT_BASE_MAX + 2U];
    memcpy(base, "http://", 7);
    memset(base + 7, 'a', XIAOTAI_ENDPOINT_BASE_MAX - 7U);
    base[XIAOTAI_ENDPOINT_BASE_MAX] = '\0';
    CHECK(xiaotai_endpoint_base(base, NULL, 0) == XIAOTAI_OK);
    CHECK(xiaotai_discovery_url(base, NULL, out, sizeof out, NULL) == XIAOTAI_OK &&
          strlen(out) == XIAOTAI_ENDPOINT_BASE_MAX + strlen(XIAOTAI_DISCOVERY_SUFFIX));
    base[XIAOTAI_ENDPOINT_BASE_MAX] = 'a';
    base[XIAOTAI_ENDPOINT_BASE_MAX + 1U] = '\0';
    CHECK(xiaotai_endpoint_base(base, out, sizeof out) == XIAOTAI_ERR_INVALID_ARG && out[0] == '\0');
}

/* ------------------------------------------------------------------ fetching */

static struct {
    int status;
    const char *body;
    xiaotai_http_stage_t fail_stage;
    xiaotai_err_t error;
    bool redirect;
    char url[XIAOTAI_ENDPOINT_URL_MAX];
    xiaotai_http_method_t method;
    unsigned requests;
} s_peer;

static void respond(void *ctx, const xiaotai_http_host_request_t *request, xiaotai_http_host_reply_t *reply)
{
    (void)ctx;
    ++s_peer.requests;
    snprintf(s_peer.url, sizeof s_peer.url, "%s", request->url);
    s_peer.method = request->method;
    static const xiaotai_http_header_t location[] = {{"Location", "http://elsewhere.example.test/"}};
    reply->status = s_peer.status;
    reply->body = (const uint8_t *)s_peer.body;
    reply->body_size = s_peer.body ? strlen(s_peer.body) : 0;
    reply->content_length = (int64_t)reply->body_size;
    reply->fail_stage = s_peer.fail_stage;
    reply->error = s_peer.error;
    reply->timing.connect_ms = 12;
    reply->timing.wait_ms = 30;
    if (s_peer.redirect) {
        reply->headers = location;
        reply->header_count = 1;
    }
}

static xiaotai_err_t fetch(int status, const char *body, xiaotai_discovery_result_t *result)
{
    static xiaotai_discovery_t d;
    static char buffer[512];
    s_peer.status = status;
    s_peer.body = body;
    return xiaotai_discovery_fetch("HTTPS://ep.example.test/services", 2000, REQUIRED, 2, buffer, sizeof buffer, &d,
                                   result);
}

static void fetching(void)
{
    xiaotai_http_host_set_responder(respond, NULL, true);
    xiaotai_discovery_result_t r;
    const char *ok = "{\"device-srv\":\"http://d.example.test\",\"mqtt-srv\":\"mqtt://m.example.test:8884\"}";

    CHECK(fetch(200, ok, &r) == XIAOTAI_OK);
    CHECK(r.status == 200 && r.body_bytes == strlen(ok) && r.transport == XIAOTAI_OK && r.elapsed_ms >= 42);
    CHECK(!strcmp(s_peer.url, "http://ep.example.test/services") && s_peer.method == XIAOTAI_HTTP_GET);

    /* Not found, server error: the status is kept, the result is FAIL. */
    CHECK(fetch(404, "<html>404</html>", &r) == XIAOTAI_FAIL && r.status == 404 && r.body_bytes == 16);
    CHECK(fetch(500, "", &r) == XIAOTAI_FAIL && r.status == 500);
    /* A redirect is never followed. */
    s_peer.redirect = true;
    CHECK(fetch(200, ok, &r) == XIAOTAI_FAIL);
    s_peer.redirect = false;
    /* A 200 with a bad body or a missing field. */
    CHECK(fetch(200, "{\"device-srv\":", &r) == XIAOTAI_ERR_INVALID_ARG && r.status == 200);
    CHECK(fetch(200, "{\"device-srv\":\"http://d\"}", &r) == XIAOTAI_ERR_NOT_FOUND);
    /* A body longer than the buffer. */
    static char large[600];
    memset(large, ' ', sizeof large - 1U);
    large[0] = '{';
    large[sizeof large - 2U] = '}';
    CHECK(fetch(200, large, &r) == XIAOTAI_ERR_INVALID_SIZE);
    /* The request times out or never connects. */
    s_peer.fail_stage = XIAOTAI_HTTP_STAGE_RECEIVE;
    s_peer.error = XIAOTAI_ERR_TIMEOUT;
    CHECK(fetch(200, ok, &r) == XIAOTAI_ERR_TIMEOUT && r.transport == XIAOTAI_ERR_TIMEOUT && r.status == 0);
    s_peer.fail_stage = XIAOTAI_HTTP_STAGE_CONNECT;
    s_peer.error = XIAOTAI_FAIL;
    CHECK(fetch(200, ok, &r) == XIAOTAI_FAIL && r.status == 0);
    s_peer.fail_stage = XIAOTAI_HTTP_STAGE_NONE;
    s_peer.error = XIAOTAI_OK;

    /* Arguments refused before any request. */
    const unsigned before = s_peer.requests;
    static xiaotai_discovery_t d;
    static char buffer[64];
    CHECK(xiaotai_discovery_fetch("ftp://ep", 1000, NULL, 0, buffer, sizeof buffer, &d, &r) ==
              XIAOTAI_ERR_INVALID_ARG &&
          r.transport == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_discovery_fetch("http://ep", 1000, NULL, 0, NULL, 0, &d, NULL) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(s_peer.requests == before);
    xiaotai_http_host_set_responder(NULL, NULL, true);
}

int main(void)
{
    documents();
    urls();
    fetching();
    if (failures) {
        fprintf(stderr, "FAIL: discovery: %d check(s) failed\n", failures);
        return 1;
    }
    puts("PASS: discovery");
    return 0;
}
