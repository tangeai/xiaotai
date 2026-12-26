// SPDX-License-Identifier: MIT
/* A worker owns each libcurl multi handle and its connection cache. The only
 * concurrent operation is cancellation. Reuse is scoped to a single origin. */
#include "http_rules.h"
#include "trust.h"
#include "xiaotai/port/os.h"
#include <curl/curl.h>
#include <poll.h>
#include <pthread.h>
#include <strings.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct xiaotai_http {
    CURLM *multi;
    xiaotai_http_options_t options;
    http_origin_t origin;
    bool kept;
    curl_socket_t socket;
    atomic_int state;
};
enum { IDLE, RUNNING, CANCELLED };
typedef struct {
    const xiaotai_http_request_t *r;
    xiaotai_http_response_t *out;
    xiaotai_err_t error;
    CURL *easy;
    char *line;
    bool close, checked, oversize, attempted, cancelled;
    uint32_t last;
    size_t sent;
    curl_off_t down, up;
} Exchange;

static struct {
    atomic_uint requests, completed, failed, timeouts, oversize, cancelled, connections, reused;
} stats;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static CURLcode setup_result;
static void setup(void) { setup_result = curl_global_init(CURL_GLOBAL_DEFAULT); }
static uint32_t now(void) { return (uint32_t)(xiaotai_time_us()/1000); }

xiaotai_err_t xiaotai_http_create(const xiaotai_http_options_t *options, xiaotai_http_t **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    pthread_once(&once, setup);
    if (setup_result != CURLE_OK) return XIAOTAI_FAIL;
    xiaotai_http_t *h = calloc(1, sizeof(*h));
    if (!h) return XIAOTAI_ERR_NO_MEM;
    atomic_init(&h->state, IDLE);
    if (options) h->options = *options;
    *out = h;
    return XIAOTAI_OK;
}

void xiaotai_http_cancel(xiaotai_http_t *h)
{
    int expected = RUNNING;
    if (h) atomic_compare_exchange_strong(&h->state,&expected,CANCELLED);
}

void xiaotai_http_close(xiaotai_http_t *h)
{
    if (!h) return;
    if (h->multi) curl_multi_cleanup(h->multi);
    h->multi = NULL;
    h->kept = false;
    h->socket = CURL_SOCKET_BAD;
}

void xiaotai_http_destroy(xiaotai_http_t *h)
{
    if (!h) return;
    xiaotai_http_close(h);
    free(h);
}

bool xiaotai_http_idle_connection(xiaotai_http_t *h)
{
    if (!h || atomic_load(&h->state) != IDLE || !h->kept) return false;
    struct pollfd io = {.fd = h->socket, .events = POLLIN};
    /* A pending error, EOF or unsolicited data rules out safe reuse.
     * Never read or close the socket behind the connection cache. */
    if (h->socket != CURL_SOCKET_BAD && poll(&io, 1, 0) == 0) return true;
    xiaotai_http_close(h);
    return false;
}

/* libcurl has parsed the headers at this point. Do not wait for the
 * transfer to finish: the sink inspects status and length as it runs. */
static bool accept_length(Exchange *x)
{
    xiaotai_http_response_t *out = x->out;
    if (x->checked) return !x->oversize;
    curl_off_t length = -1;
    curl_easy_getinfo(x->easy, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length);
    out->content_length = length;
    if (out->status < 200) return true;
    x->checked = length >= 0;
    if (x->checked && out->status != 204 && out->status != 304 && (out->body || out->sink) &&
        (uint64_t)length > http_rules_receive_limit(out)) {
        x->oversize = true;
        x->error = XIAOTAI_ERR_INVALID_SIZE;
        return false;
    }
    return true;
}

static size_t receive_body(char *p, size_t width, size_t count, void *ctx)
{
    Exchange *x = ctx;
    size_t total = width*count;
    x->last = now();
    x->out->stage = XIAOTAI_HTTP_STAGE_RECEIVE;
    if (!accept_length(x)) return 0;
    for (size_t i=0; i<total; ) {
        size_t len = total-i > HTTP_CHUNK_MAX ? HTTP_CHUNK_MAX : total-i;
        const size_t limit = http_rules_receive_limit(x->out);
        x->oversize = x->out->size > limit || len > limit - x->out->size;
        x->error = http_rules_consume(x->out,(const uint8_t *)p+i,len);
        if (x->error) return 0;
        i += len;
    }
    return total;
}

static size_t receive_header(char *p, size_t width, size_t count, void *ctx)
{
    Exchange *x = ctx;
    size_t n = width * count;
    x->last = now();
    x->out->stage = XIAOTAI_HTTP_STAGE_RECEIVE;
    if (n > 8192 || memchr(p,0,n)) {
        x->error = XIAOTAI_FAIL;
        x->out->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_HEAD;
        return 0;
    }
    char *line = x->line;
    memcpy(line,p,n);
    line[n] = 0;
    if (!strncmp(line,"HTTP/",5)) {
        long status = 0;
        curl_easy_getinfo(x->easy, CURLINFO_RESPONSE_CODE, &status);
        if (!status && sscanf(line, "HTTP/%*s %3ld", &status) != 1) {
            x->error = XIAOTAI_FAIL;
            x->out->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_HEAD;
            return 0;
        }
        x->out->status = (int)status;
        x->close = !strncmp(line, "HTTP/1.0 ", 9);
        x->checked = false;
    } else if (x->out->status >= 200) {
        if (!strcmp(line, "\r\n") || !strcmp(line, "\n")) return accept_length(x) ? n : 0;
        char *sep = strchr(line,':');
        if (!sep) {
            x->error = XIAOTAI_FAIL;
            x->out->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_HEAD;
            return 0;
        }
        *sep++ = 0;
        sep += strspn(sep," \t");
        size_t len = strlen(sep);
        while (len && strchr(" \t\r\n",sep[len-1])) sep[--len] = 0;
        http_rules_header(x->out,line,sep,&x->close);
    }
    return n;
}

static size_t send_body(char *p, size_t width, size_t count, void *ctx)
{
    Exchange *x = ctx;
    if (x->sent >= x->r->source_size) return 0;
    size_t remain = x->r->source_size - x->sent, provided = 0;
    size_t cap = width * count;
    if (remain > cap) remain = cap;
    x->error = http_rules_source(x->r,(uint8_t *)p,remain,&provided);
    if (x->error) return CURL_READFUNC_ABORT;
    x->sent += provided;
    x->last = now();
    x->out->stage = XIAOTAI_HTTP_STAGE_SEND;
    return provided;
}

static int progress(void *ctx, curl_off_t a, curl_off_t down, curl_off_t b, curl_off_t up)
{
    Exchange *x = ctx;
    (void)a; (void)b;
    if (up != x->up || down != x->down) {
        x->up = up;
        x->down = down;
        x->last = now();
    }
    return 0;
}

static xiaotai_err_t drive(xiaotai_http_t *h, CURL *easy, Exchange *x, uint32_t start)
{
    if (curl_multi_add_handle(h->multi,easy) != CURLM_OK) return XIAOTAI_FAIL;
    int running = 0;
    xiaotai_err_t error = XIAOTAI_FAIL;
    x->out->stage = XIAOTAI_HTTP_STAGE_CONNECT;
    do {
        if (atomic_load(&h->state) == CANCELLED) {
            x->cancelled = true;
            error = XIAOTAI_ERR_INVALID_STATE;
            break;
        }
        if (!x->attempted) {
            x->attempted = true;
            ++stats.requests;
        }
        if (curl_multi_perform(h->multi,&running) != CURLM_OK) break;
        if (!running) {
            int remaining;
            CURLMsg *msg = curl_multi_info_read(h->multi,&remaining);
            if (!msg || msg->msg != CURLMSG_DONE) break;
            CURLcode result = msg->data.result;
            x->out->platform_error = result;
            if (x->error) error = x->error;
            else if (result == CURLE_OK) error = XIAOTAI_OK;
            else if (result == CURLE_OPERATION_TIMEDOUT) error = XIAOTAI_ERR_TIMEOUT;
            else if (result == CURLE_OUT_OF_MEMORY) error = XIAOTAI_ERR_NO_MEM;
            else if (result == CURLE_COULDNT_RESOLVE_HOST) x->out->stage = XIAOTAI_HTTP_STAGE_RESOLVE;
            else if (result == CURLE_PARTIAL_FILE)
                x->out->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_BODY_TRUNCATED;
            else if (result == CURLE_GOT_NOTHING || result == CURLE_WEIRD_SERVER_REPLY) {
                x->out->stage = XIAOTAI_HTTP_STAGE_RECEIVE;
                x->out->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_HEAD;
            } else if (result == CURLE_RECV_ERROR)
                x->out->receive_fault = x->out->status ? XIAOTAI_HTTP_RECEIVE_FAULT_BODY :
                                                       XIAOTAI_HTTP_RECEIVE_FAULT_HEAD;
            break;
        }
        uint32_t t = now(), wait = http_rules_io_budget(x->r,t-start);
        if (x->r->io_timeout_ms) {
            uint32_t age = t - x->last;
            if (age >= x->r->io_timeout_ms) wait = 0;
            else if (wait > x->r->io_timeout_ms - age) wait = x->r->io_timeout_ms - age;
        }
        if (!wait) { error = XIAOTAI_ERR_TIMEOUT; break; }
        if (curl_multi_poll(h->multi,NULL,0,(int)(wait > 25 ? 25 : wait),NULL) != CURLM_OK) break;
    } while (running);
    if (error == XIAOTAI_OK) {
        h->socket = CURL_SOCKET_BAD;
        curl_easy_getinfo(easy, CURLINFO_ACTIVESOCKET, &h->socket);
    }
    curl_multi_remove_handle(h->multi,easy);
    return error;
}

static void record(Exchange *x, CURL *easy, uint32_t start, bool previous)
{
    long status = 0, count = 0;
    curl_off_t length = -1, dns = 0, connect = 0, transfer = 0, first = 0;
    curl_easy_getinfo(easy,CURLINFO_RESPONSE_CODE,&status);
    curl_easy_getinfo(easy,CURLINFO_NUM_CONNECTS,&count);
    curl_easy_getinfo(easy,CURLINFO_CONTENT_LENGTH_DOWNLOAD_T,&length);
    curl_easy_getinfo(easy,CURLINFO_NAMELOOKUP_TIME_T,&dns);
    curl_easy_getinfo(easy,CURLINFO_CONNECT_TIME_T,&connect);
    curl_easy_getinfo(easy,CURLINFO_PRETRANSFER_TIME_T,&transfer);
    curl_easy_getinfo(easy,CURLINFO_STARTTRANSFER_TIME_T,&first);
    xiaotai_http_response_t *r = x->out;
    if (status) r->status=(int)status;
    r->content_length = length;
    r->timing.total_ms = now()-start;
    r->timing.resolve_ms = dns/1000;
    if (connect>dns) r->timing.connect_ms = (connect-dns)/1000;
    if (transfer>connect) r->timing.send_ms = (transfer-connect)/1000;
    if (first>transfer) r->timing.wait_ms = (first-transfer)/1000;
    if (first && r->timing.total_ms > first/1000) r->timing.receive_ms = r->timing.total_ms-first/1000;
    long sent = 0;
    curl_easy_getinfo(easy, CURLINFO_REQUEST_SIZE, &sent);
    r->reused = previous && !count && sent > 0;
    if (count) atomic_fetch_add(&stats.connections, (unsigned)count);
    if (r->reused) ++stats.reused;
}

/* Both the assembled line and curl_slist_append's independent copy may
 * carry credentials. Clear them even on setup failure or cancellation. */
static void clear_header(char *s)
{
    volatile unsigned char *p = (volatile unsigned char *)s;
    while (*p) *p++ = 0;
}

#define SET(opt, val) do { if (curl_easy_setopt(easy, opt, val) != CURLE_OK) { \
        err = XIAOTAI_FAIL; goto finish; } } while (0)
xiaotai_err_t xiaotai_http_perform(xiaotai_http_t *h, const xiaotai_http_request_t *r,
                                   xiaotai_http_response_t *out)
{
    http_rules_reset(out);
    if (!h || !out) return XIAOTAI_ERR_INVALID_ARG;
    http_origin_t origin;
    xiaotai_err_t err = http_rules_validate(r, out, &origin);
    if (err) return err;
    int expected = IDLE;
    if (!atomic_compare_exchange_strong(&h->state, &expected, RUNNING)) return XIAOTAI_ERR_INVALID_STATE;
    uint32_t start = now();
    Exchange x = {.r = r, .out = out, .last = start};
    CURL *easy = NULL;
    struct curl_slist *headers = NULL;
    bool content_type = false, expect = false;
    if (r->cancelled && r->cancelled(r->cancel_ctx)) {
        err = XIAOTAI_ERR_INVALID_STATE;
        goto finish;
    }
    if (h->kept && (!r->keep_alive || !http_rules_same_origin(&origin,&h->origin))) xiaotai_http_close(h);
    h->origin = origin;
    if (!h->multi) h->multi = curl_multi_init();
    easy = curl_easy_init();
    x.easy = easy;
    x.line = malloc(8193);
    if (!h->multi || !easy || !x.line) { err = XIAOTAI_ERR_NO_MEM; goto finish; }
    SET(CURLOPT_URL,r->url);
    SET(CURLOPT_FOLLOWLOCATION,0L);
    SET(CURLOPT_PROTOCOLS_STR,"http,https");
    SET(CURLOPT_HTTP_VERSION,(long)CURL_HTTP_VERSION_1_1);
    SET(CURLOPT_NOSIGNAL,1L);
    SET(CURLOPT_PROXY,"");
    SET(CURLOPT_SSL_VERIFYPEER,1L);
    SET(CURLOPT_SSL_VERIFYHOST,2L);
    if (origin.tls) {
        SET(CURLOPT_CAINFO, xt_ca_path());
        SET(CURLOPT_CAPATH, (const char *)NULL);
        SET(CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2);
    }
    SET(CURLOPT_TCP_NODELAY,h->options.no_delay ? 1L : 0L);
    SET(CURLOPT_TIMEOUT_MS,(long)r->timeout_ms);
    SET(CURLOPT_CONNECTTIMEOUT_MS,(long)http_rules_io_budget(r,0));
    SET(CURLOPT_FORBID_REUSE,r->keep_alive ? 0L : 1L);
    SET(CURLOPT_HEADERFUNCTION,receive_header);
    SET(CURLOPT_HEADERDATA,&x);
    SET(CURLOPT_WRITEFUNCTION,receive_body);
    SET(CURLOPT_WRITEDATA,&x);
    SET(CURLOPT_XFERINFOFUNCTION,progress);
    SET(CURLOPT_XFERINFODATA,&x);
    SET(CURLOPT_NOPROGRESS,0L);
    for (size_t i=0; i<r->header_count; i++) {
        const char *k=r->headers[i].name, *v=r->headers[i].value;
        if (!strcasecmp(k, "Content-Type")) content_type = true;
        if (!strcasecmp(k, "Expect")) expect = true;
        size_t len=strlen(k)+strlen(v)+3;
        char *line=malloc(len);
        if (!line) { err=XIAOTAI_ERR_NO_MEM; goto finish; }
        snprintf(line,len,"%s: %s",k,v);
        struct curl_slist *updated=curl_slist_append(headers,line);
        clear_header(line);
        free(line);
        if (!updated) { err=XIAOTAI_ERR_NO_MEM; goto finish; }
        headers=updated;
    }
    if (r->method!=XIAOTAI_HTTP_GET) {
        const char *verb = r->method==XIAOTAI_HTTP_POST ? "POST" : r->method==XIAOTAI_HTTP_PUT ? "PUT" : "DELETE";
        SET(CURLOPT_CUSTOMREQUEST,verb);
        if (r->source || r->body || r->method != XIAOTAI_HTTP_DELETE) {
            /* Suppress the implicit form type and 100-continue unless
             * the caller specifically supplied these headers. */
            const char *omit[] = {content_type ? NULL : "Content-Type:", expect ? NULL : "Expect:"};
            for (size_t i = 0; i < 2; ++i) {
                if (!omit[i]) continue;
                struct curl_slist *next = curl_slist_append(headers, omit[i]);
                if (!next) { err = XIAOTAI_ERR_NO_MEM; goto finish; }
                headers = next;
            }
        }
        if (r->source) {
            SET(CURLOPT_UPLOAD,1L);
            SET(CURLOPT_INFILESIZE_LARGE,(curl_off_t)r->source_size);
            SET(CURLOPT_READFUNCTION,send_body);
            SET(CURLOPT_READDATA,&x);
        } else if (r->method != XIAOTAI_HTTP_DELETE || r->body) {
            SET(CURLOPT_POSTFIELDS,r->body ? (const char *)r->body : "");
            SET(CURLOPT_POSTFIELDSIZE_LARGE,(curl_off_t)r->body_size);
        }
    }
    if (headers) SET(CURLOPT_HTTPHEADER, headers);
    err = drive(h, easy, &x, start);
    if (x.attempted) record(&x, easy, start, h->kept);
finish:
    if (easy) curl_easy_cleanup(easy);
    for (struct curl_slist *it = headers; it; it = it->next) clear_header(it->data);
    curl_slist_free_all(headers);
    if (x.line) {
        volatile char *data = x.line;
        for (size_t i = 0; i < 8193; ++i) data[i] = 0;
        free(x.line);
    }
    if (err) {
        if (x.attempted) {
            ++stats.failed;
            if (err == XIAOTAI_ERR_TIMEOUT && !x.error) ++stats.timeouts;
            if (x.oversize) ++stats.oversize;
            if (x.cancelled) ++stats.cancelled;
        }
    } else {
        ++stats.completed;
        out->stage = XIAOTAI_HTTP_STAGE_DONE;
        h->kept = out->kept = r->keep_alive && !x.close && !out->redirect && h->socket != CURL_SOCKET_BAD;
    }
    if (err || !h->kept) xiaotai_http_close(h);
    atomic_store(&h->state,IDLE);
    return err;
}

void xiaotai_http_stats(xiaotai_http_stats_t *out)
{
    if (out) *out = (xiaotai_http_stats_t){.requests=stats.requests,.completed=stats.completed,
        .failed=stats.failed,.timeouts=stats.timeouts,.oversize=stats.oversize,
        .cancelled=stats.cancelled,.connections=stats.connections,.reused=stats.reused};
}
