#ifndef XIAOTAI_COMPAT_WEBCLIENT_H
#define XIAOTAI_COMPAT_WEBCLIENT_H

/* Beken webclient subset implemented on the Byle lwIP sockets in
 * xiaotai_http.c. Keeping the Beken names lets xiaotai_platform_client.c
 * keep its HTTP logic unchanged. */

#include <stddef.h>

struct webclient_session;

#define WEBCLIENT_OK 0
#define WEBCLIENT_ERROR 1

struct webclient_session *webclient_session_create(size_t header_size);
void webclient_set_timeout(struct webclient_session *session, int timeout_ms);
int webclient_header_fields_add(struct webclient_session *session,
                                const char *format, ...);
int webclient_get(struct webclient_session *session, const char *url);
int webclient_post(struct webclient_session *session, const char *url,
                   const void *data, size_t size);
int webclient_content_length_get(struct webclient_session *session);
const char *webclient_header_fields_get(struct webclient_session *session,
                                        const char *field);
int webclient_read(struct webclient_session *session, void *buffer, size_t size);
/* Opt-in for best-effort media: keep the delivered bytes when a chunked body is
 * cut mid-chunk instead of failing the whole response. */
void webclient_set_truncated_body_tolerance(struct webclient_session *session,
                                            int enabled);
int webclient_handle_response(struct webclient_session *session);
void webclient_close(struct webclient_session *session);

#endif
