// SPDX-License-Identifier: MIT
#pragma once
/* The production requests and the standalone replay use identical codecs. */
#include "cloud_internal.h"
#include "xiaotai/json.h"

static size_t decimal_length(const char *text)
{
    size_t n = 0;
    while (text[n] >= '0' && text[n] <= '9')
        ++n;
    return n;
}

typedef struct {
    char json[2048], body[8192];
    xiaotai_json_token_t tokens[128];
    xiaotai_json_doc_t doc;
} Request;
static bool utf8(const char *text)
{
    const unsigned char *p = (const unsigned char *)text;
    while (*p) {
        unsigned c = *p++;
        if (c < 128)
            continue;
        if (c < 194 || c > 244 || (c == 224 && *p < 160) || (c == 237 && *p >= 160) || (c == 240 && *p < 144) ||
            (c == 244 && *p >= 144))
            return false;
        for (unsigned n = c < 224 ? 1 : c < 240 ? 2 : 3; n; n--)
            if ((*p++ & 192) != 128)
                return false;
    }
    return true;
}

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
        if (!utf8(values[i]))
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
    xiaotai_json_put_string(&w, "type", "device.profile");
    xiaotai_json_object_begin(&w, "hardware");
    xiaotai_json_put_string(&w, "chip_model", f->chip);
    xiaotai_json_put_string(&w, "board_model", f->board);
    if (*f->hw_rev)
        xiaotai_json_put_string(&w, "hw_rev", f->hw_rev);
    xiaotai_json_object_end(&w);
    if (*f->family)
        xiaotai_json_put_string(&w, "firmware_family", f->family);
    xiaotai_json_put_string(&w, "firmware_version", core);
    xiaotai_json_put_int(&w, "build_number", build);
    xiaotai_json_object_end(&w);
    size_t len;
    xiaotai_err_t e = xiaotai_json_writer_end(&w, &len);
    if (e)
        return e;
    if (out_len)
        *out_len = len;
    return xiaotai_api_profile(api, base, token, r->json, len, NULL);
}

typedef xiaotai_cloud_service_contact Contact;
typedef xiaotai_cloud_service_contact_stats ContactStats;

static bool contact(const xiaotai_json_doc_t *doc, int item, Contact *c)
{
    int type = xiaotai_json_get(doc, item, "type");
    if (xiaotai_json_equals(doc, type, "device"))
        c->source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE;
    else if (xiaotai_json_equals(doc, type, "voip"))
        c->source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT;
    else
        return false;
    if (xiaotai_json_string(doc, xiaotai_json_get(doc, item, "device_id"), c->id, sizeof c->id, NULL) ||
        !*c->id || !utf8(c->id))
        return false;
    int number = xiaotai_json_get(doc, item, "number");
    if (number >= 0) {
        if (xiaotai_json_string(doc, number, c->number, sizeof c->number, NULL))
            return false;
        const char *digits = c->number + (c->number[0] == '+');
        if (!*digits || digits[decimal_length(digits)])
            return false;
    }
    const char *names[] = {"remark", "name", "device_name"};
    for (size_t i = 0; i < 3; ++i) {
        char name[257];
        size_t len;
        if (xiaotai_json_string(doc, xiaotai_json_get(doc, item, names[i]), name, sizeof name, &len) ||
            !len || !utf8(name))
            continue;
        if (len >= sizeof c->name) {
            len = sizeof c->name - 1;
            while (((unsigned char)name[len] & 0xc0) == 0x80)
                --len;
        }
        memcpy(c->name, name, len);
        break;
    }
    if (c->source == XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE)
        c->online_known = !xiaotai_json_bool(doc, xiaotai_json_get(doc, item, "online"), &c->online);
    return true;
}

static xiaotai_err_t read_contacts(const xiaotai_json_doc_t *doc, Contact *items, size_t cap,
                                   ContactStats *stats)
{
    int64_t code;
    int list = xiaotai_json_find(doc, 0, "data.contacts");
    if (xiaotai_json_int(doc, xiaotai_json_get(doc, 0, "code"), &code) || code != 200 || list < 0 ||
        doc->tokens[list].type != XIAOTAI_JSON_ARRAY)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    for (size_t i = 0;; i++) {
        int item = xiaotai_json_at(doc, list, i);
        if (item < 0)
            break;
        Contact c = {0};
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
        else
            ++stats->wechat;
        if (stats->count < cap)
            items[stats->count++] = c;
        else
            ++stats->dropped;
    }
    return XIAOTAI_OK;
}
