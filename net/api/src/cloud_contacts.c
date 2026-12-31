// SPDX-License-Identifier: MIT
#include "cloud_contact_entry.h"

static void increment(uint16_t *value)
{
    if (*value < UINT16_MAX) ++*value;
}

static bool stored(const xiaotai_cloud_contacts *list, const xiaotai_cloud_service_contact *item)
{
    for (size_t i = 0; i < list->count; ++i)
        if (list->items[i].source == item->source && !strcmp(list->items[i].id, item->id)) return true;
    return false;
}

xiaotai_err_t xiaotai_cloud_contacts_decode(const char *text, size_t length,
                                            xiaotai_cloud_service_contact *storage, size_t capacity,
                                            xiaotai_cloud_contacts *out)
{
    if (out) memset(out, 0, sizeof *out);
    if (!text || !storage || !capacity || !out) return XIAOTAI_ERR_INVALID_ARG;
    if (capacity > UINT16_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    xiaotai_json_view_t root, status, data, contacts, item;
    xiaotai_err_t err = xiaotai_json_view_parse(text, length, NULL, &root);
    if (err == XIAOTAI_ERR_INVALID_SIZE) return err;
    int64_t code;
    if (err || !xiaotai_json_view_get(&root, "code", &status) || xiaotai_json_view_int(&status, &code) ||
        (code != 200 && code != 0) || !xiaotai_json_view_get(&root, "data", &data) ||
        !xiaotai_json_view_get(&data, "contacts", &contacts) || contacts.type != XIAOTAI_JSON_ARRAY)
        return XIAOTAI_ERR_INVALID_RESPONSE;

    out->items = storage;
    xiaotai_json_view_iter_t iter;
    xiaotai_json_view_iter(&contacts, &iter);
    while (xiaotai_json_view_next(&iter, NULL, &item)) {
        xiaotai_cloud_service_contact entry = {.source = 0};
        if (!cloud_contact_entry(item, &entry) || stored(out, &entry)) {
            increment(&out->skipped);
            continue;
        }
        increment(entry.source == XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE ? &out->devices : &out->wechat);
        if (out->count < capacity) storage[out->count++] = entry;
        else increment(&out->dropped);
    }
    return XIAOTAI_OK;
}
