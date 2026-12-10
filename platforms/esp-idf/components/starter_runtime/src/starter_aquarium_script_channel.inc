/* Migration adapter. Audio, contact validation and approval remain owned by
 * the product call; the script sees one optional best-effort 32-bit value. */
enum {AQUA_SCRIPT_WIRE_SIZE = 14, AQUA_SCRIPT_RATE_MS = 200, AQUA_SCRIPT_TTL_MS = 1000};
typedef struct {
    uint8_t bytes[AQUA_SCRIPT_WIRE_SIZE];
    int64_t received_at;
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    uint64_t deadline_us;
    starter_aquarium_script_scope_t scope;
#endif
} aqua_script_message_t;

static portMUX_TYPE s_aqua_script_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_aqua_script_generation;
static aqua_script_message_t s_aqua_script_rx, s_aqua_script_tx;
static int64_t s_aqua_script_sent;

static void aqua_script_receive(uint32_t generation, const void *data, uint32_t length)
{
    if (!generation || length != AQUA_SCRIPT_WIRE_SIZE || !data || memcmp(data, "XAM1", 4))
        return;
    int64_t received_at = now_ms();
    portENTER_CRITICAL(&s_aqua_script_lock);
    if (generation == s_aqua_script_generation) {
        memcpy(s_aqua_script_rx.bytes, data, length);
        s_aqua_script_rx.received_at = received_at;
    }
    portEXIT_CRITICAL(&s_aqua_script_lock);
}

bool starter_runtime_aquarium_script_read(uint32_t generation, const char id[6], int32_t *value)
{
    *value = -1;
    int64_t now = now_ms();
    portENTER_CRITICAL(&s_aqua_script_lock);
    bool active = generation && generation == s_aqua_script_generation;
    if (active && s_aqua_script_rx.received_at &&
        now - s_aqua_script_rx.received_at <= AQUA_SCRIPT_TTL_MS &&
        !memcmp(s_aqua_script_rx.bytes + 4, id, 6)) {
        const uint8_t *wire = s_aqua_script_rx.bytes + 10;
        uint32_t word = (uint32_t)wire[0] | ((uint32_t)wire[1] << 8) |
                        ((uint32_t)wire[2] << 16) | ((uint32_t)wire[3] << 24);
        *value = word <= INT32_MAX ? (int32_t)word : -1 - (int32_t)(UINT32_MAX - word);
    }
    portEXIT_CRITICAL(&s_aqua_script_lock);
    return active;
}

void starter_runtime_aquarium_script_write(uint32_t generation, const char id[6], int32_t value)
{
    int64_t now = now_ms();
    portENTER_CRITICAL(&s_aqua_script_lock);
    if (generation && generation == s_aqua_script_generation) {
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
        if (s_aqua_script_tx.received_at && s_aqua_script_tx.deadline_us) {
            portEXIT_CRITICAL(&s_aqua_script_lock);
            return;
        }
        s_aqua_script_tx.deadline_us=0;
#endif
        uint8_t *wire = s_aqua_script_tx.bytes;
        memcpy(wire, "XAM1", 4);
        memcpy(wire + 4, id, 6);
        for (unsigned i = 0; i < 4; ++i) wire[10 + i] = (uint32_t)value >> (8 * i);
        s_aqua_script_tx.received_at = now;
    }
    portEXIT_CRITICAL(&s_aqua_script_lock);
}

#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
esp_err_t starter_runtime_aquarium_script_offer(uint32_t generation,const char id[6],int32_t value,
    starter_aquarium_script_scope_t scope,uint64_t deadline_us)
{
    if (!aqua_script_scope_live(scope)) return ESP_ERR_INVALID_STATE;
    esp_err_t result=ESP_ERR_INVALID_STATE;
    portENTER_CRITICAL(&s_aqua_script_lock);
    const uint64_t now=esp_timer_get_time();
    if (generation && generation==s_aqua_script_generation && now<deadline_us) {
        result=ESP_ERR_NO_MEM;
        if (!s_aqua_script_tx.received_at) {
            uint8_t *wire=s_aqua_script_tx.bytes;
            memcpy(wire,"XAM1",4);
            memcpy(wire+4,id,6);
            for (unsigned i=0;i<4;++i) wire[10+i]=(uint32_t)value>>(8*i);
            s_aqua_script_tx.received_at=now/1000;
            s_aqua_script_tx.deadline_us=deadline_us;
            s_aqua_script_tx.scope=scope;
            result=ESP_OK;
        }
    }
    portEXIT_CRITICAL(&s_aqua_script_lock);
    return result;
}
#endif

static void aqua_script_channel_tick(int64_t now)
{
    uint32_t generation = 0;
    if (s_aqua.phase == AQUARIUM_ACTIVE && s_aqua.linked && !s_aqua.quitting &&
        s_aqua.generation == s_connection_generation &&
        session_state() == STARTER_RUNTIME_CALL_ACTIVE &&
        !strcmp(s_aqua.peer, s_call_peer_id) && !strcmp(s_aqua.visit, s_call_room_id))
        generation = s_connection_generation;

    aqua_script_message_t send = {0};
    portENTER_CRITICAL(&s_aqua_script_lock);
    if (generation != s_aqua_script_generation) {
        s_aqua_script_generation = generation;
        s_aqua_script_rx.received_at = s_aqua_script_tx.received_at = 0;
        s_aqua_script_sent = 0;
    }
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    if (s_aqua_script_tx.deadline_us && (uint64_t)esp_timer_get_time()>=s_aqua_script_tx.deadline_us)
        s_aqua_script_tx.received_at=0;
#endif
    if (generation && s_aqua_script_tx.received_at &&
        now - s_aqua_script_sent >= AQUA_SCRIPT_RATE_MS) {
        send = s_aqua_script_tx;
        s_aqua_script_tx.received_at = 0;
        s_aqua_script_sent = now;
    }
    portEXIT_CRITICAL(&s_aqua_script_lock);
    if (send.received_at && now - send.received_at <= AQUA_SCRIPT_TTL_MS &&
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
        (!send.deadline_us || ((uint64_t)esp_timer_get_time()<send.deadline_us &&
                              aqua_script_scope_live(send.scope))) &&
#endif
        starter_tirtc_mode() == STARTER_TIRTC_CALL && starter_tirtc_send_buffer_used() <= 8192U)
        (void)starter_tirtc_send_command(AQUA_SCRIPT_COMMAND, send.bytes, sizeof(send.bytes));
}
