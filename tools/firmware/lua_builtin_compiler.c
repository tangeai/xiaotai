/* Build-time compiler for the firmware's one trusted Lua demo. */
#include "lauxlib.h"

#include <float.h>
#include <stdint.h>
#include <stdio.h>

_Static_assert(sizeof(lua_Integer) == 8 && sizeof(lua_Number) == 8 &&
               DBL_MANT_DIG == 53 && DBL_MAX_EXP == 1024,
               "ESP32-S3 built-in Lua requires int64 and IEEE binary64");

static int write_chunk(lua_State *state,const void *bytes,size_t size,void *file)
{
    (void)state;
    return fwrite(bytes,1,size,file)!=size;
}

int main(int argc,char **argv)
{
    const uint32_t endian=1;
    if (argc!=3 || *(const unsigned char *)&endian!=1) return 1;
    lua_State *state=luaL_newstate();
    if (!state) return 1;
    if (luaL_loadfilex(state,argv[1],"t")!=LUA_OK) {
        fprintf(stderr,"%s\n",lua_tostring(state,-1));
        lua_close(state);
        return 1;
    }
    FILE *out=fopen(argv[2],"wb");
    int result=1;
    if (out) {
        int dump=lua_dump(state,write_chunk,out,1);
        result=fclose(out)!=0 || dump!=0;
        if (result) remove(argv[2]);
    }
    lua_close(state);
    return result;
}
