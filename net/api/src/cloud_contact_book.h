// SPDX-License-Identifier: MIT
#pragma once
#include "cloud_codec.h"

#if CLOUD_CONTACTS
/* Budget 8 KiB per maximum-capacity entry: even six wire bytes per
 * decoded byte of id, number and all three candidate names leave room for
 * escaped keys and the envelope. Bound pathological JSON separately (32
 * tokens per slot, versus 15 for seven scalar fields). Grow only on demand. */
enum { BOOK_INITIAL = 4096, BOOK_LIMIT = 256 * 8192, BOOK_TOKENS = 256 * 32 };
_Static_assert(BOOK_TOKENS <= SIZE_MAX / sizeof(xiaotai_json_token_t), "contact token size overflow");
typedef struct {
    xiaotai_api_t api;
    size_t used;
} BookReply;

static xiaotai_err_t append_book(void *ctx, const uint8_t *data, size_t size)
{
    BookReply *book = ctx;
    if (size > BOOK_LIMIT - book->used)
        return XIAOTAI_ERR_INVALID_SIZE;
    xiaotai_api_t *api = &book->api;
    size_t needed = book->used + size;
    if (needed > api->capacity) {
        size_t cap = api->capacity;
        while (cap < needed)
            cap *= 2; /* powers of two up to BOOK_LIMIT */
        char *next = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, cap);
        if (!next)
            return XIAOTAI_ERR_NO_MEM;
        memcpy(next, api->body, book->used);
        erase(api->body, book->used);
        xiaotai_mem_free(api->body);
        api->body = next;
        api->capacity = cap;
    }
    memcpy(api->body + book->used, data, size);
    book->used = needed;
    return XIAOTAI_OK;
}

/* Keep URL and authorization construction in api_contacts. This one GET
 * owns both sides of the reply buffer, so growth never requires a retry. */
static xiaotai_err_t book_transport(void *ctx, const xiaotai_api_request_t *q, xiaotai_api_reply_t *reply)
{
    BookReply *book = ctx;
    if (q->method != XIAOTAI_API_GET || q->header_count != 1)
        return XIAOTAI_ERR_INVALID_ARG;
    erase(book->api.body, XIAOTAI_API_TOKEN_MAX);
    xiaotai_http_header_t header = {q->headers[0].name, q->headers[0].value};
    xiaotai_http_request_t req = {.method = XIAOTAI_HTTP_GET, .url = q->url, .headers = &header,
                                  .header_count = 1, .timeout_ms = q->timeout_ms};
    xiaotai_http_response_t res = {.sink = append_book, .sink_ctx = book, .sink_limit = BOOK_LIMIT};
    xiaotai_http_t *client = NULL;
    xiaotai_err_t e = xiaotai_http_create(NULL, &client);
    if (!e) {
        e = xiaotai_http_perform(client, &req, &res);
        xiaotai_http_destroy(client);
    }
    *reply = (xiaotai_api_reply_t){.body = book->api.body, .capacity = book->api.capacity,
                                   .size = book->used, .status = res.status, .redirect = res.redirect,
                                   .elapsed_ms = res.timing.total_ms};
    return e;
}

/* Remember only token indices while validating and deduplicating, including
 * contacts beyond the caller's display capacity. No second array scan. */
static xiaotai_err_t keep_contacts(Session *s, const xiaotai_json_doc_t *doc, Contact *items, size_t cap,
                                   ContactStats *stats)
{
#if XIAOTAI_FEATURE_WECHAT
    _Static_assert(BOOK_TOKENS <= UINT16_MAX, "contact token index overflow");
    uint16_t wx_tokens[CLOUD_WECHAT_CACHE_CAP];
    xiaotai_err_t e = read_contacts_full(doc, items, cap, stats, wx_tokens);
    if (e)
        return e;

    const size_t count = stats->wechat < CLOUD_WECHAT_CACHE_CAP ? stats->wechat : CLOUD_WECHAT_CACHE_CAP;
    WechatCacheEntry *entries = NULL;
    if (count) {
        entries = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, count, sizeof *entries);
        if (!entries) {
            erase(items, stats->count * sizeof *items);
            erase(stats, sizeof *stats);
            return XIAOTAI_ERR_NO_MEM;
        }
    }
    for (size_t i = 0; i < count; ++i) {
        const int item = wx_tokens[i];
        Contact c = {.id = ""};
        /* Same immutable token already validated by read_contacts_full. */
        contact(doc, item, &c, &entries[i].offer_absent);
        fill_voip_contact(doc, item, &c, &entries[i].contact);
        entries[i].peer_video = c.peer_video;
        if (xiaotai_json_bool(doc, xiaotai_json_get(doc, item, "video_capable"), &entries[i].video_capable))
            entries[i].video_capable = true;
    }
    cloud_set_wechat_cache(s, entries, (uint16_t)count);
    if (!++s->contacts_generation)
        s->contacts_generation = 1;
    s->wechat_cache_gen = s->contacts_generation;
    return XIAOTAI_OK;
#else
    (void)s;
    return read_contacts(doc, items, cap, stats);
#endif
}
#endif
