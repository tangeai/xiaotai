#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM 1
#define AQUA_SCRIPT_COMMAND 0x2130
enum { ESP_OK, ESP_ERR_INVALID_STATE, ESP_ERR_NO_MEM };
enum { AQUARIUM_ACTIVE=4, STARTER_RUNTIME_CALL_ACTIVE, STARTER_TIRTC_CALL };
typedef int esp_err_t;
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
typedef struct { uint32_t sequence,entry,package,session; } starter_aquarium_script_scope_t;

static struct {
    unsigned phase;
    bool linked,quitting;
    uint32_t generation;
    char peer[8],visit[8];
} s_aqua={.phase=AQUARIUM_ACTIVE,.linked=true,.generation=7,.peer="peer",.visit="visit"};
static uint32_t s_connection_generation=7;
static const char s_call_peer_id[]="peer",s_call_room_id[]="visit";
static uint32_t active_entry=1;
static int64_t clock_ms=1000;
static unsigned calls;
static uint8_t last[14];
static unsigned buffer_used;
static int64_t now_ms(void) { return clock_ms; }
static int64_t esp_timer_get_time(void) { return clock_ms*1000; }
static int session_state(void) { return STARTER_RUNTIME_CALL_ACTIVE; }
static int starter_tirtc_mode(void) { return STARTER_TIRTC_CALL; }
static unsigned starter_tirtc_send_buffer_used(void) { return buffer_used; }
static bool aqua_script_scope_live(starter_aquarium_script_scope_t scope)
{
    return scope.entry==active_entry && scope.package==6 && scope.session==5;
}
static int starter_tirtc_send_command(unsigned command,const void *data,unsigned length)
{
    assert(command==AQUA_SCRIPT_COMMAND && length==sizeof(last));
    memcpy(last,data,length);
    ++calls;
    return -1; /* The SDK attempt did not acknowledge peer delivery. */
}

#include "starter_aquarium_script_channel.inc"

int main(void)
{
    static const char id[]="aquarm";
    starter_aquarium_script_scope_t scope={.sequence=10,.entry=1,.package=6,.session=5};
    aqua_script_channel_tick(clock_ms);
    assert(starter_runtime_aquarium_script_offer(7,id,31,scope,1100000)==ESP_OK);
    assert(!calls);
    assert(starter_runtime_aquarium_script_offer(7,id,32,scope,1100000)==ESP_ERR_NO_MEM);
    starter_runtime_aquarium_script_write(7,id,33);
    aqua_script_channel_tick(++clock_ms);
    assert(calls==1 && last[10]==31);
    aqua_script_receive(7,last,sizeof(last));
    int32_t value;
    assert(starter_runtime_aquarium_script_read(7,id,&value) && value==31);
    clock_ms=1300;
    aqua_script_channel_tick(clock_ms);
    assert(calls==1);

    assert(starter_runtime_aquarium_script_offer(7,id,34,scope,1400000)==ESP_OK);
    clock_ms=1400;
    aqua_script_channel_tick(clock_ms);
    assert(calls==1);
    assert(starter_runtime_aquarium_script_offer(7,id,35,scope,1600000)==ESP_OK);
    ++active_entry;
    aqua_script_channel_tick(++clock_ms);
    assert(calls==1);
    assert(starter_runtime_aquarium_script_offer(7,id,36,scope,1600000)==ESP_ERR_INVALID_STATE);

    scope.entry=active_entry;
    buffer_used=9000;
    clock_ms=1700;
    assert(starter_runtime_aquarium_script_offer(7,id,37,scope,1800000)==ESP_OK);
    aqua_script_channel_tick(clock_ms);
    clock_ms=1800;
    buffer_used=0;
    aqua_script_channel_tick(clock_ms);
    assert(calls==1);
    return 0;
}
