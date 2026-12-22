#include "xiaotai_start209.h"
/* Minimal HTTP/1.1 client for the XiaoTai Byle platform.
 *
 * Implements the Beken webclient subset used by xiaotai_platform_client.c:
 * one request per session, Content-Length or chunked bodies, bounded reads.
 * Plain HTTP only; the product control plane is HTTP (TiRTC uses KCP). */
#include <components/webclient.h>

#include "byle_compat.h"
#include "xiaotai_log.h"
#include "xiaotai_net_port.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <lwip/netdb.h>
#include <lwip/sockets.h>

#define TAG "xiaotai_http"
#define HTTP_MAX_HEADERS 2048U
#define HTTP_MAX_RESPONSE (1024U * 1024U)
/* Shortest body worth keeping when a chunked response is cut mid-chunk: half a
 * second of 8 kHz mono S16LE. Anything shorter is treated as a failed request. */
#define HTTP_TRUNCATED_BODY_MIN_BYTES 8000U

struct webclient_session {
    int fd;
    int timeout_ms;
    int status;
    int content_length;
    int chunked;
    int eof;
    int accept_truncated_body;
    size_t body_read;
    size_t chunk_remaining;
    int chunk_terminator_pending;
    char content_type[64];
    char transfer_encoding[32];
    char retry_after[40];
    char headers[HTTP_MAX_HEADERS];
    size_t headers_length;
};

static int send_all(int fd, const void *data, size_t size)
{
    const uint8_t *cursor = (const uint8_t *)data;
    unsigned waited = 0;
    while (size > 0) {
        int sent = lwip_send(fd, cursor, size, 0);
        if (sent > 0) {
            cursor += sent;
            size -= (size_t)sent;
            waited = 0;
            continue;
        }
        int error = errno;
        if ((error == EWOULDBLOCK || error == EAGAIN || error == EINPROGRESS) &&
            waited < 1000U) {
            os_time_dly(1);
            waited += 10U;
            continue;
        }
        return -1;
    }
    return 0;
}

static int parse_url(const char *url, char *host, size_t host_capacity,
                     uint16_t *port, char *path, size_t path_capacity)
{
    static const char prefix[] = "http://";
    if (url == NULL || strncmp(url, prefix, sizeof(prefix) - 1U) != 0) return -1;
    const char *cursor = url + sizeof(prefix) - 1U;
    const char *host_end = cursor;
    while (*host_end != '\0' && *host_end != ':' && *host_end != '/') ++host_end;
    size_t host_length = (size_t)(host_end - cursor);
    if (host_length == 0U || host_length >= host_capacity) return -1;
    memcpy(host, cursor, host_length);
    host[host_length] = '\0';
    unsigned parsed_port = 80U;
    if (*host_end == ':') {
        ++host_end;
        if (!isdigit((unsigned char)*host_end)) return -1;
        parsed_port = 0U;
        while (isdigit((unsigned char)*host_end)) {
            parsed_port = parsed_port * 10U + (unsigned)(*host_end - '0');
            if (parsed_port > 65535U) return -1;
            ++host_end;
        }
    }
    *port = (uint16_t)parsed_port;
    if (*host_end == '\0') {
        if (path_capacity < 2U) return -1;
        strcpy(path, "/");
    } else {
        size_t path_length = strlen(host_end);
        if (path_length + 1U > path_capacity) return -1;
        memcpy(path, host_end, path_length + 1U);
    }
    return 0;
}

static int read_line(int fd, char *line, size_t capacity)
{
    size_t used = 0;
    while (used + 1U < capacity) {
        char byte = 0;
        int rc = lwip_recv(fd, &byte, 1, 0);
        if (rc <= 0) {
            line[used] = '\0';
            return -1;
        }
        if(!used)x209_http(X9_FIRST);
        if (byte == '\n') {
            if (used > 0U && line[used - 1U] == '\r') --used;
            line[used] = '\0';
            return (int)used;
        }
        line[used++] = byte;
    }
    line[capacity - 1U] = '\0';
    return -1;
}

static int read_response_headers(struct webclient_session *session)
{
    char line[512];
    int rc = read_line(session->fd, line, sizeof(line));
    if (rc <= 0) return -1;
    unsigned status = 0;
    if (sscanf(line, "HTTP/%*u.%*u %u", &status) != 1) return -1;
    session->status = (int)status;
    session->content_length = -1;
    session->chunked = 0;
    size_t header_bytes = 0U;
    for (;;) {
        rc = read_line(session->fd, line, sizeof(line));
        if (rc < 0) return -1;
        if (rc == 0) break;
        header_bytes += (size_t)rc + 2U;
        if (header_bytes > HTTP_MAX_HEADERS) return -1;
        if (strncasecmp(line, "Content-Length:", 15) == 0) {
            const char *value = line + 15 + strspn(line + 15, " \t");
            if (!isdigit((unsigned char)*value)) return -1;
            char *end = NULL;
            errno = 0;
            long length = strtol(value, &end, 10);
            if (errno == ERANGE || length > INT_MAX ||
                end[strspn(end, " \t")] != '\0' ||
                (session->content_length >= 0 && session->content_length != length)) return -1;
            session->content_length = (int)length;
        } else if (strncasecmp(line, "Content-Type:", 13) == 0) {
            const char *value = line + 13;
            while (*value == ' ') ++value;
            snprintf(session->content_type, sizeof(session->content_type),
                     "%s", value);
        } else if (strncasecmp(line, "Retry-After:", 12) == 0) {
            const char *value = line + 12 + strspn(line + 12, " \t");
            size_t length = strlen(value);
            while (length != 0U && (value[length - 1U] == ' ' || value[length - 1U] == '\t'))
                --length;
            if (length < sizeof(session->retry_after)) {
                memcpy(session->retry_after, value, length);
                session->retry_after[length] = '\0';
            }
        } else if (strncasecmp(line, "Transfer-Encoding:", 18) == 0) {
            const char *value = line + 18;
            while (*value == ' ') ++value;
            snprintf(session->transfer_encoding,
                     sizeof(session->transfer_encoding), "%s", value);
            size_t token_length = strcspn(value, " \t");
            if (token_length != 7U || strncasecmp(value, "chunked", 7U) != 0 ||
                value[token_length + strspn(value + token_length, " \t")] != '\0') {
                BK_LOGW(TAG, "unsupported transfer encoding status=%d\n", session->status);
                return -1;
            }
            session->chunked = 1;
        }
    }
    return 0;
}

static int open_session(struct webclient_session *session, const char *url,
                        const void *body, size_t body_size)
{
    char host[192];
    char path[512];
    uint16_t port = 0;
    if (parse_url(url, host, sizeof(host), &port, path, sizeof(path)) != 0) {
        BK_LOGE(TAG, "unsupported url\n");
        return -1;
    }
#ifdef XIAOTAI_204D2
    int fd = xiaotai_net_open_tcp(host, port, 3);
    if (fd < 0) return -1;
#else
    char service[8];
    snprintf(service, sizeof(service), "%u", port);
    struct addrinfo hints = {0};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *addresses = NULL;
    if (lwip_getaddrinfo(host, service, &hints, &addresses) != 0 ||
        addresses == NULL) {
        BK_LOGW(TAG, "dns failed host=%s\n", host);
        return -1;
    }
    int fd = lwip_socket(addresses->ai_family, addresses->ai_socktype,
                         addresses->ai_protocol);
    if (fd < 0) {
        BK_LOGW(TAG, "socket creation failed errno=%d\n", errno);
        lwip_freeaddrinfo(addresses);
        return -1;
    }
    int rc = xiaotai_net_connect_timeout(fd, addresses->ai_addr,
                                         (socklen_t)addresses->ai_addrlen,
                                         5000U);
    lwip_freeaddrinfo(addresses);
    if (rc != 0) {
        BK_LOGW(TAG, "connect failed host=%s port=%u\n", host, port);
        lwip_close(fd);
        return -1;
    }
#endif
    session->fd = fd;
    xiaotai_net_set_recv_timeout(fd, (unsigned)session->timeout_ms);
    xiaotai_net_set_send_timeout(fd, (unsigned)session->timeout_ms);

    const char *method = body == NULL ? "GET" : "POST";
    char request[1024];
    int length = snprintf(request, sizeof(request),
                          "%s %s HTTP/1.1\r\n"
                          "Host: %s\r\n"
                          "Connection: close\r\n"
                          "User-Agent: xiaotai-byle\r\n",
                          method, path, host);
    if (length <= 0 || (size_t)length >= sizeof(request)) {
        lwip_close(fd);
        session->fd = -1;
        return -1;
    }
    size_t used = (size_t)length;
    if (body != NULL && strstr(session->headers, "Content-Length:") == NULL) {
        int added = snprintf(request + used, sizeof(request) - used,
                             "Content-Length: %u\r\n", (unsigned)body_size);
        if (added <= 0 || used + (size_t)added >= sizeof(request)) {
            lwip_close(fd);
            session->fd = -1;
            return -1;
        }
        used += (size_t)added;
    }
    if (send_all(fd, request, used) != 0 ||
        send_all(fd, session->headers, session->headers_length) != 0 ||
        send_all(fd, "\r\n", 2U) != 0 ||
        (body != NULL && body_size > 0U && send_all(fd, body, body_size) != 0)) {
        BK_LOGW(TAG, "request send failed method=%s errno=%d\n", method, errno);
        lwip_close(fd);
        session->fd = -1;
        return -1;
    }
    x209_http(X9_SENT);
    if (read_response_headers(session) != 0) {
        BK_LOGW(TAG, "response headers failed status=%d errno=%d\n", session->status, errno);
        lwip_close(fd);
        session->fd = -1;
        return -1;
    }
    return 0;
}

struct webclient_session *webclient_session_create(size_t header_size)
{
    (void)header_size;
    struct webclient_session *session =
        (struct webclient_session *)calloc(1, sizeof(*session));
    if (session == NULL) return NULL;
    session->fd = -1;
    session->timeout_ms = 10000;
    session->content_length = -1;
    return session;
}

void webclient_set_timeout(struct webclient_session *session, int timeout_ms)
{
    if (session == NULL || timeout_ms <= 0) return;
    session->timeout_ms = timeout_ms;
    /* The socket timeout is applied once at connect time, so a caller that
     * shortens the budget for the body (TTS clip) must have it re-applied to
     * the live descriptor instead of only updating the session field. */
    if (session->fd >= 0) {
        xiaotai_net_set_recv_timeout(session->fd, (unsigned)timeout_ms);
        xiaotai_net_set_send_timeout(session->fd, (unsigned)timeout_ms);
    }
}

int webclient_header_fields_add(struct webclient_session *session,
                                const char *format, ...)
{
    if (session == NULL || format == NULL) return -1;
    if (session->headers_length >= sizeof(session->headers) - 1U) return -1;
    va_list args;
    va_start(args, format);
    int added = vsnprintf(session->headers + session->headers_length,
                          sizeof(session->headers) - session->headers_length,
                          format, args);
    va_end(args);
    if (added <= 0 ||
        session->headers_length + (size_t)added >= sizeof(session->headers)) {
        return -1;
    }
    session->headers_length += (size_t)added;
    return 0;
}

int webclient_get(struct webclient_session *session, const char *url)
{
    if (session == NULL || url == NULL) return -WEBCLIENT_ERROR;
    if (open_session(session, url, NULL, 0) != 0) return -WEBCLIENT_ERROR;
    return session->status;
}

int webclient_post(struct webclient_session *session, const char *url,
                   const void *data, size_t size)
{
    if (session == NULL || url == NULL) return -WEBCLIENT_ERROR;
    if (open_session(session, url, data == NULL ? (const void *)"" : data,
                     data == NULL ? 0U : size) != 0) {
        return -WEBCLIENT_ERROR;
    }
    return session->status;
}

int webclient_content_length_get(struct webclient_session *session)
{
    if (session == NULL) return -1;
    if (session->chunked) return -1;
    return session->content_length;
}

const char *webclient_header_fields_get(struct webclient_session *session,
                                        const char *field)
{
    if (session == NULL || field == NULL) return NULL;
    if (strncasecmp(field, "Retry-After", 11) == 0) {
        return session->retry_after[0] ? session->retry_after : NULL;
    }
    if (strncasecmp(field, "Content-Type", 12) == 0) {
        return session->content_type[0] ? session->content_type : NULL;
    }
    if (strncasecmp(field, "Transfer-Encoding", 17) == 0) {
        return session->transfer_encoding[0] ? session->transfer_encoding : NULL;
    }
    return NULL;
}

int webclient_handle_response(struct webclient_session *session)
{
    if (session == NULL) return -WEBCLIENT_ERROR;
    return session->status;
}

static int read_exact(int fd, uint8_t *buffer, size_t size)
{
    size_t used = 0;
    while (used < size) {
        int rc = lwip_recv(fd, buffer + used, size - used, 0);
        if (rc <= 0) return rc == 0 ? (int)used : -1;
        used += (size_t)rc;
    }
    return (int)used;
}

/* Returns 0 when a chunk is ready, 1 for a clean end of body and -1 for a
 * framing error. The TTS endpoint closes or stalls right after the last data
 * chunk — sometimes without even the chunk's own CRLF — instead of sending the
 * zero-length terminator. Once a complete chunk has been delivered there is
 * nothing left to lose by ending the body there, so any framing failure is only
 * hard before the first byte; a partial chunk still fails in the body reader. */
static int read_chunk_header(struct webclient_session *session)
{
    if (session->chunk_terminator_pending) {
        uint8_t separator[2];
        int got = read_exact(session->fd, separator, sizeof(separator));
        if (got != 2) {
            if (session->body_read > 0U) {
                BK_LOGW(TAG,
                        "chunk terminator missing offset=%u got=%d errno=%d; keeping the chunk\n",
                        (unsigned)session->body_read, got, errno);
                return 1;
            }
            return -1;
        }
        if (separator[0] != '\r' || separator[1] != '\n') return -1;
        session->chunk_terminator_pending = 0;
    }
    char line[128];
    int line_rc = read_line(session->fd, line, sizeof(line));
    if (line_rc <= 0 || !isxdigit((unsigned char)line[0])) {
        if (session->body_read > 0U) {
            BK_LOGW(TAG,
                    "chunk header ended body line_rc=%d offset=%u errno=%d\n",
                    line_rc, (unsigned)session->body_read, errno);
            return 1;
        }
        return -1;
    }
    char *end = NULL;
    unsigned long chunk = strtoul(line, &end, 16);
    if ((*end != '\0' && *end != ';') ||
        chunk > HTTP_MAX_RESPONSE - session->body_read) {
        if (session->body_read > 0U) {
            BK_LOGW(TAG, "chunk header rejected offset=%u\n",
                    (unsigned)session->body_read);
            return 1;
        }
        return -1;
    }
    session->chunk_remaining = (size_t)chunk;
    if (chunk == 0U) {
        /* The body is complete; a missing or malformed trailer ends it anyway. */
        for (size_t i = 0; i < 32U; ++i) {
            int rc = read_line(session->fd, line, sizeof(line));
            if (rc <= 0) {
                session->eof = 1;
                return 0;
            }
        }
        return 1;
    }
    return 0;
}

int webclient_read(struct webclient_session *session, void *buffer, size_t size)
{
    if (session == NULL || buffer == NULL || size == 0U || session->fd < 0)
        return -1;
    if (session->eof) return 0;

    size_t remaining = size;
    if (session->chunked) {
        int header = session->chunk_remaining == 0U ? read_chunk_header(session) : 0;
        if (header < 0) {
            BK_LOGW(TAG, "response chunk framing failed offset=%u errno=%d\n",
                    (unsigned)session->body_read, errno);
            return -1;
        }
        if (header > 0) {
            session->eof = 1;
            return 0;
        }
        if (session->eof) return 0;
        remaining = session->chunk_remaining;
    } else if (session->content_length >= 0) {
        remaining = (size_t)session->content_length - session->body_read;
        if (remaining == 0U) {
            session->eof = 1;
            return 0;
        }
    }

    int rc = lwip_recv(session->fd, buffer, size < remaining ? size : remaining, 0);
    if (rc < 0 || (rc == 0 && (session->chunked || session->content_length >= 0))) {
        if (session->chunked && session->accept_truncated_body &&
            session->chunk_remaining > 0U &&
            session->body_read >= HTTP_TRUNCATED_BODY_MIN_BYTES) {
            /* The endpoint announced a chunk, delivered part of it and then
             * either stalled or reset the connection. Callers that only need a
             * best-effort audio clip opt in here so the delivered seconds are
             * kept; the missing tail is reported so a short clip is visible in
             * the field log instead of silently degrading. */
            BK_LOGW(TAG,
                    "response body cut inside a chunk offset=%u missing=%u rc=%d errno=%d\n",
                    (unsigned)session->body_read,
                    (unsigned)session->chunk_remaining, rc, rc < 0 ? errno : 0);
            session->eof = 1;
            return 0;
        }
        BK_LOGW(TAG, "response read failed rc=%d errno=%d offset=%u expected=%d\n",
                rc, rc < 0 ? errno : 0, (unsigned)session->body_read,
                session->content_length);
        return -1;
    }
    if (rc == 0) session->eof = 1;
    session->body_read += (size_t)rc;
    if (session->chunked) {
        session->chunk_remaining -= (size_t)rc;
        session->chunk_terminator_pending = session->chunk_remaining == 0U;
    }
    return rc;
}

/* Opt-in: keep the delivered bytes when a chunked body is cut mid-chunk. Only
 * best-effort media callers should enable it; a truncated JSON control response
 * must stay an error. */
void webclient_set_truncated_body_tolerance(struct webclient_session *session,
                                            int enabled)
{
    if (session != NULL) session->accept_truncated_body = enabled ? 1 : 0;
}

void webclient_close(struct webclient_session *session)
{
    if (session == NULL) return;
    if (session->fd >= 0) lwip_close(session->fd);
    free(session);
}
