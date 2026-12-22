/* Product-owned SDK lifetime admission. No SDK call, wait, allocation or
 * atomic helper runs inside the bounded SMP metadata critical section.
 * OPEN -> QUIET (stop new calls, media still owns teardown) -> READY -> SENT
 * -> completion. Unknown inbound errors start READY, without touching media.
 * A handle may only be borrowed after adoption by its SDK success callback. */
#define CONN_CALL_SLOTS 12U
enum { CONN_CALL_OPEN = 1, CONN_CALL_QUIET, CONN_CALL_READY, CONN_CALL_SENT };
typedef struct {
    tirtc_conn_t connection;
    unsigned references, serial, state;
} conn_call_slot_t;
static conn_call_slot_t s_conn_calls[CONN_CALL_SLOTS];
static unsigned s_conn_serial, s_conn_requested, s_conn_submitted;
static unsigned s_conn_completed, s_conn_external, s_conn_errors, s_conn_full;
static bool s_conn_fault;
/* 0=normal, 1=SDK stopping, 2=global Uninit owns all remaining SDK objects. */
static unsigned s_conn_shutdown;

static conn_call_slot_t *conn_calls_find(tirtc_conn_t connection)
{
    if (!connection) return NULL;
    for (unsigned i = 0; i < CONN_CALL_SLOTS; ++i)
        if (s_conn_calls[i].connection == connection) return &s_conn_calls[i];
    return NULL;
}

/* Caller holds metadata lock. A closing entry cannot be reopened/adopted. */
static conn_call_slot_t *conn_calls_insert(tirtc_conn_t connection)
{
    for (unsigned i = 0; i < CONN_CALL_SLOTS; ++i) {
        if (s_conn_calls[i].connection) continue;
        s_conn_calls[i] = (conn_call_slot_t){
            .connection = connection, .serial = ++s_conn_serial,
            .state = CONN_CALL_OPEN};
        return &s_conn_calls[i];
    }
    ++s_conn_full;
    s_conn_fault = true;
    return NULL;
}

static bool conn_calls_adopt(tirtc_conn_t connection)
{
    if (!connection) return false;
    unsigned token = rtos_enter_critical();
    if (s_conn_shutdown) { rtos_exit_critical(token); return false; }
    conn_call_slot_t *p = conn_calls_find(connection);
    if (!p) p = conn_calls_insert(connection);
    bool ok = p && p->state == CONN_CALL_OPEN;
    rtos_exit_critical(token);
    return ok;
}

static int conn_calls_borrow(tirtc_conn_t connection)
{
    unsigned token = rtos_enter_critical();
    conn_call_slot_t *p = conn_calls_find(connection);
    int rc = s_conn_shutdown ? TIRTC_E_BUSY : !p ? TIRTC_E_INVALID_HANDLE :
             p->state != CONN_CALL_OPEN ? TIRTC_E_BUSY : 0;
    if (rc == 0) ++p->references;
    rtos_exit_critical(token);
    return rc;
}

static void conn_calls_release(tirtc_conn_t connection)
{
    unsigned token = rtos_enter_critical();
    conn_call_slot_t *p = conn_calls_find(connection);
    if (p && p->references) --p->references;
    else { ++s_conn_errors; s_conn_fault = true; }
    rtos_exit_critical(token);
}

static void conn_calls_quiesce(tirtc_conn_t connection)
{
    unsigned token = rtos_enter_critical();
    conn_call_slot_t *p = conn_calls_find(connection);
    if (p && p->state == CONN_CALL_OPEN) {
        p->state = CONN_CALL_QUIET;
        ++s_conn_requested;
    }
    rtos_exit_critical(token);
}

static bool conn_calls_quiet(tirtc_conn_t connection)
{
    unsigned token = rtos_enter_critical();
    conn_call_slot_t *p = conn_calls_find(connection);
    bool quiet = !s_conn_fault && p && p->state == CONN_CALL_QUIET;
    rtos_exit_critical(token);
    return quiet;
}

static unsigned conn_calls_serial(tirtc_conn_t connection)
{
    unsigned token = rtos_enter_critical();
    conn_call_slot_t *p = conn_calls_find(connection);
    unsigned serial = p ? p->serial : 0;
    rtos_exit_critical(token);
    return serial;
}

static bool conn_calls_event_matches(tirtc_conn_t connection, unsigned serial)
{
    return serial && conn_calls_serial(connection) == serial;
}

static void conn_calls_fail(void)
{
    unsigned token = rtos_enter_critical();
    ++s_conn_errors;
    s_conn_fault = true;
    rtos_exit_critical(token);
}

/* Only a live SDK callback may create an unknown entry. Queued/stale product
 * events must use create=false, so they cannot resurrect a freed handle. */
static int conn_calls_close(tirtc_conn_t connection, bool create)
{
    if (!connection) return TIRTC_E_INVALID_HANDLE;
    unsigned token = rtos_enter_critical();
    conn_call_slot_t *p = conn_calls_find(connection);
    if (!p && create && s_conn_shutdown != 2) p = conn_calls_insert(connection);
    int rc = p ? 0 : TIRTC_E_INVALID_HANDLE;
    if (p && p->state == CONN_CALL_OPEN) {
        ++s_conn_requested;
        p->state = CONN_CALL_READY;
    } else if (p && p->state == CONN_CALL_QUIET) p->state = CONN_CALL_READY;
    rtos_exit_critical(token);
    return rc;
}

static int conn_calls_disconnect(tirtc_conn_t connection)
{
    return conn_calls_close(connection, false);
}

static void conn_calls_done(tirtc_conn_t connection)
{
    unsigned token = rtos_enter_critical();
    conn_call_slot_t *p = conn_calls_find(connection);
    if (p) {
        if (p->references) { ++s_conn_errors; s_conn_fault = true; }
        if (p->state == CONN_CALL_OPEN) ++s_conn_external;
        else ++s_conn_completed;
        *p = (conn_call_slot_t){0};
    }
    rtos_exit_critical(token);
}

/* Media worker is the sole submitter. SDK completion may synchronously clear
 * the slot; serial protects the result path if a different handle reuses it. */
static void conn_calls_service(void)
{
    for (unsigned i = 0; i < CONN_CALL_SLOTS; ++i) {
        unsigned token = rtos_enter_critical();
        conn_call_slot_t *p = &s_conn_calls[i];
        tirtc_conn_t close = NULL;
        unsigned serial = p->serial;
        if (p->connection && p->state == CONN_CALL_READY && !p->references) {
            p->state = CONN_CALL_SENT;
            ++s_conn_submitted;
            close = p->connection;
        }
        rtos_exit_critical(token);
        if (!close) continue;
        int rc = (TiRtcDisconnect)(close);
        if (rc < 0) {
            token = rtos_enter_critical();
            p = &s_conn_calls[i];
            if (p->connection == close && p->serial == serial) {
                ++s_conn_errors;
                s_conn_fault = true; /* Keep admission closed; never retry blindly. */
            }
            rtos_exit_critical(token);
        }
        BK_LOGI(TAG, "XLC sdk-close serial=%u rc=%d\n", serial, rc);
    }
}

static bool conn_calls_busy(void)
{
    unsigned token = rtos_enter_critical();
    bool busy = s_conn_fault;
    for (unsigned i = 0; i < CONN_CALL_SLOTS; ++i)
        busy |= s_conn_calls[i].connection && s_conn_calls[i].state != CONN_CALL_OPEN;
    rtos_exit_critical(token);
    return busy;
}

static bool conn_calls_fault(void)
{
    unsigned token = rtos_enter_critical();
    bool fault = s_conn_fault;
    rtos_exit_critical(token);
    return fault;
}

static void conn_calls_stop_admission(void)
{
    unsigned token = rtos_enter_critical();
    s_conn_shutdown = 1;
    rtos_exit_critical(token);
}

/* Nano Uninit suppresses per-connection callbacks. Never hand it a product
 * record or borrowed API. The caller uses the existing reboot fallback if
 * this cannot be established; there is no unsafe soft-reset shortcut. */
static bool conn_calls_can_uninit(void)
{
    unsigned token = rtos_enter_critical();
    bool safe = s_conn_shutdown == 1 && !s_conn_fault;
    for (unsigned i = 0; i < CONN_CALL_SLOTS; ++i)
        safe &= !s_conn_calls[i].connection && !s_conn_calls[i].references;
    if (safe) s_conn_shutdown = 2;
    rtos_exit_critical(token);
    return safe;
}

static void conn_calls_after_uninit(void)
{
    unsigned token = rtos_enter_critical();
    s_conn_shutdown = 0;
    rtos_exit_critical(token);
}

static int conn_calls_command(tirtc_conn_t connection, uint32_t command,
                               const void *data, uint32_t length)
{
    int rc = conn_calls_borrow(connection);
    if (rc != 0) return rc;
    rc = (TiRtcSendCommand)(connection, command, data, length);
    conn_calls_release(connection);
    return rc;
}

static int conn_calls_subscribe(tirtc_conn_t connection, uint8_t stream)
{
    int rc = conn_calls_borrow(connection);
    if (rc != 0) return rc;
    rc = (TiRtcSubscribeAudio)(connection, stream);
    conn_calls_release(connection);
    return rc;
}

static void conn_calls_log(void)
{
    unsigned token = rtos_enter_critical();
    unsigned live = 0, pending = 0, refs = 0;
    for (unsigned i = 0; i < CONN_CALL_SLOTS; ++i) {
        conn_call_slot_t *p = &s_conn_calls[i];
        live += p->connection != NULL;
        pending += p->connection && p->state != CONN_CALL_OPEN;
        refs += p->references;
    }
    unsigned requested=s_conn_requested, submitted=s_conn_submitted;
    unsigned completed=s_conn_completed, external=s_conn_external;
    unsigned errors=s_conn_errors, full=s_conn_full;
    rtos_exit_critical(token);
    BK_LOGI(TAG, "XLC calls live=%u refs=%u requested=%u submitted=%u completed=%u pending=%u external=%u errors=%u full=%u\n",
        live, refs, requested, submitted, completed, pending, external, errors, full);
}
