set(xiaotai_lua_core
    lapi.c lauxlib.c lcode.c lctype.c ldebug.c ldo.c ldump.c lfunc.c lgc.c llex.c
    lmem.c lobject.c lopcodes.c lparser.c lstate.c lstring.c ltable.c ltm.c
    lundump.c lvm.c lzio.c)
list(TRANSFORM xiaotai_lua_core PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
