// SPDX-License-Identifier: MIT
#include "cloud_internal.h"
#include "xiaotai/json.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/http.h"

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
        size_t n = strspn(p, "0123456789");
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

static xiaotai_err_t profile(Session *s, const xiaotai_cloud_service_profile_fields *f, Request *r)
{
    xiaotai_api_t api = {.transport = xiaotai_api_http_transport,
                         .body = r->body,
                         .capacity = sizeof r->body,
                         .timeout_ms = s->opts.http_ms};
    size_t len = 0;
    const xiaotai_err_t err = submit_profile(&api, service(s, "device"), s->token, f, r, &len);
    if (err == XIAOTAI_OK && s->online_ready && s->online && len > 0)
        (void)xiaotai_presence_publish(s->online, r->json, len);
    return err;
}

typedef enum {
    PROFILE,
    JOIN,
    CREATE,
    ASSIGN,
    CONNECT,
    PRESENCE,
    LEAVE,
    INFO,
    CALL,
    REJECT_CALL,
    CANCEL,
    HANGUP
} Operation;
typedef struct {
    Operation op;
    const xiaotai_cloud_service_profile_fields *profile;
    const char *code, *password, *room, *peer;
    const xiaotai_cloud_service_link *link;
    const xiaotai_cloud_service_room *assignment;
    xiaotai_cloud_service_state state;
    bool video;
    xiaotai_cloud_service_access *access;
    xiaotai_cloud_service_room *assigned;
    char *out;
    size_t cap;
} Input;

static const char *const paths[] = {[JOIN] = "/v1/call/group/device/join",
                                    [CREATE] = "/v1/call/group/device/create",
                                    [ASSIGN] = "/v1/call/group/device/assignment",
                                    [CONNECT] = "/v1/call/group/device/connect-token",
                                    [PRESENCE] = "/v1/call/group/device/presence",
                                    [LEAVE] = "/v1/call/group/device/leave",
                                    [INFO] = "/v1/call/device/info",
                                    [CALL] = "/v1/call/request",
                                    [REJECT_CALL] = "/v1/call/reject",
                                    [CANCEL] = "/v1/call/cancel",
                                    [HANGUP] = "/v1/call/hangup"};

static xiaotai_err_t decimal_field(const char *p, size_t digits)
{
    xiaotai_err_t e = field(p, digits + 1, true);
    if (e)
        return e;
    return strspn(p, "0123456789") == digits ? 0 : XIAOTAI_ERR_INVALID_ARG;
}
static xiaotai_err_t payload(const Input *a, Request *r, size_t *len)
{
    xiaotai_json_writer_t w;
    xiaotai_json_writer_init(&w, r->json, sizeof r->json);
    xiaotai_json_object_begin(&w, NULL);
    xiaotai_err_t e;
    if (a->op == JOIN) {
        if ((e = decimal_field(a->code, 6)))
            return e;
        xiaotai_json_put_string(&w, "room_code", a->code);
    }
    if (a->op == JOIN || a->op == CREATE) {
        if ((e = decimal_field(a->password, 4)))
            return e;
        xiaotai_json_put_string(&w, "password", a->password);
    }
    if (a->op == CALL || a->op == INFO) {
        if ((e = field(a->peer, 65, true)))
            return e;
        if (a->op == CALL) {
            xiaotai_json_array_begin(&w, "targets");
            xiaotai_json_put_string(&w, NULL, a->peer);
            xiaotai_json_array_end(&w);
            xiaotai_json_put_string(&w, "call_type", a->video ? "video" : "audio");
        } else {
            xiaotai_json_put_string(&w, "device_id", a->peer);
            xiaotai_json_put_string(&w, "purpose", "call");
        }
    }
    if (a->op == CONNECT || a->op == PRESENCE || a->op == LEAVE) {
        const xiaotai_cloud_service_room *room = a->op == LEAVE ? a->assignment : a->link ? &a->link->room : NULL;
        if (!room || !room->assigned)
            return XIAOTAI_ERR_INVALID_ARG;
        if ((e = field(room->id, sizeof room->id, true)))
            return e;
        xiaotai_json_put_string(&w, "room_id", room->id);
        xiaotai_json_put_int(&w, "assignment_version", room->version);
        if (a->link) {
            const char *sid = a->link->session_id;
            if ((e = field(sid, 33, true)))
                return e;
            if (strspn(sid, "0123456789abcdefABCDEF") != 32)
                return XIAOTAI_ERR_INVALID_ARG;
            xiaotai_json_put_string(&w, "session_id", sid);
        }
        if (a->op == PRESENCE) {
            if (a->state != XIAOTAI_CLOUD_SERVICE_JOINED && a->state != XIAOTAI_CLOUD_SERVICE_LEFT)
                return XIAOTAI_ERR_INVALID_ARG;
            xiaotai_json_put_string(&w, "state", a->state == XIAOTAI_CLOUD_SERVICE_JOINED ? "joined" : "left");
        }
    }
    if (a->op == INFO || a->op >= REJECT_CALL) {
        if ((e = field(a->room, 64, true)))
            return e;
        xiaotai_json_put_string(&w, "room_id", a->room);
        if (a->op == HANGUP || a->op == REJECT_CALL)
            xiaotai_json_put_string(&w, "reason", a->op == HANGUP ? "hangup" : "decline");
    }
    xiaotai_json_object_end(&w);
    return xiaotai_json_writer_end(&w, len);
}

static xiaotai_err_t read_text(Request *r, const char *path, char *out, size_t cap)
{
    xiaotai_err_t e = xiaotai_json_string(&r->doc, xiaotai_json_find(&r->doc, 0, path), out, cap, NULL);
    return e || !*out ? XIAOTAI_ERR_INVALID_RESPONSE : 0;
}
static xiaotai_err_t decode(Session *s, const Input *a, Request *r)
{
    xiaotai_err_t e;
    if (a->op == ASSIGN) {
        xiaotai_cloud_service_room room = {0};
        int data = xiaotai_json_get(&r->doc, 0, "data");
        if (data < 0 || (r->tokens[data].type != XIAOTAI_JSON_OBJECT && r->tokens[data].type != XIAOTAI_JSON_NULL))
            return XIAOTAI_ERR_INVALID_RESPONSE;
        int i = xiaotai_json_find(&r->doc, 0, "data.room_id");
        if (i >= 0 && r->tokens[i].type != XIAOTAI_JSON_NULL) {
            if ((e = read_text(r, "data.room_id", room.id, sizeof room.id)))
                return e;
            int code = xiaotai_json_find(&r->doc, 0, "data.room_code");
            if (code >= 0 && r->tokens[code].type != XIAOTAI_JSON_NULL &&
                (e = read_text(r, "data.room_code", room.code, sizeof room.code)))
                return e;
            if (xiaotai_json_int(&r->doc, xiaotai_json_find(&r->doc, 0, "data.assignment_version"), &room.version))
                return XIAOTAI_ERR_INVALID_RESPONSE;
            room.assigned = true;
        }
        *a->assigned = room;
    } else if (a->op == CALL) {
        char room[64];
        if ((e = read_text(r, "data.room_id", room, sizeof room)))
            return e;
        if (strlen(room) >= a->cap)
            return XIAOTAI_ERR_INVALID_SIZE;
        strcpy(a->out, room);
    } else if (a->op == CONNECT || a->op == INFO) {
        xiaotai_api_ai_t access = {0};
        bool group = a->op == CONNECT;
        e = read_text(r, group ? "data.peer_id" : "data.device_id", access.peer, group ? sizeof access.peer : 65);
        if (!e && !group && strcmp(access.peer, a->peer))
            e = XIAOTAI_ERR_INVALID_RESPONSE;
        if (!e)
            e = read_text(r, "data.token", access.token, sizeof access.token);
        if (!e) {
            int64_t hb = 0;
            xiaotai_json_int(&r->doc, xiaotai_json_find(&r->doc, 0, "data.heartbeat_seconds"), &hb);
            // A token lookup never ends a joined room or resets its due time.
            if (group)
                s->heartbeat_s = hb > 0 && hb <= 300 ? (uint32_t)hb : 30;
            s->ai_access = false;
            s->device_access = !group;
            s->access = access;
            *a->access = (xiaotai_cloud_service_access){.ref = {{s->serial, ++s->access_generation}},
                                                        .heartbeat_s = group ? s->heartbeat_s : 0};
        }
        erase(&access, sizeof access);
        return e;
    }
    return 0;
}

static xiaotai_err_t request(Session *s, const Input *a, Request *r)
{
    if (a->op == PROFILE)
        return profile(s, a->profile, r);
    if (!service(s, "call"))
        return XIAOTAI_ERR_NOT_FOUND;
    size_t len = 0, size = 0;
    xiaotai_err_t e = payload(a, r, &len);
    if (e)
        return e;
    if (a->op == LEAVE || (a->op == PRESENCE && a->state == XIAOTAI_CLOUD_SERVICE_LEFT)) {
        ++s->room_generation;
        s->next_room = 0;
    }
    xiaotai_api_t api = {.transport = xiaotai_api_http_transport,
                         .body = r->body,
                         .capacity = sizeof r->body,
                         .timeout_ms = s->opts.http_ms};
    bool get = a->op == ASSIGN;
    e = xiaotai_api_session(&api, service(s, "call"), paths[a->op], s->token, get ? NULL : r->json, get ? 0 : len,
                            &size, NULL);
    // This transport buffer is internal. A remote body that cannot fit
    // cannot be repaired by increasing a caller's output capacity.
    if (e == XIAOTAI_ERR_INVALID_SIZE)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    if (e)
        return e;
    size_t count;
    if (xiaotai_json_parse(r->body, size, r->tokens, 128, &count, &r->doc) ||
        r->tokens[0].type != XIAOTAI_JSON_OBJECT)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    if (a->op == PRESENCE && a->state == XIAOTAI_CLOUD_SERVICE_JOINED) {
        ++s->room_generation;
        s->joined = *a->link;
        s->joined_interval_s = s->heartbeat_s ? s->heartbeat_s : 30;
        s->next_room = after_ms(s->joined_interval_s * 1000);
        xiaotai_signal_give(&s->tick);
    }
    if (a->op == LEAVE || a->op == HANGUP || a->op == CANCEL)
        invalidate_access(s);
    return decode(s, a, r);
}

static xiaotai_err_t invoke(Session *s, Input a)
{
    Request *r = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *r);
    if (!r)
        return XIAOTAI_ERR_NO_MEM;
    xiaotai_err_t e = request(s, &a, r);
    erase(r, sizeof *r);
    xiaotai_mem_free(r);
    return e;
}
static xiaotai_err_t run(Session *s, Input a)
{
    enum admission admission = a.op == REJECT_CALL ? REJECT : BUSINESS;
    xiaotai_err_t e = cloud_enter(s, admission);
    if (e)
        return e;
    char snapshot[64];
    if (a.op == REJECT_CALL) {
        e = field(a.room, sizeof snapshot, true);
        if (!e) {
            strcpy(snapshot, a.room);
            a.room = snapshot;
        }
    }
    if (!e)
        e = invoke(s, a);
    return cloud_leave(s, admission, e);
}
// One in-flight renewal per session. Destruction must drain this job before
// freeing the session. Only admission borrows it; HTTP uses owned copies.
typedef struct Renewal {
    Session *session;
    Request request;
    char base[XIAOTAI_ENDPOINT_URL_MAX], token[1024];
    uint64_t login, room;
    uint32_t timeout_ms;
    size_t len;
    xiaotai_task_t task;
    bool committed;
    atomic_bool done;
    xiaotai_err_t result;
} Renewal;

#ifdef CLOUD_INTERLEAVING_TEST
void cloud_test_probe(const char *point);
#define RENEW_PROBE(point) cloud_test_probe(point)
#else
#define RENEW_PROBE(point) ((void)0)
#endif

// Serialize the transport handoff with LEFT, leave and login. TICK is
// exclusive against all of them; it is never held during network I/O.
static xiaotai_err_t submit_renewal(void *ctx, const xiaotai_api_request_t *request, xiaotai_api_reply_t *reply)
{
    Renewal *job = ctx;
    Session *s = job->session;
    RENEW_PROBE("renew");
    int64_t deadline = after_ms(request->timeout_ms);
    xiaotai_err_t e;
    while ((e = cloud_enter(s, TICK)) == XIAOTAI_ERR_BUSY) {
        if (!left_ms(deadline))
            return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(1);
    }
    if (e)
        return e;
    xiaotai_api_request_t send = *request;
    send.timeout_ms = left_ms(deadline);
    job->committed = send.timeout_ms && s->renewal == job && s->next_room &&
                     job->login == s->login_generation && job->room == s->room_generation;
    cloud_leave(s, TICK, XIAOTAI_OK);
    if (!job->committed)
        return send.timeout_ms ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_ERR_TIMEOUT;
    return xiaotai_api_http_transport(NULL, &send, reply);
}

static void renew(void *arg)
{
    Renewal *job = arg;
    Request *r = &job->request;
    xiaotai_api_t api = {.transport = submit_renewal,
                         .transport_ctx = job,
                         .body = r->body,
                         .capacity = sizeof r->body,
                         .timeout_ms = job->timeout_ms};
    size_t size;
    job->result =
        xiaotai_api_session(&api, job->base, paths[PRESENCE], job->token, r->json, job->len, &size, NULL);
    erase(job->token, sizeof job->token);
    erase(r, sizeof *r);
    RENEW_PROBE("renewed");
    atomic_store(&job->done, true);
    xiaotai_task_exit();
}

// Called under TICK or exclusive destruction. Preserve the launch cadence
// on success. Back off a failed, overdue request only for its original room.
bool cloud_collect_room(Session *s)
{
    Renewal *job = s->renewal;
    if (!job)
        return true;
    if (!atomic_load(&job->done))
        return false;
    if (job->result && s->next_room && job->login == s->login_generation && job->room == s->room_generation &&
        !left_ms(s->next_room))
        s->next_room = after_ms(s->joined_interval_s * 1000);
    s->renewal = NULL;
    xiaotai_mem_free(job);
    return true;
}

void cloud_repeat_room(Session *s)
{
    s->next_room = after_ms(s->joined_interval_s * 1000);
    Renewal *job = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *job);
    if (!job)
        return;
    job->session = s;
    job->login = s->login_generation;
    job->room = s->room_generation;
    job->timeout_ms = s->opts.http_ms;
    const char *base = service(s, "call");
    if (field(base, sizeof job->base, true)) {
        xiaotai_mem_free(job);
        return;
    }
    strcpy(job->base, base);
    strcpy(job->token, s->token);
    Input input = {.op = PRESENCE, .link = &s->joined, .state = XIAOTAI_CLOUD_SERVICE_JOINED};
    xiaotai_task_config_t cfg = {.name = "room_renew",
                                 .entry = renew,
                                 .arg = job,
                                 .stack_bytes = 12288,
                                 .priority = 4,
                                 .core = XIAOTAI_CORE_ANY};
    if (payload(&input, &job->request, &job->len) || xiaotai_task_create(&cfg, &job->task)) {
        erase(job, sizeof *job);
        xiaotai_mem_free(job);
        return;
    }
    s->renewal = job;
}
xiaotai_err_t xiaotai_cloud_service_profile(Session *s, const xiaotai_cloud_service_profile_fields *f)
{
    return run(s, (Input){.op = PROFILE, .profile = f});
}
xiaotai_err_t xiaotai_cloud_service_room_join(Session *s, const char *code, const char *password)
{
    return run(s, (Input){.op = JOIN, .code = code, .password = password});
}
xiaotai_err_t xiaotai_cloud_service_room_create(Session *s, const char *password)
{
    return run(s, (Input){.op = CREATE, .password = password});
}
xiaotai_err_t xiaotai_cloud_service_room_assignment(Session *s, xiaotai_cloud_service_room *out)
{
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    *out = (xiaotai_cloud_service_room){0};
    return run(s, (Input){.op = ASSIGN, .assigned = out});
}
xiaotai_err_t xiaotai_cloud_service_room_connect(Session *s, const xiaotai_cloud_service_link *link,
                                                 xiaotai_cloud_service_access *out)
{
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    *out = (xiaotai_cloud_service_access){0};
    return run(s, (Input){.op = CONNECT, .link = link, .access = out});
}
xiaotai_err_t xiaotai_cloud_service_room_presence(Session *s, const xiaotai_cloud_service_link *link,
                                                  xiaotai_cloud_service_state state)
{
    return run(s, (Input){.op = PRESENCE, .link = link, .state = state});
}
xiaotai_err_t xiaotai_cloud_service_room_leave(Session *s, const xiaotai_cloud_service_room *room)
{
    return run(s, (Input){.op = LEAVE, .assignment = room});
}
xiaotai_err_t xiaotai_cloud_service_call_info(Session *s, const char *peer, const char *room,
                                              xiaotai_cloud_service_access *out)
{
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    *out = (xiaotai_cloud_service_access){0};
    return run(s, (Input){.op = INFO, .peer = peer, .room = room, .access = out});
}
xiaotai_err_t xiaotai_cloud_service_call_request(Session *s, const char *peer, bool video, char *room, size_t cap)
{
    if (!room || !cap)
        return XIAOTAI_ERR_INVALID_ARG;
    *room = 0;
    return run(s, (Input){.op = CALL, .peer = peer, .video = video, .out = room, .cap = cap});
}
xiaotai_err_t xiaotai_cloud_service_call_reject(Session *s, const char *room)
{
    return run(s, (Input){.op = REJECT_CALL, .room = room});
}
xiaotai_err_t xiaotai_cloud_service_call_cancel(Session *s, const char *room)
{
    return run(s, (Input){.op = CANCEL, .room = room});
}
xiaotai_err_t xiaotai_cloud_service_call_hangup(Session *s, const char *room)
{
    return run(s, (Input){.op = HANGUP, .room = room});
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
        if (!*digits || digits[strspn(digits, "0123456789")])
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

static xiaotai_err_t response_error(xiaotai_err_t e, const xiaotai_api_result_t *r)
{
    if (r->transport == XIAOTAI_ERR_NO_MEM)
        return XIAOTAI_ERR_NO_MEM;
    if (e == XIAOTAI_ERR_INVALID_SIZE || e == XIAOTAI_ERR_INVALID_ARG)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    return e;
}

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

xiaotai_err_t xiaotai_cloud_service_contacts(Session *s, Contact *items, size_t cap, ContactStats *stats)
{
    if (stats)
        *stats = (ContactStats){0};
    if (items && cap <= 256)
        memset(items, 0, cap * sizeof *items);
    if (!items || !stats || !s)
        return XIAOTAI_ERR_INVALID_ARG;
    if (!cap || cap > 256)
        return XIAOTAI_ERR_INVALID_SIZE;
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e)
        return e;
    BookReply book = {.api = {.transport = book_transport, .transport_ctx = &book,
                               .capacity = BOOK_INITIAL, .timeout_ms = s->opts.http_ms}};
    book.api.body = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, BOOK_INITIAL);
    if (!book.api.body)
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_NO_MEM);
    size_t n = 0, count = 0;
    xiaotai_api_result_t r = {0};
    e = xiaotai_api_contacts(&book.api, service(s, "call"), s->token, &n, &r);
    e = response_error(e, &r);
    char *body = book.api.body;
    if (!e && (xiaotai_json_parse(body, n, NULL, 0, &count, NULL) || !count || count > BOOK_TOKENS))
        e = XIAOTAI_ERR_INVALID_RESPONSE;
    if (!e) {
        xiaotai_json_token_t *tokens = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, count * sizeof *tokens);
        if (!tokens)
            e = XIAOTAI_ERR_NO_MEM;
        else {
            xiaotai_json_doc_t doc;
            if (xiaotai_json_parse(body, n, tokens, count, &count, &doc))
                e = XIAOTAI_ERR_INVALID_RESPONSE;
            else
                e = read_contacts(&doc, items, cap, stats);
            xiaotai_mem_free(tokens);
        }
    }
    erase(body, book.used);
    xiaotai_mem_free(body);
    return cloud_leave(s, BUSINESS, e);
}

xiaotai_err_t xiaotai_cloud_service_ai_access(Session *s, xiaotai_cloud_service_access *out)
{
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    *out = (xiaotai_cloud_service_access){0};
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e)
        return e;
    struct Work {
        char body[8192];
        xiaotai_api_ai_t access;
    } *w = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *w);
    if (!w)
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_NO_MEM);
    xiaotai_api_t api = {.transport = xiaotai_api_http_transport,
                         .body = w->body,
                         .capacity = sizeof w->body,
                         .timeout_ms = s->opts.http_ms};
    xiaotai_api_result_t r = {0};
    e = xiaotai_api_ai_token(&api, service(s, "ai"), s->token, &w->access, &r);
    e = response_error(e, &r);
    if (!e) {
        s->ai_access = true;
        s->device_access = false;
        s->access = w->access;
        out->ref = (xiaotai_cloud_service_access_ref){{s->serial, ++s->access_generation}};
    }
    erase(w, sizeof *w);
    xiaotai_mem_free(w);
    return cloud_leave(s, BUSINESS, e);
}

xiaotai_err_t xiaotai_cloud_service_ai_role_id(Session *s, xiaotai_cloud_service_access_ref ref,
                                               char *out, size_t cap)
{
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    memset(out, 0, cap);
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e)
        return e;
    if (!s->ai_access || ref.opaque[0] != s->serial || ref.opaque[1] != s->access_generation)
        e = XIAOTAI_ERR_INVALID_STATE;
    else {
        size_t n = strlen(s->access.role) + 1;
        if (n > cap)
            e = XIAOTAI_ERR_INVALID_SIZE;
        else
            memcpy(out, s->access.role, n);
    }
    return cloud_leave(s, BUSINESS, e);
}

/* Reject duplicate routing fields as well as malformed or truncated strings. */
static int member(const xiaotai_json_doc_t *doc, int obj, const char *key)
{
    int found = -1;
    for (size_t i = 1; i < doc->count; i++)
        if (doc->tokens[i].parent == obj && xiaotai_json_equals(doc, (int)i, key)) {
            if (found >= 0)
                return -2;
            found = (int)i + 1;
        }
    return found;
}

static bool signal_field(const xiaotai_json_doc_t *doc, int obj, const char *key, char *out, size_t cap)
{
    int i = member(doc, obj, key);
    return i == -1 || (i >= 0 && !xiaotai_json_string(doc, i, out, cap, NULL) && utf8(out));
}

static bool accepted_channel(const xiaotai_json_doc_t *doc, int obj)
{
    char channel[32] = {0};
    return signal_field(doc, obj, "channel", channel, sizeof channel) &&
           strcmp(channel, "wx") && strcmp(channel, "wechat") && strcmp(channel, "voip");
}

xiaotai_err_t cloud_signal(void *ctx, const char *data, size_t size)
{
    Session *s = ctx;
    if (!atomic_load(&s->receiving))
        return XIAOTAI_OK;
    xiaotai_cloud_service_call_signal event = {.online_generation = online_generation(s)};
    xiaotai_json_token_t tokens[128];
    xiaotai_json_doc_t doc;
    size_t count;
    if (xiaotai_json_parse(data, size, tokens, 128, &count, &doc) ||
        tokens[0].type != XIAOTAI_JSON_OBJECT || !accepted_channel(&doc, 0))
        return XIAOTAI_OK;
    int payload = member(&doc, 0, "payload");
    if (payload == -2 || (payload >= 0 && !accepted_channel(&doc, payload)))
        return XIAOTAI_OK;
    char type[32] = {0};
    if (!signal_field(&doc, 0, "type", type, sizeof type))
        return XIAOTAI_OK;
    /* Preserve the independent protocol envelope, never forward a call signal as raw JSON. */
    if ((payload == -1 && member(&doc, 0, "type") == -1) ||
        !strcmp(type, "device.profile") || !strcmp(type, "ai.caption") ||
        !strcmp(type, "call.incoming") || !strcmp(type, "call.accept") || !strcmp(type, "call.reject") ||
        !strcmp(type, "call.hangup"))
        return XIAOTAI_ERR_NOT_FOUND;
    static const char *const names[] = {"call_incoming", "callee_answered", "call_cancel",
                                         "call_reject", "room_cancel"};
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++) {
        if (strcmp(type, names[i]))
            continue;
        event.kind = (xiaotai_cloud_service_signal_kind)i;
        if (payload < 0 || tokens[payload].type != XIAOTAI_JSON_OBJECT ||
            !signal_field(&doc, payload, "room_id", event.room_id, sizeof event.room_id) ||
            !signal_field(&doc, payload, "caller_id", event.caller_id, sizeof event.caller_id) ||
            !event.room_id[0] || (!event.caller_id[0] && event.kind == XIAOTAI_CLOUD_SERVICE_CALL_INCOMING) ||
            !atomic_load(&s->receiving))
            break;
        return xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, NULL, &event, sizeof event)
                   ? XIAOTAI_FAIL : XIAOTAI_OK;
    }
    return XIAOTAI_OK;
}

/* Offline diagnostics share the production profile encoder and contact parser.
 * No session, transport callbacks or borrowed addresses escape into the replay. */
typedef xiaotai_cloud_service_selftest_result Diagnostic;
typedef struct {
    Contact items[4];
    ContactStats stats;
} DemoBook;
typedef struct {
    Request request;
    char device[XIAOTAI_ENDPOINT_URL_MAX], call[XIAOTAI_ENDPOINT_URL_MAX];
    xiaotai_api_loopback_t server;
    xiaotai_api_t api;
    xiaotai_api_binding_t binding;
    Identity identity;
    char token[64];
    DemoBook book, saved;
} Replay;

static bool replay_addresses(Replay *w, const Session *s, const xiaotai_cloud_service_session_options *opts)
{
    if (s) {
        // The caller pins s. Discovery may retry after failure, but never
        // rewrites a published table. Read neither partial results nor auth.
        unsigned state = atomic_load(&s->discovery);
        if (state == DISCOVERY_FAILED)
            return false;
        if (state == DISCOVERY_READY) {
            const char *device = xiaotai_discovery_find(&s->services, "device");
            const char *call = xiaotai_discovery_find(&s->services, "call");
            if (xiaotai_endpoint_http(device, true, w->device, sizeof w->device))
                return false;
            // A missing call service only fails the contacts stage.
            (void)xiaotai_endpoint_http(call, true, w->call, sizeof w->call);
            return true;
        }
        opts = &s->opts;
    }
    if (!opts) {
        strcpy(w->device, "http://device.example.test");
        strcpy(w->call, "http://call.example.test");
        return true;
    }
    if (xiaotai_discovery_url(opts->override_base, opts->builtin_url, w->device, sizeof w->device, NULL))
        return false;
    char *path = strchr(w->device + strlen("http://"), '/');
    if (path)
        *path = 0;
    strcpy(w->call, w->device);
    return true;
}

static xiaotai_err_t replay_contacts(Replay *w)
{
    size_t n, count;
    Request *r = &w->request;
    xiaotai_err_t e = xiaotai_api_contacts(&w->api, w->call, w->token, &n, NULL);
    if (e)
        return e;
    if (xiaotai_json_parse(r->body, n, r->tokens, sizeof r->tokens / sizeof *r->tokens, &count, &r->doc))
        return XIAOTAI_ERR_INVALID_RESPONSE;
    ContactStats stats = {0};
    e = read_contacts(&r->doc, w->book.items, 4, &stats);
    if (!e)
        w->book.stats = stats;
    return e;
}

static bool replay_faults(Replay *w, const xiaotai_api_auth_t *auth, Diagnostic *out)
{
    static const struct {
        xiaotai_api_fault_t fault;
        xiaotai_err_t expected;
    } cases[] = {
        {XIAOTAI_API_FAULT_401, XIAOTAI_FAIL},
        {XIAOTAI_API_FAULT_404, XIAOTAI_FAIL},
        {XIAOTAI_API_FAULT_500, XIAOTAI_FAIL},
        {XIAOTAI_API_FAULT_TIMEOUT, XIAOTAI_ERR_TIMEOUT},
        {XIAOTAI_API_FAULT_BAD_JSON, XIAOTAI_ERR_INVALID_RESPONSE},
        {XIAOTAI_API_FAULT_TRUNCATED, XIAOTAI_FAIL},
        {XIAOTAI_API_FAULT_OVERSIZE, XIAOTAI_ERR_INVALID_SIZE},
        {XIAOTAI_API_FAULT_CODE, XIAOTAI_FAIL},
    };
    memcpy(&w->saved, &w->book, sizeof w->book);
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        w->server.fault = cases[i].fault;
        xiaotai_err_t e = replay_contacts(w);
        // The contact decoder rejects a non-200 business code as an invalid envelope.
        xiaotai_err_t expected = cases[i].fault == XIAOTAI_API_FAULT_CODE
                                     ? XIAOTAI_ERR_INVALID_RESPONSE : cases[i].expected;
        if (w->server.fault == XIAOTAI_API_FAULT_NONE) {
            ++out->faults_total;
            if (e == expected && !memcmp(&w->saved, &w->book, sizeof w->book))
                ++out->faults_safe;
        }
        // Distinguish an erroneous successful write from the original token.
        strcpy(w->token, "kept");
        w->server.fault = cases[i].fault;
        e = xiaotai_api_login(&w->api, w->device, auth, w->token, sizeof w->token, NULL);
        if (w->server.fault == XIAOTAI_API_FAULT_NONE) {
            ++out->faults_total;
            if (e == cases[i].expected && !strcmp(w->token, "kept"))
                ++out->faults_safe;
        }
        strcpy(w->token, w->server.session);
    }
    return out->faults_total == 16 && out->faults_safe == 16;
}

static bool replay(Replay *w, const xiaotai_cloud_service_profile_fields *f, Diagnostic *out)
{
    static const char malformed[] = "{\"payload\":{\"device_id\":1}}";
    w->server = (xiaotai_api_loopback_t){.device_id = "loop-device", .device_key = "loop-device-key",
                                         .fingerprint = "02:00:00:00:00:01", .session = "loop-session-token",
                                         .fault = XIAOTAI_API_FAULT_TIMEOUT};
    w->api = (xiaotai_api_t){.transport = xiaotai_api_loopback_transport, .transport_ctx = &w->server,
                             .body = w->request.body, .capacity = sizeof w->request.body};
    xiaotai_api_auth_t auth = {.fingerprint = w->server.fingerprint, .unix_s = 1};
    ++out->bind_reports;
    if (xiaotai_api_report(&w->api, w->device, &auth, &w->binding, NULL) != XIAOTAI_ERR_TIMEOUT)
        return false;
    ++out->bind_reports;
    if (xiaotai_api_report(&w->api, w->device, &auth, &w->binding, NULL) ||
        strcmp(w->binding.code, "482913") || w->server.unsigned_reports != 1)
        return false;
    out->demo_code = 482913;
    Identity *id = &w->identity;
    size_t n;
    if (xiaotai_api_grant_parse("auth_grant", malformed, sizeof malformed - 1, id->device_id,
                                sizeof id->device_id, id->device_key, sizeof id->device_key) !=
            XIAOTAI_API_GRANT_MALFORMED ||
        xiaotai_api_loopback_grant(&w->server, w->request.body, sizeof w->request.body, &n) ||
        xiaotai_api_grant_parse("auth_grant", w->request.body, n, id->device_id, sizeof id->device_id,
                                id->device_key, sizeof id->device_key) != XIAOTAI_API_GRANT_IDENTITY)
        return false;
    out->granted = true;
    auth.device_id = id->device_id;
    auth.device_key = id->device_key;
    auth.nonce_high = 1;
    auth.nonce_low = 2;
    if (xiaotai_api_login(&w->api, w->device, &auth, w->token, sizeof w->token, NULL) ||
        strcmp(w->token, w->server.session))
        return false;
    out->logged_in = true;
    if (submit_profile(&w->api, w->device, w->token, f, &w->request, NULL))
        return false;
    out->profiled = true;
    if (!*w->call || replay_contacts(w))
        return false;
    out->contacts = w->book.stats.count;
    out->devices = w->book.stats.devices;
    out->wechat = w->book.stats.wechat;
    return out->contacts == 4 && out->devices == 2 && out->wechat == 2 && replay_faults(w, &auth, out);
}

xiaotai_err_t xiaotai_cloud_service_selftest(const Session *s, const xiaotai_cloud_service_session_options *opts,
                                             const xiaotai_cloud_service_profile_fields *f, Diagnostic *out)
{
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    if (!f || (s && opts))
        return XIAOTAI_ERR_INVALID_ARG;
    if (field(f->version, sizeof f->version, false) || field(f->chip, sizeof f->chip, false) ||
        field(f->board, sizeof f->board, false) || field(f->hw_rev, sizeof f->hw_rev, false) ||
        field(f->family, sizeof f->family, false) ||
        (opts && (field(opts->override_base, sizeof opts->override_base, false) ||
                  field(opts->builtin_url, sizeof opts->builtin_url, false))))
        return XIAOTAI_ERR_INVALID_SIZE;
    if (s) {
        unsigned gate = atomic_load(&s->gate);
        if (gate & DRAINING)
            return XIAOTAI_ERR_INVALID_STATE;
        if (gate & EXCLUSIVE)
            return XIAOTAI_ERR_BUSY;
    }
    Replay *w = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *w);
    if (!w)
        return XIAOTAI_ERR_NO_MEM;
    bool ok = replay_addresses(w, s, opts) && replay(w, f, out);
    out->requests = w->server.requests;
    out->refused = w->server.refused;
    erase(w, sizeof *w);
    xiaotai_mem_free(w);
    return ok && !out->refused ? XIAOTAI_OK : XIAOTAI_FAIL;
}
