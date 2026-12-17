// SPDX-License-Identifier: MIT
/* The port's HTTP client as the API's transport (xiaotai/api.h). Kept apart
 * from api.c so that a program which only talks to the loopback server never
 * links an HTTP client. */
#include "xiaotai/api.h"

#include "xiaotai/port/http.h"

xiaotai_err_t xiaotai_api_http_transport(void *ctx, const xiaotai_api_request_t *request, xiaotai_api_reply_t *reply)
{
    (void)ctx;
    if (!request || !reply || !reply->body || !reply->capacity || request->header_count > 8U)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_http_header_t headers[8];
    for (size_t i = 0; i < request->header_count; ++i)
        headers[i] = (xiaotai_http_header_t){request->headers[i].name, request->headers[i].value};
    const bool post = request->method == XIAOTAI_API_POST;
    const xiaotai_http_request_t http = {
        .method = post ? XIAOTAI_HTTP_POST : XIAOTAI_HTTP_GET,
        .url = request->url,
        .headers = request->header_count ? headers : NULL,
        .header_count = request->header_count,
        .body = post ? request->body : NULL,
        .body_size = post ? request->body_size : 0U,
        .timeout_ms = request->timeout_ms,
    };
    xiaotai_http_response_t response = {.body = (uint8_t *)reply->body, .capacity = reply->capacity};
    xiaotai_http_t *client = NULL;
    xiaotai_err_t err = xiaotai_http_create(NULL, &client);
    if (err != XIAOTAI_OK) return err;
    err = xiaotai_http_perform(client, &http, &response);
    xiaotai_http_destroy(client);
    reply->status = response.status;
    reply->size = response.size;
    reply->redirect = response.redirect;
    reply->elapsed_ms = response.timing.total_ms;
    return err;
}
