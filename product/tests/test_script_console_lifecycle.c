/* Host replay of production console, switch, upload and rollback functions.
 * The generation queue, flash slots and scheduler edges are modeled here. */
#include "xiaotai_script_engine.h"

#include <assert.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CONFIG_STARTER_DUAL_SCRIPT_APP 1
#define CONFIG_STARTER_LUA_APP 1
#define CONFIG_STARTER_AQUARIUM 1
#define SCRIPT_NAMESPACE "scriptdual"
#define APP_PACKAGE_MAX LUA_APP_PACKAGE_MAX
#define ESP_LOGI(tag, ...) ((void)0)
#define ESP_LOGW(tag, ...) ((void)0)

enum {
    ESP_OK, ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_STATE, ESP_ERR_INVALID_CRC,
    ESP_ERR_TIMEOUT, ESP_ERR_NVS_NOT_FOUND, pdTRUE=1, NVS_READONLY=0, SHA2_256=0,
    SCRIPT_LOADER_IDLE=0, STARTER_RUNTIME_WAITING=0,
};
typedef int esp_err_t;
typedef int nvs_handle_t;
typedef enum { SCRIPT_LOCAL, SCRIPT_COMPANION, SCRIPT_ROUTES } starter_script_route_t;
typedef enum { PAGE_HOME, PAGE_AQUARIUM } product_page_t;
typedef enum { SCRIPT_UI_NATIVE, SCRIPT_UI_COMPANION, SCRIPT_UI_AQUARIUM } script_ui_action_t;
typedef struct {
    int64_t submitted_us;
    uint32_t generation, page_epoch, session_generation;
    script_ui_action_t action;
} script_ui_request_t;
typedef struct { bool script; script_ui_request_t request; } product_ui_event_t;
typedef struct { int state; uint32_t session_generation; } starter_runtime_status_t;
typedef lua_app_package_t app_package_t;
typedef lua_app_input_t app_input_t;
typedef lua_app_frame_t app_frame_t;
typedef struct { script_engine_t engine; } active_app_t;
typedef struct {
    uint32_t generation;
    uint16_t size;
    uint8_t digest[32], bytes[APP_PACKAGE_MAX];
} script_record_t;

static const char *const package_keys[SCRIPT_ROUTES][2]={
    {"local0","local1"}, {"companion0","companion1"}
};
static script_record_t s_cached[SCRIPT_ROUTES], s_upload, fixture[2], slots[2];
static size_t slot_size[2];
static uint32_t s_max_generation[SCRIPT_ROUTES];
static unsigned s_slot[SCRIPT_ROUTES], queued, writes, boots;
static bool s_ready=true, s_upload_open, s_rollback_upload, s_installing[SCRIPT_ROUTES];
static bool s_active_rom_entry, enabled, busy;
static atomic_bool s_lua_trial;
static atomic_uint s_loader;
static starter_script_route_t s_upload_route,s_route=SCRIPT_COMPANION;
static void *s_canvas,*s_voice_queue=&s_ready,*stack_top;
static product_page_t s_page=PAGE_HOME;
static uint64_t clock_us;
static int32_t saved[LUA_APP_SAVE_WORDS];
static _Alignas(16) uint8_t heap[LUA_APP_MEMORY_MAX];
static char rom[LUA_APP_SOURCE_MAX];
static size_t rom_size;
static product_ui_event_t queue[2];
static int64_t esp_timer_get_time(void) {return (int64_t)clock_us;}
static uint64_t now_us(void *unused) {(void)unused;return ++clock_us;}
static bool starter_product_script_ready(void) {return true;}
static starter_runtime_status_t starter_runtime_status_snapshot(void)
    {return (starter_runtime_status_t){.state=STARTER_RUNTIME_WAITING};}
static int xQueueSend(void *handle,const product_ui_event_t *event,unsigned wait)
{
    assert(handle==s_voice_queue && !wait && event->script && queued<2);
    queue[queued++]=*event;
    return pdTRUE;
}
static void starter_script_companion_enabled(bool mode)
{
    assert(!busy);
    enabled=mode;
    if (!mode) s_canvas=NULL;
}
static bool lvgl_port_lock(unsigned wait) {(void)wait;return !busy;}
static void lvgl_port_unlock(void) {assert(!busy);}
static void vTaskDelay(unsigned ticks) {(void)ticks;assert(false);}
static bool starter_script_profile_begin(void) {return false;}
static uint64_t starter_script_profile_us(void *unused) {return now_us(unused);}
static void starter_script_profile_end(void) {assert(false);}
static unsigned app_peak(active_app_t *app) {return script_engine_peak(&app->engine);}
static void close_app(active_app_t *app) {script_engine_close(&app->engine);}
static lua_app_result_t open_app(active_app_t *app,const app_package_t *package)
{
    return script_engine_open(&app->engine,package,now_us,NULL,heap,stack_top);
}
static bool load_default_package(script_record_t *record) {*record=fixture[0];return true;}
static bool quarantined(const script_record_t *record) {(void)record;return false;}
static void esp_sha(int type,const uint8_t *data,size_t length,uint8_t *result)
{
    assert(type==SHA2_256);
    /* Exact-byte oracle from the Python SHA-256 of the source packages. */
    memset(result,0,32);
    for (unsigned i=0;i<2;++i)
        if (length==fixture[i].size && !memcmp(data,fixture[i].bytes,length))
            memcpy(result,fixture[i].digest,32);
}
static unsigned slot_index(const char *key)
{
    assert(!strcmp(key,"companion0") || !strcmp(key,"companion1"));
    return key[9]-'0';
}
static esp_err_t nvs_open(const char *name,int access,nvs_handle_t *handle)
{
    assert(!strcmp(name,SCRIPT_NAMESPACE) && access==NVS_READONLY);
    *handle=1;
    return ESP_OK;
}
static void nvs_close(nvs_handle_t handle) {assert(handle==1);}
static esp_err_t nvs_get_blob(nvs_handle_t handle,const char *key,void *out,size_t *size)
{
    unsigned slot=slot_index(key);
    assert(handle==1);
    if (!slot_size[slot]) return ESP_ERR_NVS_NOT_FOUND;
    assert(*size>=slot_size[slot]);
    *size=slot_size[slot];
    memcpy(out,&slots[slot],*size);
    return ESP_OK;
}
static esp_err_t store(const char *key,const void *data,size_t size)
{
    unsigned slot=slot_index(key);
    assert(size<=sizeof(slots[slot]));
    memcpy(&slots[slot],data,size);
    slot_size[slot]=size;
    ++writes;
    return ESP_OK;
}
static int request_result(const char *name,esp_err_t result)
    {assert(!strcmp(name,"script-app"));return result;}
static esp_err_t starter_product_script_status(bool clear) {(void)clear;return ESP_OK;}
static esp_err_t product_open_aquarium_ui(void);
static void render_page(void);

#include "script_console_production.inc"

static void render_page(void) {script_ui_note_page(s_page);}
static esp_err_t product_open_aquarium_ui(void)
{
    s_page=PAGE_AQUARIUM;
    render_page();
    return ESP_OK;
}

static void boot(void)
{
    ++boots;
    enabled=true;
    s_canvas=NULL;
    s_page=PAGE_HOME;
    render_page();
    memset(s_cached,0,sizeof(s_cached));
    memset(s_slot,0,sizeof(s_slot));
    memset(s_max_generation,0,sizeof(s_max_generation));
    load_cached_package(1,SCRIPT_COMPANION);
    s_active_rom_entry=!s_cached[SCRIPT_COMPANION].generation;
    if (s_active_rom_entry) {
        s_cached[SCRIPT_COMPANION]=fixture[0];
        s_max_generation[SCRIPT_COMPANION]=1;
    }
}

static void frame(unsigned engine,bool builtin,uint32_t generation)
{
    assert(enabled && s_page==PAGE_AQUARIUM && s_active_rom_entry==builtin);
    script_record_t *record=&s_cached[SCRIPT_COMPANION];
    app_package_t package;
    assert(record->generation==generation && parse(&package,record->bytes,record->size));
    assert(package.engine==engine);
    if (builtin) {
        package.source=rom;
        package.length=rom_size;
        package.expanded_length=0;
        package.builtin_bytecode=true;
    }
    active_app_t app={0};
    assert(open_app(&app,&package)==LUA_APP_OK);
    int32_t old_age=saved[1];
    for (unsigned i=0;i<60;++i) {
        lua_app_input_t input={.ms=(int32_t)i*33,.x=-1,.y=-1};
        app_frame_t out;
        assert(script_engine_step(&app.engine,&input,saved,&out)==LUA_APP_OK && out.count);
        memcpy(saved,out.state,sizeof(saved));
    }
    assert(saved[1]>old_age && saved[0]==0);
    close_app(&app);
    s_canvas=&s_page;
}

static size_t read_bytes(const char *path,void *output,size_t capacity)
{
    FILE *file=fopen(path,"rb");
    assert(file);
    size_t size=fread(output,1,capacity,file);
    assert(size && size<capacity && !fclose(file));
    return size;
}

int main(int argc,char **argv)
{
    assert(argc==7);
    stack_top=__builtin_frame_address(0);
    for (unsigned i=0;i<2;++i) {
        fixture[i].generation=1;
        fixture[i].size=read_bytes(argv[1+i*2],fixture[i].bytes,sizeof(fixture[i].bytes));
        assert(decode_hex(argv[2+i*2],fixture[i].digest,32));
    }
    rom_size=read_bytes(argv[5],rom,sizeof(rom));
    FILE *sequence=fopen(argv[6],"r");
    assert(sequence);
    boot();
    char line[256];
    while (fgets(line,sizeof(line),sequence)) {
        char *context;
        char *args[5];
        int count=0;
        for (char *token=strtok_r(line," \r\n",&context);token;token=strtok_r(NULL," \r\n",&context)) {
            assert(count<5);
            args[count++]=token;
        }
        assert(count);
        if (!strcmp(args[0],"script-app")) {
            assert(command_script_app(count,args)==ESP_OK);
        } else if (!strcmp(args[0],"aquarium-open")) {
            assert(script_ui_submit(SCRIPT_UI_AQUARIUM)==ESP_OK);
        } else if (!strcmp(args[0],"restart")) {
            assert(!enabled && !s_canvas && !queued);
            boot();
        } else if (!strcmp(args[0],"busy")) {
            busy=true;
        } else if (!strcmp(args[0],"drain")) {
            assert(queued==1);
            if (busy) clock_us+=116273;
            busy=false;
            script_ui_apply_batch(&queue[0].request,1,false);
            assert((atomic_load(&s_script_receipt)&7U)==SCRIPT_UI_APPLIED);
            queued=0;
        } else {
            assert(!strcmp(args[0],"frame") && count==4);
            frame(atoi(args[1]),atoi(args[2]),atoi(args[3]));
        }
    }
    assert(!fclose(sequence) && writes==3 && boots==3 && saved[1]>=5);
    puts("continuous console replay: busy LVGL, ROM, USB Lua/Python, restart, rollback and restart");
}
