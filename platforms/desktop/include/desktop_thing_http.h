#ifndef XIAOTAI_DESKTOP_THING_HTTP_H
#define XIAOTAI_DESKTOP_THING_HTTP_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    char device[512], call[512], voip[512], ai[512], mqtt_host[256], rtc[512];
    unsigned mqtt_port;
} desktop_thing_services_t;

typedef struct {
    char code[7], client[65], token[2048];
} desktop_thing_report_t;

typedef struct {
    char mac[18], id[65], key[256];
    char pending_client[65], pending_token[2048];
    char broker_confirmed;
    char rtc_client[65]; /* Optional serial provisioning override. */
} desktop_thing_identity_t;

void desktop_thing_http_cancel_with(bool (*cancelled)(void *), void *context);

/* The platform initializes libcurl before launching its HTTP worker. Functions
 * are synchronous and return only after the HTTP operation has completed. */
bool desktop_thing_discover(const char *endpoint, desktop_thing_services_t *services);
bool desktop_thing_generate_mac(char mac[18]);
bool desktop_thing_report(const desktop_thing_services_t *services, const desktop_thing_identity_t *identity,
                          desktop_thing_report_t *report);
/* Returns the response code (200 for success, 6006 for identity requiring
 * signed rebinding), or -1 for a transport/protocol error. */
int desktop_thing_token(const desktop_thing_services_t *services, const desktop_thing_identity_t *identity,
                        char *token, unsigned capacity);
bool desktop_thing_voice_profile(const desktop_thing_services_t *services, const char *token,
                                 bool capture_available, bool playback_available);
bool desktop_thing_service(const desktop_thing_services_t *services, const char *token,
                           const char *path, const char *body, char *out, size_t size);
bool desktop_thing_call_info(const desktop_thing_services_t *services, const char *token,
                             const char *caller, const char *room, char *rtc_peer, unsigned peer_capacity,
                             char *rtc_token, unsigned token_capacity);
bool desktop_thing_call_end(const desktop_thing_services_t *services, const char *token,
                            const char *room, const char *reason, bool accepted);
bool desktop_thing_ai_token(const desktop_thing_services_t *services, const char *token,
                            char *rtc_peer, unsigned peer_capacity,
                            char *rtc_token, unsigned token_capacity,
                            char *role_id, unsigned role_capacity);
bool desktop_thing_contacts(const desktop_thing_services_t *services, const char *token,
                            char *json_out, size_t json_capacity);

#endif
