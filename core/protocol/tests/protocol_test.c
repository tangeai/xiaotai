// SPDX-License-Identifier: MIT
/* Protocol frames: each kind parses and writes back to the same frame; the
 * ten emotion words and their English names; firmware versions and build
 * numbers. Refused as a whole (and the frame left cleared): text that is not
 * JSON, not an object, no or an unknown type, missing or mistyped members,
 * numbers out of range, an unknown emotion word, strings longer than their
 * field, frames longer than XIAOTAI_CLOUD_PROTOCOL_FRAME_MAX or with too many
 * values. Every text is an exact-size copy without a terminator, so the
 * sanitizers see any read past its length. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/cloud_protocol.h"

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                                      \
        }                                                                                 \
    } while (0)

static unsigned s_refused;

/* Parses text from an exact-size heap copy. */
static xiaotai_err_t parse(const char *text, xiaotai_cloud_protocol_frame *frame)
{
    const size_t length = strlen(text);
    char *copy = malloc(length ? length : 1U);
    CHECK(copy != NULL);
    memcpy(copy, text, length);
    const xiaotai_err_t err = xiaotai_cloud_protocol_parse(copy, length, frame);
    free(copy);
    return err;
}

static bool cleared(const xiaotai_cloud_protocol_frame *frame)
{
    static const xiaotai_cloud_protocol_frame zero;
    return !memcmp(frame, &zero, sizeof zero);
}

static void refused(const char *text, xiaotai_err_t expected)
{
    xiaotai_cloud_protocol_frame frame;
    memset(&frame, 0xA5, sizeof frame);
    const xiaotai_err_t err = parse(text, &frame);
    if (err != expected || !cleared(&frame)) {
        fprintf(stderr, "refusing %s: 0x%x, expected 0x%x\n", text, (unsigned)err, (unsigned)expected);
        exit(1);
    }
    ++s_refused;
}

/* Writes frame, parses it back and compares. */
static void round_trip(const xiaotai_cloud_protocol_frame *frame, const char *expected)
{
    char text[XIAOTAI_CLOUD_PROTOCOL_FRAME_MAX + 1U];
    size_t length = 0;
    CHECK(xiaotai_cloud_protocol_write(frame, text, sizeof text, &length) == XIAOTAI_OK);
    CHECK(length == strlen(text));
    if (expected && strcmp(text, expected)) {
        fprintf(stderr, "wrote %s\nexpected %s\n", text, expected);
        exit(1);
    }
    xiaotai_cloud_protocol_frame back;
    CHECK(parse(text, &back) == XIAOTAI_OK);
    CHECK(!memcmp(&back, frame, sizeof back));
}

static void calls(void)
{
    xiaotai_cloud_protocol_frame frame;
    CHECK(parse("{\"type\":\"call.incoming\",\"session\":7,\"peer\":\"front door\"}", &frame) == XIAOTAI_OK);
    CHECK(frame.kind == XIAOTAI_CLOUD_PROTOCOL_CALL_INCOMING && frame.u.call.session == 7U);
    CHECK(!strcmp(frame.u.call.peer, "front door") && frame.u.call.reason[0] == '\0');
    round_trip(&frame, "{\"type\":\"call.incoming\",\"session\":7,\"peer\":\"front door\"}");

    /* Members in any order, unknown ones ignored, whitespace allowed. */
    CHECK(parse(" { \"session\" : 4294967295 , \"extra\":[1,{\"a\":null}], \"type\":\"call.accept\" } ", &frame) ==
          XIAOTAI_OK);
    CHECK(frame.kind == XIAOTAI_CLOUD_PROTOCOL_CALL_ACCEPT && frame.u.call.session == 4294967295U);
    round_trip(&frame, "{\"type\":\"call.accept\",\"session\":4294967295}");

    CHECK(parse("{\"type\":\"call.reject\",\"session\":0,\"reason\":\"busy\"}", &frame) == XIAOTAI_OK);
    CHECK(frame.kind == XIAOTAI_CLOUD_PROTOCOL_CALL_REJECT && !strcmp(frame.u.call.reason, "busy"));
    round_trip(&frame, "{\"type\":\"call.reject\",\"session\":0,\"reason\":\"busy\"}");
    CHECK(parse("{\"type\":\"call.reject\",\"session\":3}", &frame) == XIAOTAI_OK && !frame.u.call.reason[0]);
    round_trip(&frame, "{\"type\":\"call.reject\",\"session\":3}");

    /* A peer of every UTF-8 escape decodes; the hangup takes no peer. */
    CHECK(parse("{\"type\":\"call.incoming\",\"session\":1,\"peer\":\"\\u5c0f\\u94b0 \\\"A\\\"\"}", &frame) ==
          XIAOTAI_OK);
    CHECK(!strcmp(frame.u.call.peer, "\xE5\xB0\x8F\xE9\x92\xB0 \"A\""));
    round_trip(&frame, NULL);
    CHECK(parse("{\"type\":\"call.hangup\",\"session\":2,\"peer\":\"ignored\"}", &frame) == XIAOTAI_OK);
    CHECK(frame.kind == XIAOTAI_CLOUD_PROTOCOL_CALL_HANGUP && frame.u.call.peer[0] == '\0');
    round_trip(&frame, "{\"type\":\"call.hangup\",\"session\":2}");

    /* Missing and mistyped members, out-of-range sessions. */
    refused("{\"type\":\"call.accept\"}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"call.accept\",\"session\":\"7\"}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"call.accept\",\"session\":-1}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"call.accept\",\"session\":4294967296}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"call.accept\",\"session\":1.5}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"call.accept\",\"session\":1e3}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"call.accept\",\"session\":null}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"call.incoming\",\"session\":1}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"call.incoming\",\"session\":1,\"peer\":\"\"}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"call.incoming\",\"session\":1,\"peer\":42}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"call.reject\",\"session\":1,\"reason\":false}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"call.incoming\",\"session\":1,\"peer\":\"a\\u0000b\"}", XIAOTAI_ERR_INVALID_ARG);

    /* A peer of 47 bytes fits, of 48 it does not. */
    char text[160], peer[64];
    memset(peer, 'p', 47);
    peer[47] = '\0';
    snprintf(text, sizeof text, "{\"type\":\"call.incoming\",\"session\":1,\"peer\":\"%s\"}", peer);
    CHECK(parse(text, &frame) == XIAOTAI_OK && strlen(frame.u.call.peer) == 47U);
    round_trip(&frame, text);
    memset(peer, 'p', 48);
    peer[48] = '\0';
    snprintf(text, sizeof text, "{\"type\":\"call.incoming\",\"session\":1,\"peer\":\"%s\"}", peer);
    refused(text, XIAOTAI_ERR_INVALID_SIZE);
    memset(peer, 'r', 32);
    peer[32] = '\0';
    snprintf(text, sizeof text, "{\"type\":\"call.reject\",\"session\":1,\"reason\":\"%s\"}", peer);
    refused(text, XIAOTAI_ERR_INVALID_SIZE);
}

static void emotions(void)
{
    static const char *const words[] = {"中性", "开心", "兴奋", "温和", "安慰", "思考", "惊讶", "严肃", "困倦", "困惑"};
    static const char *const names[] = {"neutral",  "happy",     "excited", "gentle", "comfort",
                                        "thinking", "surprised", "serious", "sleepy", "confused"};
    CHECK(sizeof words / sizeof words[0] == XIAOTAI_CLOUD_PROTOCOL_EMOTIONS);
    for (size_t i = 0; i < XIAOTAI_CLOUD_PROTOCOL_EMOTIONS; ++i) {
        const xiaotai_cloud_protocol_emotion emotion = (xiaotai_cloud_protocol_emotion)(i + 1U);
        CHECK(!strcmp(xiaotai_cloud_protocol_emotion_word(emotion), words[i]));
        CHECK(!strcmp(xiaotai_cloud_protocol_emotion_name(emotion), names[i]));
        CHECK(xiaotai_cloud_protocol_emotion_find(words[i]) == emotion);
        CHECK(xiaotai_cloud_protocol_emotion_find(names[i]) == emotion);
        /* Each word in a caption, written back as the service's word. */
        char text[160];
        snprintf(text, sizeof text, "{\"type\":\"ai.caption\",\"text\":\"ok\",\"is_final\":true,\"emotion\":\"%s\"}",
                 names[i]);
        xiaotai_cloud_protocol_frame frame;
        CHECK(parse(text, &frame) == XIAOTAI_OK && frame.u.caption.emotion == emotion);
        snprintf(text, sizeof text,
                 "{\"type\":\"ai.caption\",\"caption_type\":1,\"text\":\"ok\",\"is_final\":true,\"emotion\":\"%s\"}",
                 words[i]);
        round_trip(&frame, text);
    }
    CHECK(xiaotai_cloud_protocol_emotion_find(NULL) == XIAOTAI_CLOUD_PROTOCOL_EMOTION_NONE);
    CHECK(xiaotai_cloud_protocol_emotion_find("") == XIAOTAI_CLOUD_PROTOCOL_EMOTION_NONE);
    CHECK(xiaotai_cloud_protocol_emotion_find("Happy") == XIAOTAI_CLOUD_PROTOCOL_EMOTION_NONE);
    CHECK(xiaotai_cloud_protocol_emotion_find("开心 ") == XIAOTAI_CLOUD_PROTOCOL_EMOTION_NONE);
    CHECK(xiaotai_cloud_protocol_emotion_name(XIAOTAI_CLOUD_PROTOCOL_EMOTION_NONE) == NULL);
    CHECK(xiaotai_cloud_protocol_emotion_word((xiaotai_cloud_protocol_emotion)11) == NULL);
}

static void captions(void)
{
    xiaotai_cloud_protocol_frame frame;
    CHECK(parse("{\"type\":\"ai.caption\",\"caption_type\":1,\"text\":\"How can I help?\",\"is_final\":true}",
                &frame) == XIAOTAI_OK);
    CHECK(frame.kind == XIAOTAI_CLOUD_PROTOCOL_AI_CAPTION && frame.u.caption.ai && frame.u.caption.final);
    CHECK(frame.u.caption.emotion == XIAOTAI_CLOUD_PROTOCOL_EMOTION_NONE && !strcmp(frame.u.caption.text, "How can I help?"));
    round_trip(&frame, "{\"type\":\"ai.caption\",\"caption_type\":1,\"text\":\"How can I help?\",\"is_final\":true}");
    /* The user's words; a part of a sentence; an empty emotion is none. */
    CHECK(parse("{\"type\":\"ai.caption\",\"caption_type\":0,\"text\":\"\\u4f60\\u597d\",\"is_final\":false,"
                "\"emotion\":\"\"}",
                &frame) == XIAOTAI_OK);
    CHECK(!frame.u.caption.ai && !frame.u.caption.final && !strcmp(frame.u.caption.text, "你好"));
    round_trip(&frame, "{\"type\":\"ai.caption\",\"caption_type\":0,\"text\":\"你好\",\"is_final\":false}");

    refused("{\"type\":\"ai.caption\",\"is_final\":true}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"ai.caption\",\"text\":\"\",\"is_final\":true}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"ai.caption\",\"text\":\"hi\"}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"ai.caption\",\"text\":\"hi\",\"is_final\":1}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"ai.caption\",\"text\":\"hi\",\"is_final\":\"true\"}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"ai.caption\",\"text\":[\"hi\"],\"is_final\":true}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"ai.caption\",\"caption_type\":2,\"text\":\"hi\",\"is_final\":true}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"ai.caption\",\"text\":\"hi\",\"is_final\":true,\"emotion\":\"愤怒\"}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"ai.caption\",\"text\":\"hi\",\"is_final\":true,\"emotion\":7}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"ai.caption\",\"text\":\"hi\",\"is_final\":true,\"emotion\":\"averyveryverylongword\"}",
            XIAOTAI_ERR_INVALID_ARG);

    /* 255 bytes of text fit; 256 do not. */
    char text[400], body[300];
    memset(body, 'x', 255);
    body[255] = '\0';
    snprintf(text, sizeof text, "{\"type\":\"ai.caption\",\"text\":\"%s\",\"is_final\":true}", body);
    CHECK(parse(text, &frame) == XIAOTAI_OK && strlen(frame.u.caption.text) == 255U);
    round_trip(&frame, NULL);
    memset(body, 'x', 256);
    body[256] = '\0';
    snprintf(text, sizeof text, "{\"type\":\"ai.caption\",\"text\":\"%s\",\"is_final\":true}", body);
    refused(text, XIAOTAI_ERR_INVALID_SIZE);

    /* A caption of control characters escapes past a frame: not written. */
    memset(&frame, 0, sizeof frame);
    frame.kind = XIAOTAI_CLOUD_PROTOCOL_AI_CAPTION;
    memset(frame.u.caption.text, 0x01, 255);
    char out[XIAOTAI_CLOUD_PROTOCOL_FRAME_MAX * 2U];
    size_t length = 99;
    CHECK(xiaotai_cloud_protocol_write(&frame, out, sizeof out, &length) == XIAOTAI_ERR_INVALID_SIZE);
    CHECK(out[0] == '\0' && length == 0U);
}

static void profiles(void)
{
    xiaotai_cloud_protocol_frame frame;
    const char *full = "{\"type\":\"device.profile\",\"hardware\":{\"chip_model\":\"esp32p4\",\"board_model\":\"p4-board\","
                       "\"hw_rev\":\"v3\"},\"firmware_family\":\"xiaotai\",\"firmware_version\":\"3.0.0\","
                       "\"build_number\":3}";
    CHECK(parse(full, &frame) == XIAOTAI_OK);
    const xiaotai_cloud_protocol_profile *p = &frame.u.profile;
    CHECK(frame.kind == XIAOTAI_CLOUD_PROTOCOL_DEVICE_PROFILE && !strcmp(p->chip_model, "esp32p4"));
    CHECK(!strcmp(p->board_model, "p4-board") && !strcmp(p->hw_rev, "v3") && !strcmp(p->firmware_family, "xiaotai"));
    CHECK(!strcmp(p->firmware_version, "3.0.0") && p->has_build && p->build_number == 3U);
    round_trip(&frame, full);
    /* Servers from before hw_rev, firmware_family and build_number: the lean document. */
    const char *lean = "{\"type\":\"device.profile\",\"hardware\":{\"chip_model\":\"esp32s31\",\"board_model\":\"b\"},"
                       "\"firmware_version\":\"0.5.5\"}";
    CHECK(parse(lean, &frame) == XIAOTAI_OK && !p->has_build && !p->hw_rev[0] && !p->firmware_family[0]);
    round_trip(&frame, lean);

    refused("{\"type\":\"device.profile\",\"firmware_version\":\"1.0.0\"}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"device.profile\",\"hardware\":[],\"firmware_version\":\"1.0.0\"}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"device.profile\",\"hardware\":{\"chip_model\":\"c\"},\"firmware_version\":\"1.0.0\"}",
            XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"device.profile\",\"hardware\":{\"chip_model\":\"c\",\"board_model\":\"b\"}}",
            XIAOTAI_ERR_INVALID_ARG);
    /* The version goes as its core, the build beside it. */
    refused("{\"type\":\"device.profile\",\"hardware\":{\"chip_model\":\"c\",\"board_model\":\"b\"},"
            "\"firmware_version\":\"1.0.0-rc.2\"}",
            XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"device.profile\",\"hardware\":{\"chip_model\":\"c\",\"board_model\":\"b\"},"
            "\"firmware_version\":\"1.0\"}",
            XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"device.profile\",\"hardware\":{\"chip_model\":\"c\",\"board_model\":\"b\"},"
            "\"firmware_version\":\"1.0.0\",\"build_number\":1001}",
            XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"device.profile\",\"hardware\":{\"chip_model\":\"c\",\"board_model\":\"b\",\"hw_rev\":1},"
            "\"firmware_version\":\"1.0.0\"}",
            XIAOTAI_ERR_INVALID_ARG);

    /* The writer refuses what the reader would. */
    char out[XIAOTAI_CLOUD_PROTOCOL_FRAME_MAX];
    CHECK(parse(full, &frame) == XIAOTAI_OK);
    strcpy(frame.u.profile.firmware_version, "3.0.0-dev");
    CHECK(xiaotai_cloud_protocol_write(&frame, out, sizeof out, NULL) == XIAOTAI_ERR_INVALID_ARG && !out[0]);
    CHECK(parse(full, &frame) == XIAOTAI_OK);
    frame.u.profile.board_model[0] = '\0';
    CHECK(xiaotai_cloud_protocol_write(&frame, out, sizeof out, NULL) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(parse(full, &frame) == XIAOTAI_OK);
    memset(frame.u.profile.hw_rev, 'h', sizeof frame.u.profile.hw_rev);
    CHECK(xiaotai_cloud_protocol_write(&frame, out, sizeof out, NULL) == XIAOTAI_ERR_INVALID_ARG);
    /* Too small a buffer: nothing half-written. */
    CHECK(parse(full, &frame) == XIAOTAI_OK);
    size_t length = 1;
    CHECK(xiaotai_cloud_protocol_write(&frame, out, 40, &length) == XIAOTAI_ERR_INVALID_SIZE && !out[0] && !length);
}

static void versions(void)
{
    static const struct {
        const char *text, *core;
        uint32_t build;
    } good[] = {
        {"1.2.3", "1.2.3", XIAOTAI_CLOUD_PROTOCOL_BUILD_RELEASE}, {"0.5.5-rc.2", "0.5.5", 2},
        {"3.0.0-dev", "3.0.0", XIAOTAI_CLOUD_PROTOCOL_BUILD_DEV},  {"10.20.30-rc.999", "10.20.30", 999},
        {"99999.0.0", "99999.0.0", XIAOTAI_CLOUD_PROTOCOL_BUILD_RELEASE},
    };
    char core[XIAOTAI_CLOUD_PROTOCOL_VERSION_MAX];
    uint32_t build = 0;
    for (size_t i = 0; i < sizeof good / sizeof good[0]; ++i) {
        CHECK(xiaotai_cloud_protocol_version(good[i].text, core, sizeof core, &build) == XIAOTAI_OK);
        CHECK(!strcmp(core, good[i].core) && build == good[i].build);
    }
    static const char *const bad[] = {"",         "1",         "1.2",      "1.2.3.4",   "01.2.3",    "1.2.3-",
                                      "1.2.3-rc", "1.2.3-rc.", "1.2.3-rc.0", "1.2.3-rc.01", "1.2.3-rc.1000",
                                      "1.2.3+b",  "v1.2.3",    "1.2.3 ",   "100000.0.0", "1..3",      "1.2.3-DEV"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        strcpy(core, "dirty");
        if (xiaotai_cloud_protocol_version(bad[i], core, sizeof core, &build) != XIAOTAI_ERR_INVALID_ARG || core[0]) {
            fprintf(stderr, "version %s was taken\n", bad[i]);
            exit(1);
        }
    }
    CHECK(xiaotai_cloud_protocol_version("1.2.3", core, 8, &build) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_cloud_protocol_version(NULL, core, sizeof core, &build) == XIAOTAI_ERR_INVALID_ARG);
}

/* A profile filled from the build's own facts carries the real version and
 * its build number; anything that is not a real value is refused whole. */
static void filled(void)
{
    xiaotai_cloud_protocol_frame frame;
    CHECK(xiaotai_cloud_protocol_profile_fill(&frame, "3.0.0-dev", "esp32p4", "waveshare-esp32-p4-wifi6-touch-lcd-3-5", "rev3", "xiaotai") ==
          XIAOTAI_OK);
    round_trip(&frame, "{\"type\":\"device.profile\",\"hardware\":{\"chip_model\":\"esp32p4\","
                       "\"board_model\":\"waveshare-esp32-p4-wifi6-touch-lcd-3-5\",\"hw_rev\":\"rev3\"},\"firmware_family\":"
                       "\"xiaotai\",\"firmware_version\":\"3.0.0\",\"build_number\":0}");
    CHECK(xiaotai_cloud_protocol_profile_fill(&frame, "3.0.0-rc.2", "esp32s31", "b", NULL, NULL) == XIAOTAI_OK);
    round_trip(&frame, "{\"type\":\"device.profile\",\"hardware\":{\"chip_model\":\"esp32s31\","
                       "\"board_model\":\"b\"},\"firmware_version\":\"3.0.0\",\"build_number\":2}");
    CHECK(xiaotai_cloud_protocol_profile_fill(&frame, "3.1.4", "c", "b", "", "") == XIAOTAI_OK);
    CHECK(frame.u.profile.build_number == XIAOTAI_CLOUD_PROTOCOL_BUILD_RELEASE && frame.u.profile.has_build);
    char long_text[XIAOTAI_CLOUD_PROTOCOL_FIELD_MAX + 1U];
    memset(long_text, 'x', sizeof long_text - 1U);
    long_text[sizeof long_text - 1U] = '\0';
    static const struct {
        const char *version, *chip, *board, *rev;
    } bad[] = {
        {"host", "c", "b", NULL}, {NULL, "c", "b", NULL}, {"0.0.0-x", "c", "b", NULL}, {"3.0.0", "", "b", NULL},
        {"3.0.0", "c", NULL, NULL}, {"3.0.0", "c", "b", "\xff"},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        memset(&frame, 0xA5, sizeof frame);
        CHECK(xiaotai_cloud_protocol_profile_fill(&frame, bad[i].version, bad[i].chip, bad[i].board, bad[i].rev, NULL) ==
              XIAOTAI_ERR_INVALID_ARG);
        CHECK(cleared(&frame));
    }
    memset(&frame, 0xA5, sizeof frame);
    CHECK(xiaotai_cloud_protocol_profile_fill(&frame, "3.0.0", long_text, "b", NULL, NULL) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(cleared(&frame));
    CHECK(xiaotai_cloud_protocol_profile_fill(NULL, "3.0.0", "c", "b", NULL, NULL) == XIAOTAI_ERR_INVALID_ARG);
}

static void malformed(void)
{
    refused("", XIAOTAI_ERR_INVALID_ARG);
    refused("{", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"call.accept\",\"session\":1", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"call.accept\",\"session\":1,}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"call.accept\",\"session\":1} x", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"call.accept\",\"session\":1}{}", XIAOTAI_ERR_INVALID_ARG);
    refused("[\"call.accept\"]", XIAOTAI_ERR_INVALID_ARG);
    refused("\"call.accept\"", XIAOTAI_ERR_INVALID_ARG);
    refused("null", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"session\":1}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":7,\"session\":1}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"call.dial\",\"session\":1}", XIAOTAI_ERR_NOT_SUPPORTED);
    refused("{\"type\":\"CALL.ACCEPT\",\"session\":1}", XIAOTAI_ERR_NOT_SUPPORTED);
    refused("{\"type\":\"a.type.longer.than.any.of.ours\",\"session\":1}", XIAOTAI_ERR_NOT_SUPPORTED);
    refused("{\"type\":\"call.accept\",\"session\":1,\"x\":\"\x01\"}", XIAOTAI_ERR_INVALID_ARG);
    /* Malformed UTF-8 in a string the frame keeps: a lone lead byte, a stray
     * continuation, an overlong '/', a surrogate, past U+10FFFF. */
    refused("{\"type\":\"call.incoming\",\"session\":1,\"peer\":\"\xC3\"}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"call.incoming\",\"session\":1,\"peer\":\"a\x80\"}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"ai.caption\",\"text\":\"\xC0\xAF\",\"is_final\":true}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"ai.caption\",\"text\":\"\xED\xA0\x80\",\"is_final\":true}", XIAOTAI_ERR_INVALID_ARG);
    refused("{\"type\":\"ai.caption\",\"text\":\"\xF4\x90\x80\x80\",\"is_final\":true}", XIAOTAI_ERR_INVALID_ARG);
    xiaotai_cloud_protocol_frame emoji;
    CHECK(parse("{\"type\":\"ai.caption\",\"text\":\"\xF0\x9F\x98\x80\",\"is_final\":true}", &emoji) == XIAOTAI_OK);

    /* Too many values: 48 tokens is the table. */
    char text[XIAOTAI_CLOUD_PROTOCOL_FRAME_MAX + 64U];
    int used = snprintf(text, sizeof text, "{\"type\":\"call.accept\",\"session\":1,\"x\":[");
    for (int i = 0; i < 60; ++i) used += snprintf(text + used, sizeof text - (size_t)used, i ? ",%d" : "%d", i);
    snprintf(text + used, sizeof text - (size_t)used, "]}");
    refused(text, XIAOTAI_ERR_INVALID_SIZE);
    /* Too deep. */
    used = snprintf(text, sizeof text, "{\"type\":\"call.accept\",\"session\":1,\"x\":");
    for (int i = 0; i < 40; ++i) text[used++] = '[';
    for (int i = 0; i < 40; ++i) text[used++] = ']';
    snprintf(text + used, sizeof text - (size_t)used, "}");
    refused(text, XIAOTAI_ERR_INVALID_SIZE);
    /* Exactly XIAOTAI_CLOUD_PROTOCOL_FRAME_MAX bytes parse; one more does not. */
    used = snprintf(text, sizeof text, "{\"type\":\"call.accept\",\"session\":1,\"pad\":\"");
    const int pad = (int)XIAOTAI_CLOUD_PROTOCOL_FRAME_MAX - used - 2;
    memset(text + used, 'p', (size_t)pad);
    snprintf(text + used + pad, sizeof text - (size_t)(used + pad), "\"}");
    CHECK(strlen(text) == XIAOTAI_CLOUD_PROTOCOL_FRAME_MAX);
    xiaotai_cloud_protocol_frame frame;
    CHECK(parse(text, &frame) == XIAOTAI_OK && frame.kind == XIAOTAI_CLOUD_PROTOCOL_CALL_ACCEPT);
    memmove(text + 1, text, strlen(text) + 1U);
    text[0] = ' ';
    refused(text, XIAOTAI_ERR_INVALID_SIZE);

    /* Arguments. */
    CHECK(xiaotai_cloud_protocol_parse("{}", 2, NULL) == XIAOTAI_ERR_INVALID_ARG);
    memset(&frame, 0x5A, sizeof frame);
    CHECK(xiaotai_cloud_protocol_parse(NULL, 0, &frame) == XIAOTAI_ERR_INVALID_ARG && cleared(&frame));
    char out[8];
    memset(&frame, 0, sizeof frame);
    CHECK(xiaotai_cloud_protocol_write(&frame, out, sizeof out, NULL) == XIAOTAI_ERR_INVALID_ARG);
    frame.kind = (xiaotai_cloud_protocol_kind)99;
    CHECK(xiaotai_cloud_protocol_write(&frame, out, sizeof out, NULL) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_cloud_protocol_write(NULL, out, sizeof out, NULL) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_cloud_protocol_write(&frame, NULL, 0, NULL) == XIAOTAI_ERR_INVALID_ARG);
    frame.kind = XIAOTAI_CLOUD_PROTOCOL_CALL_INCOMING;
    CHECK(xiaotai_cloud_protocol_write(&frame, out, sizeof out, NULL) == XIAOTAI_ERR_INVALID_ARG); /* empty peer */
    CHECK(!strcmp(xiaotai_cloud_protocol_kind_name(XIAOTAI_CLOUD_PROTOCOL_AI_CAPTION), "ai.caption"));
    CHECK(xiaotai_cloud_protocol_kind_name(XIAOTAI_CLOUD_PROTOCOL_NONE) == NULL);
    CHECK(xiaotai_cloud_protocol_kind_name((xiaotai_cloud_protocol_kind)99) == NULL);
}

int main(void)
{
    refused("{\"type\":\"call.incoming\",\"session\":0,\"peer\":\"a\\u0000b\"}", XIAOTAI_ERR_INVALID_ARG);
    xiaotai_cloud_protocol_frame bad = {.kind = XIAOTAI_CLOUD_PROTOCOL_CALL_INCOMING};
    strcpy(bad.u.call.peer, "\xff");
    char buffer[128];
    CHECK(xiaotai_cloud_protocol_write(&bad, buffer, sizeof buffer, NULL) == XIAOTAI_ERR_INVALID_ARG);
    calls();
    emotions();
    captions();
    profiles();
    versions();
    filled();
    malformed();
    printf("core_protocol: all checks passed, %u malformed frames refused\n", s_refused);
    return 0;
}
