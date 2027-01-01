// SPDX-License-Identifier: MIT
#pragma once
/* The production requests and the standalone replay use identical codecs. */
#include "cloud_internal.h"
#include "cloud_contact_entry.h"
#include "xiaotai/json.h"
#include <stdio.h>

/* Profile, outgoing request and late-ring guard share one interval. */
#if defined(XIAOTAI_PRODUCT_RING_TIMEOUT_S) && XIAOTAI_PRODUCT_RING_TIMEOUT_S > 0
#define CLOUD_RING_TIMEOUT_S XIAOTAI_PRODUCT_RING_TIMEOUT_S
#else
#define CLOUD_RING_TIMEOUT_S 30
#endif

#if XIAOTAI_FEATURE_AI_TALK
xiaotai_err_t cloud_decode_ai(const char *body, size_t size, xiaotai_api_ai_t *out);
#endif

static size_t decimal_length(const char *text)
{
    size_t n = 0;
    while (text[n] >= '0' && text[n] <= '9')
        ++n;
    return n;
}

typedef struct {
    xiaotai_api_result_t result;
    const char *failed_field;
    char json[2304], body[8192];
    xiaotai_json_token_t tokens[128];
    xiaotai_json_doc_t doc;
} Request;
static bool version(char *v, unsigned *build)
{
    char *p = v;
    for (int part = 0; part < 3; part++) {
        if (part && *p++ != '.')
            return false;
        size_t n = decimal_length(p);
        if (!n || n > 5 || (n > 1 && *p == '0'))
            return false;
        p += n;
    }
    *build = 1000;
    if (!strcmp(p, "-dev"))
        *build = 0;
    else if (*p) {
        if (strncmp(p, "-rc.", 4) || p[4] == '0' || !p[4] || strlen(p + 4) > 3)
            return false;
        *build = 0;
        for (char *q = p + 4; *q; q++) {
            if (*q < '0' || *q > '9')
                return false;
            *build = 10 * (*build) + (*q - '0');
        }
    }
    *p = 0;
    return true;
}

static bool video_layout(xiaotai_json_writer_t *w, xiaotai_cloud_service_video_layout layout)
{
    unsigned rotation = layout.camera_rotation_deg;
    if (rotation != 90 && rotation != 180 && rotation != 270) rotation = 0;
    double width = layout.up_width, height = layout.up_height;
    if (!width || !height) {
        width = 4;
        height = 3;
    }
    double ratio = rotation == 90 || rotation == 270 ? height / width : width / height;
    /* At most five integer digits. Keep the decimal point locale independent
     * and avoid requiring floating-point printf support on the device. */
    uint64_t scaled = (uint64_t)(ratio * 1e10 + 0.5);
    char number[18];
    int len = snprintf(number, sizeof number, "%u.%010llu", (unsigned)(scaled / 10000000000ULL),
                       (unsigned long long)(scaled % 10000000000ULL));
    if (len <= 0 || (size_t)len >= sizeof number) return false;
    while (len && number[len - 1] == '0') --len;
    if (len && number[len - 1] == '.') --len;
    xiaotai_json_put_raw(w, "aspect_ratio", number, len);
    xiaotai_json_put_int(w, "camera_rotation", rotation);
    xiaotai_json_put_string(w, "object_fit", "contain");
    return true;
}

static bool scene(xiaotai_json_writer_t *w, const char *name, xiaotai_cloud_service_profile_scene value,
                  xiaotai_cloud_service_video_layout layout, const xiaotai_cloud_service_profile_fields *voip)
{
    const char *keys[] = {"up_audio_mt", "down_audio_mt", "up_video_mt", "down_video_mt"};
#define CODEC(name) XIAOTAI_CLOUD_SERVICE_CODEC_##name
    const char *codec[] = {
        [CODEC(NONE)] = "none", [CODEC(PCMA)] = "alaw", [CODEC(H264)] = "h264", [CODEC(MJPEG)] = "mjpeg"};
    uint8_t fields[] = {value.up_audio, value.down_audio, value.up_video, value.down_video};
    if (value.op > XIAOTAI_CLOUD_SERVICE_PROFILE_REPLACE ||
        (unsigned)layout.video_res_mode > XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_FILL_SCREEN)
        return false;
    bool replace = value.op == XIAOTAI_CLOUD_SERVICE_PROFILE_REPLACE;
    if (replace != !!(fields[0] | fields[1] | fields[2] | fields[3])) return false;
    if (!value.op) return true;
    xiaotai_json_object_begin(w, name);
    for (unsigned i = 0; i < 4; ++i) {
        unsigned c = fields[i];
        if (!c) continue;
        const uint8_t bits = xiaotai_cloud_service_video_bits(c);
        if (i < 2 ? c > CODEC(PCMA) : c != CODEC(NONE) && (!bits || (voip && c > CODEC(MJPEG))))
            return false;
        if (voip) {
            xiaotai_json_put_string(w, keys[i], codec[c]);
            continue;
        }
        xiaotai_json_array_begin(w, keys[i]);
        if (c == CODEC(PCMA)) {
            xiaotai_json_put_string(w, NULL, codec[c]);
        } else if (c == CODEC(MJPEG_THEN_H264)) {
            xiaotai_json_put_string(w, NULL, "mjpeg");
            xiaotai_json_put_string(w, NULL, "h264");
        } else {
            if (bits & XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_H265) xiaotai_json_put_string(w, NULL, "h265");
            if (bits & XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_H264) xiaotai_json_put_string(w, NULL, "h264");
            if (bits & XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_MJPEG) xiaotai_json_put_string(w, NULL, "mjpeg");
        }
        xiaotai_json_array_end(w);
    }
    if (value.up_audio == CODEC(PCMA) || value.down_audio == CODEC(PCMA)) {
        xiaotai_json_put_int(w, "audio_rate", 8000);
        xiaotai_json_put_int(w, "audio_channels", 1);
    }
#if XIAOTAI_FEATURE_LIVE_VIEW
    if (replace && !strcmp(name, "stream")) {
        xiaotai_json_put_int(w, "up_audio_streamid", 10);
        xiaotai_json_put_int(w, "down_audio_streamid", 14);
        if (value.up_video > CODEC(NONE)) xiaotai_json_put_int(w, "up_video_streamid", 11);
    }
#endif
    if (replace && value.up_video > CODEC(NONE) && layout.has_video_layout && !video_layout(w, layout))
        return false;
    bool voip_downlink = replace && voip && value.down_video > CODEC(NONE);
    if (voip_downlink && layout.has_down_video_rotation) {
        unsigned down_rot = layout.down_video_rotation_deg;
        if (down_rot != 90U && down_rot != 180U && down_rot != 270U) down_rot = 0U;
        xiaotai_json_put_int(w, "down_video_rotation", down_rot);
    }
    if (replace && (value.up_video > CODEC(NONE) || value.down_video > CODEC(NONE)) && layout.has_mirror) {
        xiaotai_json_put_bool(w, "hor_mirror", layout.hor_mirror);
        xiaotai_json_put_bool(w, "vert_mirror", layout.vert_mirror);
    }
    if (voip_downlink && layout.video_res_mode != XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_NONE) {
        const char *mode_text = layout.video_res_mode == XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_FILL_SCREEN
                                    ? "fill_screen"
                                    : "fit_screen";
        xiaotai_json_put_string(w, "video_res_mode", mode_text);
    }
#if XIAOTAI_FEATURE_WECHAT
    if (replace && voip) {
        xiaotai_json_put_int(w, "calling_timeout_sec", CLOUD_RING_TIMEOUT_S);
        if (voip->screen_width && voip->screen_height) {
            xiaotai_json_put_int(w, "screen_width", voip->screen_width);
            xiaotai_json_put_int(w, "screen_height", voip->screen_height);
        }
    }
#endif
#undef CODEC
    xiaotai_json_object_end(w);
    return true;
}

static xiaotai_err_t submit_profile(const xiaotai_api_t *api, const char *base, const char *token,
                                    const xiaotai_cloud_service_profile_fields *f, Request *r, size_t *out_len)
{
    if (!f)
        return XIAOTAI_ERR_INVALID_ARG;
    const char *values[] = {f->version, f->chip, f->board, f->hw_rev, f->family};
    for (unsigned i = 0; i < 5; i++) {
        xiaotai_err_t e = field(values[i], i ? 48 : 24, i < 3);
        if (e)
            return e;
        if (!cloud_utf8(values[i]))
            return XIAOTAI_ERR_INVALID_ARG;
    }
    char core[24];
    strcpy(core, f->version);
    unsigned build;
    if (!version(core, &build))
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_json_writer_t w;
    xiaotai_json_writer_init(&w, r->json, sizeof r->json);
    xiaotai_json_object_begin(&w, NULL);
    xiaotai_json_object_begin(&w, "hardware");
    xiaotai_json_put_string(&w, "chip_model", f->chip);
    xiaotai_json_put_string(&w, "board_model", f->board);
    if (*f->hw_rev)
        xiaotai_json_put_string(&w, "hw_rev", f->hw_rev);
    xiaotai_json_object_end(&w);
    if (*f->family)
        xiaotai_json_put_string(&w, "firmware_family", f->family);
    xiaotai_json_put_string(&w, "firmware_version", core);
    if (f->build_number) build = f->build_number;
    if (build) xiaotai_json_put_int(&w, "build_number", build);
    bool profiles = (XIAOTAI_FEATURE_LIVE_VIEW && f->stream.op) ||
                    (CLOUD_DEVICE_CALL && f->call.op) || (XIAOTAI_FEATURE_WECHAT && f->voip.op);
    if (profiles) xiaotai_json_object_begin(&w, "profiles");
    if ((XIAOTAI_FEATURE_LIVE_VIEW && !scene(&w, "stream", f->stream, f->stream_layout, NULL)) ||
        (CLOUD_DEVICE_CALL && !scene(&w, "call", f->call, f->call_layout, NULL)) ||
        (XIAOTAI_FEATURE_WECHAT && !scene(&w, "voip", f->voip, f->voip_layout, f)))
        return XIAOTAI_ERR_INVALID_ARG;
    if (profiles) xiaotai_json_object_end(&w);
    xiaotai_json_object_end(&w);
    size_t len;
    xiaotai_err_t e = xiaotai_json_writer_end(&w, &len);
    if (e)
        return e;
    if (out_len)
        *out_len = len;
    return xiaotai_api_profile(api, base, token, r->json, len, &r->result);
}

typedef xiaotai_cloud_service_contact Contact;
typedef xiaotai_cloud_service_contact_stats ContactStats;

static bool contact(const xiaotai_json_doc_t *doc, int item, Contact *c)
{
    const xiaotai_json_token_t *token = &doc->tokens[item];
    xiaotai_json_view_t view;
    return token->type == XIAOTAI_JSON_OBJECT &&
           !xiaotai_json_view_parse(doc->text + token->start, token->end - token->start, NULL, &view) &&
           cloud_contact_entry(view, c);
}

#if XIAOTAI_FEATURE_WECHAT
static void fill_voip_contact(const xiaotai_json_doc_t *doc, int item, const Contact *c,
                              xiaotai_cloud_service_voip_contact *dst)
{
    memset(dst, 0, sizeof *dst);
    strcpy(dst->name, c->name);
    const char *keys[] = {"wx_app_id", "wx_model_id", "wx_user_openid"};
    char *values[] = {dst->wx_app_id, dst->wx_model_id, dst->wx_user_openid};
    for (unsigned k = 0; k < 3; ++k) {
        int index = xiaotai_json_get(doc, item, keys[k]);
        if (k == 2 && (index < 0 || doc->tokens[index].type == XIAOTAI_JSON_NULL ||
                       xiaotai_json_equals(doc, index, "")))
            strcpy(values[k], c->id);
        else if (xiaotai_json_string(doc, index, values[k], 65, NULL) || !cloud_utf8(values[k]))
            memset(values[k], 0, 65);
    }
}
#endif

static xiaotai_err_t read_contacts_full(const xiaotai_json_doc_t *doc, Contact *items, size_t cap,
                                        ContactStats *stats, uint16_t *wx_tokens)
{
#if !XIAOTAI_FEATURE_WECHAT
    (void)wx_tokens;
#endif
    int64_t code;
    int list = xiaotai_json_find(doc, 0, "data.contacts");
    if (xiaotai_json_int(doc, xiaotai_json_get(doc, 0, "code"), &code) || (code != 200 && code != 0) ||
        list < 0 || doc->tokens[list].type != XIAOTAI_JSON_ARRAY)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    for (size_t i = 0;; i++) {
        int item = xiaotai_json_at(doc, list, i);
        if (item < 0)
            break;
        Contact c = {.id = ""};
        bool valid = contact(doc, item, &c);
        for (size_t j = 0; valid && j < stats->count; j++)
            if (c.source == items[j].source && !strcmp(c.id, items[j].id))
                valid = false;
        if (!valid) {
            ++stats->skipped;
            continue;
        }
        if (c.source == XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE)
            ++stats->devices;
#if XIAOTAI_FEATURE_WECHAT
        else {
            if (wx_tokens && stats->wechat < CLOUD_WECHAT_CACHE_CAP)
                wx_tokens[stats->wechat] = (uint16_t)item;
            if (!stats->wechat++) {
                stats->has_first_wechat = true;
                fill_voip_contact(doc, item, &c, &stats->first_wechat);
            }
        }
#endif
        if (stats->count < cap)
            items[stats->count++] = c;
        else
            ++stats->dropped;
    }
    return XIAOTAI_OK;
}

static inline xiaotai_err_t read_contacts(const xiaotai_json_doc_t *doc, Contact *items, size_t cap,
                                          ContactStats *stats)
{
    return read_contacts_full(doc, items, cap, stats, NULL);
}
