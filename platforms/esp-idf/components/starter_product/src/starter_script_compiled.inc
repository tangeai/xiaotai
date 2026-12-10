/* A single boot-local, worker-produced Lua chunk. Only text verified against
 * the package SHA can produce this cache. Neither USB nor NVS provides a
 * binary chunk. The package owner and loader state protect its lifetime. */
enum {
    SCRIPT_SOURCE_COLD_WAIT_US=800000,
    SCRIPT_SOURCE_COLD_CPU_US=120000,
};

typedef struct {
    starter_script_route_t route;
    uint32_t generation;
    uint8_t digest[32];
} script_compiled_key_t;

static EXT_RAM_BSS_ATTR struct {
    char bytes[LUA_APP_COMPILED_MAX];
    script_compiled_key_t key;
    size_t size;
    uint32_t checksum;
} s_compiled;

static uint32_t compiled_checksum(const char *bytes,size_t size)
{
    /* Detect accidental RAM corruption. The source SHA and writer ownership,
     * rather than this checksum, establish where the chunk came from. */
    uint32_t hash=2166136261U;
    for (size_t i=0;i<size;++i)
        hash=(hash^(uint8_t)bytes[i])*16777619U;
    return hash;
}

static script_compiled_key_t compiled_key(starter_script_route_t route,const script_record_t *record)
{
    script_compiled_key_t key={.route=route,.generation=record->generation};
    memcpy(key.digest,record->digest,sizeof(key.digest));
    return key;
}

static bool select_compiled(lua_app_package_t *program,starter_script_route_t route,
                            const script_record_t *record)
{
    if (program->engine!=SCRIPT_HOST_LUA || program->builtin_bytecode ||
        !record->generation || route!=s_compiled.key.route ||
        record->generation!=s_compiled.key.generation ||
        memcmp(record->digest,s_compiled.key.digest,sizeof(record->digest)) ||
        s_compiled.size<6 || s_compiled.size>sizeof(s_compiled.bytes) ||
        memcmp(s_compiled.bytes,aquarium_builtin_start,6) ||
        compiled_checksum(s_compiled.bytes,s_compiled.size)!=s_compiled.checksum) return false;
    program->source=s_compiled.bytes;
    program->length=s_compiled.size;
    program->expanded_length=0;
    program->builtin_bytecode=true;
    return true;
}

static lua_compiled_output_t begin_compiled(void)
{
    s_compiled.size=0;
    return (lua_compiled_output_t){.bytes=s_compiled.bytes,.capacity=sizeof(s_compiled.bytes)};
}

static void publish_compiled(script_compiled_key_t key,size_t size)
{
    s_compiled.key=key;
    s_compiled.checksum=compiled_checksum(s_compiled.bytes,size);
    s_compiled.size=size;
}
