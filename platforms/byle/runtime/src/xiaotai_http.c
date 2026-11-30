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

struct webclient_session {
    int fd;
    int timeout_ms;
    int status;
    int content_length;
    int chunked;
    int eof;
    char content_type[64];
    char transfer_encoding[32];
    char headers[HTTP_MAX_HEADERS];
    size_t headers_length;
    uint8_t *body;
    size_t body_length;
    size_t body_offset;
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
            return rc == 0 ? 0 : -1;
        }
        if (byte == '\n') {
            if (used > 0U && line[used - 1U] == '\r') --used;
            line[used] = '\0';
            return (int)used;
        }
        line[used++] = byte;
    }
    line[capacity - 1U] = '\0';
    return (int)(capacity - 1U);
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
    for (;;) {
        rc = read_line(session->fd, line, sizeof(line));
        if (rc < 0) return -1;
        if (rc == 0) break;
        if (strncasecmp(line, "Content-Length:", 15) == 0) {
            session->content_length = (int)strtol(line + 15, NULL, 10);
        } else if (strncasecmp(line, "Content-Type:", 13) == 0) {
            const char *value = line + 13;
            while (*value == ' ') ++value;
            snprintf(session->content_type, sizeof(session->content_type),
                     "%s", value);
        } else if (strncasecmp(line, "Transfer-Encoding:", 18) == 0) {
            const char *value = line + 18;
            while (*value == ' ') ++value;
            snprintf(session->transfer_encoding,
                     sizeof(session->transfer_encoding), "%s", value);
            if (strstr(line + 18, "chunked") != NULL ||
                strstr(line + 18, "Chunked") != NULL) {
                session->chunked = 1;
            }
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
    if (session->headers_length > 0U) {
        if (used + session->headers_length + 2U >= sizeof(request)) {
            lwip_close(fd);
            session->fd = -1;
            return -1;
        }
        memcpy(request + used, session->headers, session->headers_length);
        used += session->headers_length;
        request[used++] = '\r';
        request[used++] = '\n';
    } else {
        request[used++] = '\r';
        request[used++] = '\n';
    }
    if (send_all(fd, request, used) != 0 ||
        (body != NULL && body_size > 0U && send_all(fd, body, body_size) != 0)) {
        lwip_close(fd);
        session->fd = -1;
        return -1;
    }
    if (read_response_headers(session) != 0) {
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
    if (session != NULL && timeout_ms > 0) session->timeout_ms = timeout_ms;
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

static int read_chunked(int fd, uint8_t **output, size_t *output_size)
{
    size_t capacity = 4096U;
    size_t used = 0;
    uint8_t *buffer = (uint8_t *)malloc(capacity);
    if (buffer == NULL) return -1;
    for (;;) {
        char line[64];
        if (read_line(fd, line, sizeof(line)) < 0) break;
        unsigned long chunk = strtoul(line, NULL, 16);
        if (chunk == 0UL) break;
        if (used + chunk + 1U > capacity) {
            while (used + chunk + 1U > capacity) capacity *= 2U;
            if (capacity > HTTP_MAX_RESPONSE) {
                free(buffer);
                return -1;
            }
            uint8_t *grown = (uint8_t *)realloc(buffer, capacity);
            if (grown == NULL) {
                free(buffer);
                return -1;
            }
            buffer = grown;
        }
        if (read_exact(fd, buffer + used, chunk) != (int)chunk) break;
        used += chunk;
        (void)read_line(fd, line, sizeof(line)); /* CRLF after chunk */
    }
    buffer[used] = '\0';
    *output = buffer;
    *output_size = used;
    return (int)used;
}

int webclient_response(struct webclient_session *session,
                       void **response, size_t *response_size)
{
    if (session == NULL || response == NULL || response_size == NULL) return -1;
    *response = NULL;
    *response_size = 0;
    if (session->fd < 0) return -1;
    if (session->chunked) {
        int rc = read_chunked(session->fd, (uint8_t **)response, response_size);
        session->eof = 1;
        return rc;
    }
    size_t capacity = session->content_length >= 0 ?
        (size_t)session->content_length + 1U : 4096U;
    if (capacity > HTTP_MAX_RESPONSE) return -1;
    uint8_t *buffer = (uint8_t *)malloc(capacity);
    if (buffer == NULL) return -1;
    size_t used = 0;
    while (used + 1U < capacity || session->content_length < 0) {
        int rc = lwip_recv(session->fd, buffer + used, capacity - used - 1U, 0);
        if (rc <= 0) break;
        used += (size_t)rc;
        if (session->content_length >= 0 && used >= (size_t)session->content_length) {
            break;
        }
        if (used + 1U >= capacity && session->content_length < 0) break;
    }
    buffer[used] = '\0';
    session->eof = 1;
    *response = buffer;
    *response_size = used;
    return (int)used;
}

int webclient_read(struct webclient_session *session, void *buffer, size_t size)
{
    if (session == NULL || buffer == NULL || size == 0U) return -1;
    if (session->body != NULL && session->body_offset < session->body_length) {
        size_t available = session->body_length - session->body_offset;
        if (size > available) size = available;
        memcpy(buffer, session->body + session->body_offset, size);
        session->body_offset += size;
        return (int)size;
    }
    if (session->eof || session->fd < 0) return 0;
    int rc = lwip_recv(session->fd, buffer, size, 0);
    if (rc == 0) session->eof = 1;
    return rc;
}

void webclient_close(struct webclient_session *session)
{
    if (session == NULL) return;
    if (session->fd >= 0) lwip_close(session->fd);
    free(session->body);
    free(session);
}
