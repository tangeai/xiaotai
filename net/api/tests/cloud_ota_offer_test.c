// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <string.h>
#include "../src/cloud_ota_offer.h"

static const xiaotai_cloud_ota_query_fields local = {
    "board-a", "chip_b", "main", "3.0.9", 10, 512
};
#define URL "https://cdn.example.test:443/image.bin?s=A%2Fb&n=1"
#define SHA "aB0123456789abcdef0123456789abcdef0123456789abcdef0123456789abEF"
static const char offer[] =
    "{\"code\":200,\"data\":{\"has_update\":true,"
    "\"board_model\":\"board-a\",\"chip_model\":\"chip_b\",\"firmware_family\":\"main\","
    "\"firmware_version\":\"3.0.10\",\"build_number\":1,\"size\":512,"
    "\"sha256\":\"" SHA "\",\"url\":\"" URL "\"}}";

static void check(const char *body, size_t size, size_t capacity, xiaotai_cloud_ota_result expected)
{
    xiaotai_cloud_ota_candidate out;
    char url[128];
    memset(&out, 0xff, sizeof(out));
    memset(url, 'x', sizeof(url));
    assert(capacity <= sizeof(url));
    OtaExpiry expiry;
    assert(cloud_ota_parse(&local, body, size, &out, url, capacity, &expiry) == expected);
    if (expected == XIAOTAI_CLOUD_OTA_AVAILABLE) {
        assert(!strcmp(url, URL));
        assert(out.image_bytes == 512 && out.sha256[0] == 0xab && out.sha256[31] == 0xef);
        assert((!strcmp(out.firmware_version, "3.0.10") && out.build_number == 1) ||
               (!strcmp(out.firmware_version, "3.0.9") && out.build_number == 11));
    } else {
        unsigned char zero[sizeof(out)] = {0};
        assert(!memcmp(&out, zero, sizeof(out)) && !url[0]);
    }
}

static void replace(const char *from, const char *to, xiaotai_cloud_ota_result expected)
{
    char buf[1024];
    const char *pos = strstr(offer, from);
    assert(pos);
    size_t prefix = (size_t)(pos - offer);
    assert(sizeof(offer) + strlen(to) < sizeof(buf));
    memcpy(buf, offer, prefix);
    strcpy(buf + prefix, to);
    strcat(buf, pos + strlen(from));
    check(buf, strlen(buf), 128, expected);
}

static void no_update(void)
{
    const char *valid[] = {
        "",
        ",\"board_model\":\"board-a\",\"chip_model\":\"chip_b\",\"firmware_family\":\"main\"",
        ",\"chip_model\":\"chip_b\",\"message\":\"current\",\"status\":0",
        ",\"firmware_family\":\"main\",\"url\":\"\",\"size\":0,\"sha256\":null,\"force\":false"
    };
    const char *invalid[] = {
        ",\"board_model\":null", ",\"board_model\":\"other\"",
        ",\"chip_model\":123", ",\"chip_model\":\"other\"",
        ",\"firmware_family\":true", ",\"firmware_family\":\"other\"",
        ",\"url\":\"" URL "\"", ",\"size\":1", ",\"sha256\":\"" SHA "\"",
        ",\"firmware_version\":\"3.0.10\"", ",\"build_number\":5",
        ",\"release_id\":\"next\"", ",\"force\":true", ",\"url\":false"
    };
    for (unsigned pass = 0; pass < 2; ++pass) {
        const char **fields = pass ? invalid : valid;
        const size_t count = pass ? sizeof(invalid)/sizeof(*invalid) : sizeof(valid)/sizeof(*valid);
        for (size_t i = 0; i < count; ++i) {
            char body[512] = "{\"code\":200,\"data\":{\"has_update\":false";
            assert(strlen(body) + strlen(fields[i]) + 3 <= sizeof(body));
            strcat(body, fields[i]);
            strcat(body, "}}");
            check(body, strlen(body), 128, pass ? XIAOTAI_CLOUD_OTA_MISMATCH : XIAOTAI_CLOUD_OTA_NO_UPDATE);
        }
    }
}

int main(void)
{
    const xiaotai_cloud_ota_result bad = XIAOTAI_CLOUD_OTA_MISMATCH;
    const xiaotai_cloud_ota_result invalid = XIAOTAI_CLOUD_OTA_INVALID_ARG;
    assert(cloud_ota_validate(&local) == XIAOTAI_CLOUD_OTA_OK);
    assert(cloud_ota_validate(NULL) == invalid);
    xiaotai_cloud_ota_query_fields q = local;
    q.build_number = 0;
    assert(cloud_ota_validate(&q) == invalid);
    q = local;
    q.max_image_bytes = 0;
    assert(cloud_ota_validate(&q) == invalid);
    q = local;
    memset(q.board_model, 'x', sizeof(q.board_model));
    assert(cloud_ota_validate(&q) == invalid);
    q = local;
    q.chip_model[0] = 0;
    assert(cloud_ota_validate(&q) == invalid);
    q = local;
    strcpy(q.firmware_version, "2.1.1");
    assert(cloud_ota_validate(&q) == invalid);
    strcpy(q.firmware_version, "3.0.00");
    assert(cloud_ota_validate(&q) == invalid);

    check(offer, sizeof(offer)-1, sizeof(URL), XIAOTAI_CLOUD_OTA_AVAILABLE);
    check(offer, sizeof(offer)-1, sizeof(URL)-1, bad);
    check(offer, sizeof(offer), 128, bad);
    replace("\"size\":512", "\"size\":512,\"expires_at\":0", bad);
    replace("\"size\":512", "\"size\":512,\"expires_in\":-1", bad);
    replace("\"size\":512", "\"size\":512,\"expires_in\":60,\"expires_at\":1800000001", bad);
    const char none[] = "{\"code\":0,\"data\":{\"has_update\":false}}";
    check(none, sizeof(none)-1, 128, XIAOTAI_CLOUD_OTA_NO_UPDATE);
    no_update();
    replace("3.0.10\",\"build_number\":1", "3.0.9\",\"build_number\":11", XIAOTAI_CLOUD_OTA_AVAILABLE);
    replace("3.0.10\",\"build_number\":1", "3.0.9\",\"build_number\":10", bad);
    replace("3.0.10", "3.0.8", bad);
    replace("3.0.10", "3.1.0", bad);
    replace("3.0.10", "3.0.4294967296", bad);
    replace("3.0.10", "3.0.11\\u0000x", bad);
    replace("board_model", "other", bad);
    replace("chip_model", "other", bad);
    replace("firmware_family", "other", bad);
    replace("board-a", "board-b", bad);
    replace("chip_b", "chip_a", bad);
    replace("main", "other", bad);
    replace("200", "200,\"code\":0", bad);
    replace("true", "true,\"has_update\":false", bad);
    replace("true", "false", bad);
    replace("true", "1", bad);
    replace("200", "503", XIAOTAI_CLOUD_OTA_TRANSFER_FAILED);
    replace("3.0.10", "3.0.00000000000000000010", bad);
    replace("3.0.10", "3.0.010", bad);
    replace("512", "512,\"note\":\"a\\u0000b\"", bad);
    replace("512", "512,\"s\\u0069ze\":1", bad);
    replace("512", "512.0", bad);
    replace("512", "1e2", bad);
    replace("512", "513", bad);
    replace("512", "0", bad);
    replace("build_number\":1", "build_number\":4294967296", bad);
    replace(SHA, "0000000000000000000000000000000000000000000000000000000000000000", bad);
    replace(SHA, "ab", bad);
    replace("aB01", "gB01", bad);
    replace(URL, "https://a.test/\\u0000x", bad);
    const char *denied[] = {
        "http://cdn.test/x", "https:///x", "https://a@b/x", "https://a.test:0/x",
        "https://a.test:65536/x", "https://a..test/x", "https://a.test/#frag",
        "https://a.test/x y", "https://a.test/x%g0", "https://a.test/%00",
        "https://a.test\\\\x", "https://-a.test/x", "https://a.test:0443/x"
    };
    for (size_t i = 0; i < sizeof(denied)/sizeof(*denied); ++i)
        replace(URL, denied[i], XIAOTAI_CLOUD_OTA_NOT_ALLOWED);
    return 0;
}
