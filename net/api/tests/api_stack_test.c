// SPDX-License-Identifier: MIT
#include "xiaotai/api.h"
#include "xiaotai/port/mem.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#ifdef API_STACK
#include "host_stack.h"
#endif

static char body[32];
static xiaotai_err_t outcome;
static unsigned calls;

static xiaotai_err_t transport(void *ctx, const xiaotai_api_request_t *request, xiaotai_api_reply_t *reply)
{
    (void)ctx;
    ++calls;
    assert(strcmp(request->headers[0].value, "Bearer secret") == 0);
    if (outcome != XIAOTAI_OK) return outcome;
    static const char response[] = "{\"code\":200}";
    memcpy(reply->body, response, sizeof response - 1U);
    reply->size = sizeof response - 1U;
    reply->status = 200;
    return XIAOTAI_OK;
}

static const xiaotai_api_t api = {.transport = transport, .body = body, .capacity = sizeof body};

static void session(void *ctx)
{
    size_t size = 99;
    *(xiaotai_err_t *)ctx = xiaotai_api_session(&api, "http://host", "/session", "secret", "{}", 2, &size, NULL);
    assert(size == (*(xiaotai_err_t *)ctx == XIAOTAI_OK ? 12U : 0U));
}

#ifdef API_STACK
int main(void)
{
    /* Include context setup and the stub. A timeout isolates the transport
     * path from the separate JSON parser peak on a successful request. */
    outcome = XIAOTAI_ERR_TIMEOUT;
    xiaotai_err_t err;
    session(&err); /* Resolve libc symbols before measuring. */
    size_t used = 0;
    assert(xiaotai_host_stack_measure(session, &err, &used));
    fprintf(stderr, "session transport stack: %zu bytes\n", used);
    assert(err == outcome && calls == 2);
    /* Allow for compiler frame layout and stack protector overhead. */
    assert(used <= 1024U);

    outcome = XIAOTAI_OK;
    session(&err);
    assert(xiaotai_host_stack_measure(session, &err, &used));
    fprintf(stderr, "session with JSON stack: %zu bytes\n", used);
    assert(err == outcome && calls == 4);
    assert(used <= 2304U);
    return 0;
}
#else
static bool fail;
static void *live;
static size_t bytes;
static unsigned frees;

void *__real_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size);
void __real_xiaotai_mem_free(void *ptr);

void *__wrap_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    assert(kind == XIAOTAI_MEM_BULK && !live);
    if (fail) return NULL;
    bytes = size;
    live = __real_xiaotai_mem_alloc(kind, size);
    assert(live);
    return live;
}

void __wrap_xiaotai_mem_free(void *ptr)
{
    assert(ptr && ptr == live);
    for (size_t i = 0; i < bytes; ++i) assert(((unsigned char *)ptr)[i] == 0);
    ++frees;
    live = NULL;
    __real_xiaotai_mem_free(ptr);
}

int main(void)
{
    xiaotai_err_t err;
    fail = true;
    session(&err);
    assert(err == XIAOTAI_ERR_NO_MEM && !calls && !live);
    fail = false;
    session(&err);
    assert(err == XIAOTAI_OK && frees == 1 && !live);
    outcome = XIAOTAI_ERR_TIMEOUT;
    session(&err);
    assert(err == outcome && frees == 2 && !live);

    size_t size = 99;
    assert(xiaotai_api_contacts(&api, "invalid", "secret", &size, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(size == 0 && calls == 2 && frees == 3 && !live);
    return 0;
}
#endif
