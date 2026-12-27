// SPDX-License-Identifier: MIT
/* The only library a script sees. Every function is bounded by its input
 * size or charged, because the instruction hook cannot stop C code. There
 * are no patterns, coroutines, metatables, protected calls or loaders. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "internal.h"

static int l_type(lua_State *L) { luaL_checkany(L, 1); lua_pushstring(L, luaL_typename(L, 1)); return 1; }
static int l_tostring(lua_State *L) { luaL_checkany(L, 1); luaL_tolstring(L, 1, NULL); return 1; }
static int l_tonumber(lua_State *L)
{
    if (lua_type(L, 1) == LUA_TNUMBER) { lua_settop(L, 1); return 1; }
    size_t n; const char *s = lua_tolstring(L, 1, &n);
    if (s && lua_stringtonumber(L, s) == n + 1) return 1;
    lua_pushnil(L); return 1;
}
static int l_next(lua_State *L) { luaL_checktype(L, 1, LUA_TTABLE); lua_settop(L, 2); if (lua_next(L, 1)) return 2; lua_pushnil(L); return 1; }
static int l_pairs(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE); lua_settop(L, 1);
    if (luaL_getmetafield(L, 1, "__index") == LUA_TTABLE) { /* ui.keys: a script walks a copy, the table behind stays out of reach */
        lua_newtable(L); lua_pushnil(L); while (lua_next(L, 2)) { lua_pushvalue(L, -2); lua_insert(L, -2); lua_rawset(L, 3); }
        lua_replace(L, 1);
    }
    lua_pushcfunction(L, l_next); lua_pushvalue(L, 1); lua_pushnil(L); return 3;
}
static int ipairs_next(lua_State *L)
{
    const lua_Integer last = luaL_checkinteger(L, 2); if (last == LUA_MAXINTEGER) { lua_pushnil(L); return 1; } /* nothing after it */
    const lua_Integer i = last + 1; lua_pushinteger(L, i);
    return lua_geti(L, 1, i) == LUA_TNIL ? 1 : 2;
}
static int l_ipairs(lua_State *L) { luaL_checktype(L, 1, LUA_TTABLE); lua_pushcfunction(L, ipairs_next); lua_pushvalue(L, 1); lua_pushinteger(L, 0); return 3; }
static int l_select(lua_State *L)
{
    const int n = lua_gettop(L);
    if (lua_type(L, 1) == LUA_TSTRING && *lua_tostring(L, 1) == '#') { lua_pushinteger(L, n - 1); return 1; }
    lua_Integer i = luaL_checkinteger(L, 1);
    if (i < 0) i = n + i; else if (i > n) i = n;
    luaL_argcheck(L, i >= 1, 1, "超出范围");
    return n - (int)i;
}
static int l_error(lua_State *L) { luaL_where(L, 1); luaL_tolstring(L, 1, NULL); lua_concat(L, 2); return lua_error(L); }
static int l_assert(lua_State *L)
{
    if (lua_toboolean(L, 1)) return lua_gettop(L);
    return luaL_error(L, "%s", luaL_optstring(L, 2, "assert 不成立"));
}
static int l_print(lua_State *L)
{
    lua_ui_t *ui = lu_get(L);
    char line[200] = ""; size_t at = 0;
    for (int i = 1, n = lua_gettop(L); i <= n; ++i) {
        size_t all; const char *s = luaL_tolstring(L, i, &all);
        if (i > 1) { lu_fit(line + at, "  ", sizeof line - at); at += strlen(line + at); }
        lu_fit(line + at, s, sizeof line - at); const size_t put = strlen(line + at); at += put; lua_pop(L, 1);
        if (put < all) break; /* full, or a zero byte */
    }
    lu_charge(L, 100);
    if (ui->host.log) ui->host.log(ui->host.ctx, line);
    return 0;
}

#define MATH1(name, expr) static int m_##name(lua_State *L) { const lua_Number x = luaL_checknumber(L, 1); lua_pushnumber(L, expr); return 1; }
MATH1(sin, sin(x)) MATH1(cos, cos(x)) MATH1(sqrt, sqrt(x))
static void push_int(lua_State *L, lua_Number v) { lua_Integer i; if (lua_numbertointeger(v, &i)) lua_pushinteger(L, i); else lua_pushnumber(L, v); }
static int m_floor(lua_State *L) { if (lua_isinteger(L, 1)) lua_settop(L, 1); else push_int(L, floor(luaL_checknumber(L, 1))); return 1; }
static int m_ceil(lua_State *L) { if (lua_isinteger(L, 1)) lua_settop(L, 1); else push_int(L, ceil(luaL_checknumber(L, 1))); return 1; }
static int m_abs(lua_State *L)
{
    if (lua_isinteger(L, 1)) { const lua_Integer v = lua_tointeger(L, 1); lua_pushinteger(L, v < 0 ? (lua_Integer)(0U - (lua_Unsigned)v) : v); }
    else lua_pushnumber(L, fabs(luaL_checknumber(L, 1)));
    return 1;
}
static int m_atan(lua_State *L) { lua_pushnumber(L, atan2(luaL_checknumber(L, 1), luaL_optnumber(L, 2, 1))); return 1; }
static int extreme(lua_State *L, int op)
{
    int best = 1; luaL_checknumber(L, 1);
    for (int i = 2, n = lua_gettop(L); i <= n; ++i) {
        luaL_checknumber(L, i);
        if (op ? lua_compare(L, best, i, LUA_OPLT) : lua_compare(L, i, best, LUA_OPLT)) best = i;
    }
    lua_pushvalue(L, best); return 1;
}
static int m_min(lua_State *L) { return extreme(L, 0); }
static int m_max(lua_State *L) { return extreme(L, 1); }
static int m_tointeger(lua_State *L) { int ok; const lua_Integer v = lua_tointegerx(L, 1, &ok); if (ok) lua_pushinteger(L, v); else lua_pushnil(L); return 1; }
/* xorshift32, seeded per mount. For looks only. */
int lu_random(lua_State *L)
{
    lua_ui_t *ui = lu_get(L); uint32_t x = ui->random ? ui->random : 0x9e3779b9U;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5; ui->random = x;
    if (lua_gettop(L) == 0) { lua_pushnumber(L, x / 4294967296.0); return 1; }
    lua_Integer a = 1, b = luaL_checkinteger(L, 1);
    if (lua_gettop(L) > 1) { a = b; b = luaL_checkinteger(L, 2); }
    const lua_Unsigned span = (lua_Unsigned)b - (lua_Unsigned)a; luaL_argcheck(L, a <= b && span < 0x7fffffff, 1, "范围不对");
    lua_pushinteger(L, a + (lua_Integer)(x % (uint32_t)(span + 1))); return 1;
}

static size_t clip(lua_Integer i, size_t n) { return i > 0 ? (size_t)i : i == 0 ? 1 : i < -(lua_Integer)n ? 1 : n + (size_t)i + 1; }
static size_t clip_end(lua_Integer i, size_t n) { return i > (lua_Integer)n ? n : i >= 0 ? (size_t)i : i < -(lua_Integer)n ? 0 : n + (size_t)i + 1; }
static int s_len(lua_State *L) { size_t n; luaL_checklstring(L, 1, &n); lua_pushinteger(L, (lua_Integer)n); return 1; }
static int s_sub(lua_State *L)
{
    size_t n; const char *s = luaL_checklstring(L, 1, &n);
    const size_t a = clip(luaL_checkinteger(L, 2), n), b = clip_end(luaL_optinteger(L, 3, -1), n);
    if (a > b) lua_pushliteral(L, ""); else lua_pushlstring(L, s + a - 1, b - a + 1);
    return 1;
}
static int s_rep(lua_State *L)
{
    size_t n; const char *s = luaL_checklstring(L, 1, &n); const lua_Integer k = luaL_checkinteger(L, 2);
    if (k <= 0 || !n) { lua_pushliteral(L, ""); return 1; }
    if ((lua_Unsigned)k > 8192 / n) return luaL_error(L, "string.rep 结果不能超过 8 KB");
    lu_charge(L, (uint32_t)(n * (size_t)k / 16));
    luaL_Buffer b; char *p = luaL_buffinitsize(L, &b, n * (size_t)k);
    for (lua_Integer i = 0; i < k; ++i) memcpy(p + (size_t)i * n, s, n);
    luaL_pushresultsize(&b, n * (size_t)k); return 1;
}
static int s_byte(lua_State *L)
{
    size_t n; const char *s = luaL_checklstring(L, 1, &n); const size_t i = clip(luaL_optinteger(L, 2, 1), n);
    if (i > n) return 0;
    lua_pushinteger(L, (unsigned char)s[i - 1]); return 1;
}
static int s_char(lua_State *L)
{
    char b[16]; const int n = lua_gettop(L); luaL_argcheck(L, n <= 16, 17, "最多 16 个");
    for (int i = 1; i <= n; ++i) { const lua_Integer v = luaL_checkinteger(L, i); luaL_argcheck(L, v >= 0 && v < 256, i, "0 到 255"); b[i - 1] = (char)v; }
    lua_pushlstring(L, b, (size_t)n); return 1;
}
static int change_case(lua_State *L, char from, int delta)
{
    size_t n; const char *s = luaL_checklstring(L, 1, &n); lu_charge(L, (uint32_t)(n / 8));
    luaL_Buffer b; char *p = luaL_buffinitsize(L, &b, n);
    for (size_t i = 0; i < n; ++i) p[i] = s[i] >= from && s[i] <= from + 25 ? (char)(s[i] + delta) : s[i];
    luaL_pushresultsize(&b, n); return 1;
}
static int s_upper(lua_State *L) { return change_case(L, 'a', 'A' - 'a'); }
static int s_lower(lua_State *L) { return change_case(L, 'A', 'a' - 'A'); }
/* %[flags][width][.precision]letter as C defines it, nothing beyond: width and
 * precision have at most two digits, and a letter takes only the flags it knows.
 * The longest result is "%99.99f" of the largest negative number, 410 bytes. */
static const char *spec_end(const char *f, const char *end)
{
    static const struct { char letter; const char *flags; } known[] = {{'d', "-+ 0"}, {'i', "-+ 0"}, {'x', "-0#"}, {'X', "-0#"}, {'f', "-+ 0#"}, {'g', "-+ 0#"}, {'s', "-"}};
    const char *const flags = f; while (f < end && *f && strchr("-+ 0#", *f)) ++f;
    const size_t n = (size_t)(f - flags); for (int k = 0; k < 2 && f < end && *f >= '0' && *f <= '9'; ++k) ++f;
    if (f < end && *f == '.') { ++f; for (int k = 0; k < 2 && f < end && *f >= '0' && *f <= '9'; ++k) ++f; }
    if (f >= end || n > 5) return NULL;
    for (unsigned i = 0; i < sizeof known / sizeof *known; ++i) if (known[i].letter == *f) return strspn(flags, known[i].flags) >= n ? f + 1 : NULL;
    return NULL;
}
static int s_format(lua_State *L)
{
    size_t n; const char *f = luaL_checklstring(L, 1, &n); const char *end = f + n; const int last = lua_gettop(L); int arg = 1;
    lu_charge(L, (uint32_t)(n / 8)); luaL_Buffer b; luaL_buffinit(L, &b);
    while (f < end) {
        if (*f != '%') { luaL_addchar(&b, *f++); continue; }
        if (++f < end && *f == '%') { luaL_addchar(&b, *f++); continue; }
        const char *next = spec_end(f, end); if (!next) { char near[10]; lu_fit(near, f, sizeof near); return luaL_error(L, "格式 \"%%%s\" 不对：只有 %%d %%i %%x %%X %%f %%g %%s %%%%，宽度和小数位最多两位", near); }
        if (++arg > last) return luaL_error(L, "string.format 缺第 %d 个值", arg - 1);
        const char c = next[-1]; char spec[16] = "%", out[420]; size_t k = (size_t)(next - f) - 1, w; memcpy(spec + 1, f, k); ++k; f = next; int r;
        if (c == 's' && k == 1) { luaL_tolstring(L, arg, &w); lu_charge(L, (uint32_t)(4 + w / 16)); luaL_addvalue(&b); continue; }
        if (c == 'f' || c == 'g' || c == 's') spec[k] = c; else { spec[k] = spec[k + 1] = 'l'; spec[k + 2] = c; }
        if (c == 's') r = snprintf(out, sizeof out, spec, luaL_checkstring(L, arg));
        else if (c == 'f' || c == 'g') r = snprintf(out, sizeof out, spec, (double)luaL_checknumber(L, arg));
        else if (c == 'x' || c == 'X') r = snprintf(out, sizeof out, spec, (unsigned long long)luaL_checkinteger(L, arg));
        else r = snprintf(out, sizeof out, spec, (long long)luaL_checkinteger(L, arg));
        w = r < 0 ? 0 : (size_t)r >= sizeof out ? sizeof out - 1 : (size_t)r; lu_charge(L, (uint32_t)(8 + w / 4)); luaL_addlstring(&b, out, w);
    }
    luaL_pushresult(&b); return 1;
}

void lu_fit(char *out, const char *s, size_t size)
{
    size_t n = strlen(s); if (n >= size) { n = size - 1; while (n && ((unsigned char)s[n] & 0xc0) == 0x80) --n; }
    memcpy(out, s, n); out[n] = 0;
}
static size_t step(const char *s, size_t i, size_t n) { ++i; while (i < n && ((unsigned char)s[i] & 0xc0) == 0x80) ++i; return i; }
static int u_len(lua_State *L)
{
    size_t n, k = 0; const char *s = luaL_checklstring(L, 1, &n); lu_charge(L, (uint32_t)(n / 8));
    for (size_t i = 0; i < n; i = step(s, i, n)) ++k;
    lua_pushinteger(L, (lua_Integer)k); return 1;
}
static int u_sub(lua_State *L)
{
    size_t n, k = 0; const char *s = luaL_checklstring(L, 1, &n); lu_charge(L, (uint32_t)(n / 4));
    for (size_t i = 0; i < n; i = step(s, i, n)) ++k;
    const size_t a = clip(luaL_checkinteger(L, 2), k), b = clip_end(luaL_optinteger(L, 3, -1), k);
    if (a > b) { lua_pushliteral(L, ""); return 1; }
    size_t i = 0, from = 0;
    for (size_t c = 1; c <= b; ++c) { if (c == a) from = i; i = step(s, i, n); }
    lua_pushlstring(L, s + from, i - from); return 1;
}
static int u_encode(lua_State *L) { const lua_Integer c = luaL_checkinteger(L, 1); luaL_argcheck(L, c >= 0 && c <= 0x10ffff, 1, "超出范围"); lua_pushfstring(L, "%U", (unsigned long)c); return 1; }

static int t_insert(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE); const lua_Integer n = (lua_Integer)lua_rawlen(L, 1) + 1; lua_Integer at = n;
    if (lua_gettop(L) == 3) {
        at = luaL_checkinteger(L, 2); luaL_argcheck(L, at >= 1 && at <= n, 2, "位置不对"); lu_charge(L, (uint32_t)(n - at));
        for (lua_Integer i = n; i > at; --i) { lua_rawgeti(L, 1, i - 1); lua_rawseti(L, 1, i); }
    } else if (lua_gettop(L) != 2) return luaL_error(L, "table.insert 的参数个数不对");
    lua_rawseti(L, 1, at); return 0;
}
static int t_remove(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE); const lua_Integer n = (lua_Integer)lua_rawlen(L, 1); if (!n) { lua_pushnil(L); return 1; }
    const lua_Integer at = luaL_optinteger(L, 2, n); luaL_argcheck(L, at >= 1 && at <= n, 2, "位置不对"); lu_charge(L, (uint32_t)(n - at));
    lua_rawgeti(L, 1, at);
    for (lua_Integer i = at; i < n; ++i) { lua_rawgeti(L, 1, i + 1); lua_rawseti(L, 1, i); }
    lua_pushnil(L); lua_rawseti(L, 1, n); return 1;
}
static int t_concat(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE); size_t sn; const char *sep = luaL_optlstring(L, 2, "", &sn); const lua_Integer n = (lua_Integer)lua_rawlen(L, 1);
    lu_charge(L, (uint32_t)n * 4); luaL_Buffer b; luaL_buffinit(L, &b);
    for (lua_Integer i = 1; i <= n; ++i) {
        if (i > 1) luaL_addlstring(&b, sep, sn);
        lua_rawgeti(L, 1, i); if (!lua_isstring(L, -1)) return luaL_error(L, "第 %d 项不是文字或数字", (int)i);
        luaL_addvalue(&b);
    }
    luaL_pushresult(&b); return 1;
}
static int t_unpack(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE); const lua_Integer a = luaL_optinteger(L, 2, 1), n = luaL_optinteger(L, 3, (lua_Integer)lua_rawlen(L, 1));
    if (a > n) return 0;
    luaL_argcheck(L, a >= 1 && n - a < 64, 3, "最多 64 项"); luaL_checkstack(L, (int)(n - a + 1), NULL);
    for (lua_Integer i = 0; i <= n - a; ++i) lua_rawgeti(L, 1, a + i);
    return (int)(n - a + 1);
}
static bool less(lua_State *L, int a, int b)
{
    if (lua_isnil(L, 2)) return lua_compare(L, a, b, LUA_OPLT);
    lua_pushvalue(L, 2); lua_pushvalue(L, a < 0 ? a - 1 : a); lua_pushvalue(L, b < 0 ? b - 2 : b); lua_call(L, 2, 1);
    const bool r = lua_toboolean(L, -1); lua_pop(L, 1); return r;
}
/* Stable insertion sort: lists here are short and the cost is charged. */
static int t_sort(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE); lua_settop(L, 2); const lua_Integer n = (lua_Integer)lua_rawlen(L, 1);
    luaL_argcheck(L, n <= 256, 1, "最多排 256 项"); lu_nest(L);
    for (lua_Integer i = 2; i <= n; ++i) {
        lua_rawgeti(L, 1, i); lua_Integer j = i - 1;
        for (; j >= 1; --j) {
            lu_charge(L, 8); lua_rawgeti(L, 1, j);
            if (!less(L, 3, 4)) { lua_pop(L, 1); break; }
            lua_rawseti(L, 1, j + 1);
        }
        lua_rawseti(L, 1, j + 1);
    }
    --lu_get(L)->nest; return 0;
}

static void lib(lua_State *L, const char *name, const luaL_Reg *f, int n)
{
    lua_createtable(L, 0, n); luaL_setfuncs(L, f, 0); lua_setglobal(L, name);
}
/* Reading or writing a global nobody declared is a typo or a use before the
 * local. Silence would leave a hole in the picture. */
static const char *const bases[] = {"ui", "string", "table", "math", "utf8"}; enum { BASES = sizeof bases / sizeof *bases };
static bool global(lua_State *L) { lua_pushglobaltable(L); return lua_rawequal(L, 1, -1); }
static int g_read(lua_State *L)
{
    if (global(L)) return luaL_error(L, "没有叫 \"%s\" 的变量：可能拼错了，或者 local 写在了用它的地方后面", luaL_tolstring(L, 2, NULL));
    for (int i = 0; i < BASES; ++i) { lua_pushstring(L, bases[i]); lua_rawget(L, 3); if (lua_rawequal(L, 1, -1)) { lu_missing(L, bases[i]); break; } lua_pop(L, 1); }
    lua_pushnil(L); return 1;
}
static int g_write(lua_State *L)
{
    if (global(L)) return luaL_error(L, "变量 \"%s\" 要先写 local（函数写 local function）", luaL_tolstring(L, 2, NULL));
    lua_settop(L, 3); lua_rawset(L, 1); return 0;
}
/* One metatable for the globals, ui and the libraries. */
void lu_strict(lua_State *L)
{
    lua_pushglobaltable(L); lua_createtable(L, 0, 3); lua_pushcfunction(L, g_read); lua_setfield(L, -2, "__index"); lua_pushcfunction(L, g_write); lua_setfield(L, -2, "__newindex");
    lua_pushboolean(L, 0); lua_setfield(L, -2, "__metatable");
    for (int i = 0; i < BASES; ++i) { lua_getfield(L, -2, bases[i]); lua_pushvalue(L, -2); lua_setmetatable(L, -2); lua_pop(L, 1); }
    lua_setmetatable(L, -2); lua_pop(L, 1);
}
void lu_open_libs(lua_State *L)
{
    static const luaL_Reg base[] = {{"type", l_type}, {"tostring", l_tostring}, {"tonumber", l_tonumber}, {"next", l_next}, {"pairs", l_pairs},
        {"ipairs", l_ipairs}, {"select", l_select}, {"error", l_error}, {"assert", l_assert}, {"print", l_print}, {NULL, NULL}};
    static const luaL_Reg math[] = {{"floor", m_floor}, {"ceil", m_ceil}, {"abs", m_abs}, {"min", m_min}, {"max", m_max}, {"sin", m_sin}, {"cos", m_cos},
        {"atan", m_atan}, {"sqrt", m_sqrt}, {"random", lu_random}, {"tointeger", m_tointeger}, {NULL, NULL}};
    static const luaL_Reg string[] = {{"len", s_len}, {"sub", s_sub}, {"rep", s_rep}, {"byte", s_byte}, {"char", s_char}, {"format", s_format},
        {"upper", s_upper}, {"lower", s_lower}, {NULL, NULL}};
    static const luaL_Reg utf8[] = {{"len", u_len}, {"sub", u_sub}, {"char", u_encode}, {NULL, NULL}};
    static const luaL_Reg table[] = {{"insert", t_insert}, {"remove", t_remove}, {"concat", t_concat}, {"unpack", t_unpack}, {"sort", t_sort}, {NULL, NULL}};
    lua_pushglobaltable(L); luaL_setfuncs(L, base, 0); lua_pop(L, 1);
    lib(L, "math", math, 13); lib(L, "string", string, 8); lib(L, "utf8", utf8, 3); lib(L, "table", table, 5);
    lua_getglobal(L, "math"); lua_pushnumber(L, 3.14159265358979323846); lua_setfield(L, -2, "pi"); lua_pushnumber(L, HUGE_VAL); lua_setfield(L, -2, "huge"); lua_pop(L, 1);
    /* s:sub(1, 3) works, the metatable itself stays out of reach. */
    lua_pushliteral(L, ""); lua_createtable(L, 0, 2); lua_getglobal(L, "string"); lua_setfield(L, -2, "__index");
    lua_pushboolean(L, 0); lua_setfield(L, -2, "__metatable"); lua_setmetatable(L, -2); lua_pop(L, 1);
}
