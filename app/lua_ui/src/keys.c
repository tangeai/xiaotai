// SPDX-License-Identifier: MIT
/* The standard keys as scripts see them, and what became of the old names. */
#include <string.h>
#include "internal.h"

static const char *const names[LUA_UI_KEYS] = {"main", "vol_up", "vol_down", "ptt", "call", "aux1", "aux2"};
static const struct { const char *was, *now; } old[] = {{"contact", "call"}, {"volume_up", "vol_up"}, {"volume_down", "vol_down"}};
enum { OLD = sizeof old / sizeof *old };

const char *lu_key_name(int k) { return names[k]; }
bool lu_has_key(const lua_ui_t *ui, int k)
{
    const uint32_t keys = ui->host.keys;
    return (keys & LUA_UI_KEYS_TOLD) && (keys & LUA_UI_KEY_BIT(k));
}

/* ---- ui.keys ---- */
static int no_key(lua_State *L)
{
    const char *s = lua_tostring(L, 2);
    for (int i = 0; s && i < OLD; ++i) if (!strcmp(s, old[i].was)) return luaL_error(L, "按键名 \"%s\" 已经改成 \"%s\"", s, old[i].now);
    return luaL_error(L, "没有叫 \"%s\" 的键，只有 main vol_up vol_down ptt call aux1 aux2", s ? s : "?");
}
static int key_write(lua_State *L) { return luaL_error(L, "ui.keys 只读，不能改 \"%s\"", luaL_tolstring(L, 2, NULL)); }
void lu_push_keys(lua_State *L)
{
    lua_createtable(L, 0, 0); /* always empty, so that a write is noticed; the answers are behind it */
    lua_createtable(L, 0, LUA_UI_KEYS); for (int k = 0; k < LUA_UI_KEYS; ++k) { lua_pushboolean(L, lu_has_key(lu_get(L), k)); lua_setfield(L, -2, names[k]); }
    lua_createtable(L, 0, 2); lua_pushcfunction(L, no_key); lua_setfield(L, -2, "__index"); lua_pushboolean(L, 0); lua_setfield(L, -2, "__metatable"); lua_setmetatable(L, -2);
    lua_createtable(L, 0, 3); lua_insert(L, -2); lua_setfield(L, -2, "__index"); lua_pushcfunction(L, key_write); lua_setfield(L, -2, "__newindex"); lua_pushboolean(L, 0); lua_setfield(L, -2, "__metatable"); lua_setmetatable(L, -2);
}

/* ---- old names in a script ---- */
/* A comparison with a name that never comes is just false: the key would go
 * dead without a word. So the text is read once at opening. Strings count, and
 * fields of a table that lists keys; comments, long strings, variables, page
 * names and fields of anything else do not. */
typedef struct { const char *p, *end, *at; size_t n; int line, start; char kind; } lex_t; /* kind: n name, s string, 0 end, else the character */
static bool letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (c >= '0' && c <= '9'); }
static bool skip_long(lex_t *l) /* at [[ or [=[ : over the whole of it */
{
    const char *p = l->p + 1; size_t eq = 0; while (p < l->end && *p == '=') { ++p; ++eq; }
    if (p >= l->end || *p != '[') return false;
    for (; p < l->end; ++p) {
        if (*p == '\n') ++l->line;
        if (*p != ']') continue;
        const char *q = p + 1; size_t k = 0; while (q < l->end && *q == '=') { ++q; ++k; }
        if (q < l->end && *q == ']' && k == eq) { l->p = q + 1; return true; }
    }
    l->p = l->end; return true;
}
static void next(lex_t *l)
{
    for (; l->p < l->end; ++l->p) {
        const char c = *l->p; if (c == '\n') { ++l->line; continue; }
        if (c == ' ' || c == '\t' || c == '\r') continue;
        if (c == '-' && l->p + 1 < l->end && l->p[1] == '-') {
            l->p += 2; if (l->p < l->end && *l->p == '[' && skip_long(l)) { --l->p; continue; }
            while (l->p < l->end && *l->p != '\n') ++l->p;
            --l->p; continue;
        }
        l->at = l->p; l->start = l->line; l->n = 1; l->kind = c;
        if (letter(c)) { while (l->p < l->end && letter(*l->p)) ++l->p; l->n = (size_t)(l->p - l->at); l->kind = 'n'; return; }
        if (c == '[' && skip_long(l)) { l->kind = 'l'; return; }
        if (c != '"' && c != '\'') { ++l->p; return; }
        for (++l->p; l->p < l->end && *l->p != c && *l->p != '\n'; ++l->p) if (*l->p == '\\' && l->p + 1 < l->end && *++l->p == '\n') ++l->line;
        ++l->at; l->n = (size_t)(l->p - l->at); l->kind = 's'; if (l->p < l->end) ++l->p;
        return;
    }
    l->kind = 0; l->n = 0; l->at = l->end;
}
static bool is(const lex_t *t, const char *s) { return t->n == strlen(s) && !memcmp(t->at, s, t->n); }
const char *lu_old_key(const char *source, size_t length, int *line, const char **now)
{
    lex_t a = {.p = source, .end = source + length, .line = 1}, b = a, t = a, after; int depth = 0; /* b: one token back, a: two back */
    struct { int line; bool keys, pages; } in[16] = {{0, false, false}};
    for (next(&t); t.kind; a = b, b = t, next(&t)) {
        const int top = depth < 16 ? depth : 15; if (t.kind == '{') { if (++depth < 16) in[depth].line = 0, in[depth].keys = false, in[depth].pages = is(&b, "pages") || (b.kind == '(' && is(&a, "pages")); continue; }
        if (t.kind == '}') { if (depth) --depth; continue; }
        if (t.kind != 'n' && t.kind != 's') continue;
        after = t; next(&after); const bool opens = b.kind == '{' || b.kind == ',' || b.kind == ';', field = t.kind == 'n' && opens && after.kind == '=' && depth, item = t.kind == 's' && opens && depth;
        for (int i = 0; i < OLD; ++i) {
            if (!is(&t, old[i].was)) continue;
            *line = t.start; *now = old[i].now;
            if (i) { if (t.kind == 's' || field || b.kind == '.') return old[i].was; }
            else if (t.kind == 's') { if (!((b.kind == '(' && is(&a, "go")) || (b.kind == '=' && is(&a, "start")))) return old[i].was; }
            else if (b.kind == '.' && is(&a, "keys")) return old[i].was;
            else if (field) in[top].line = t.start; /* a contact of what? the neighbours tell */
        }
        if (field && is(&t, "start")) in[top].pages = true;
        if (field || item) for (int k = 0; k < LUA_UI_KEYS; ++k) in[top].keys |= k != LUA_UI_KEY_CALL && is(&t, names[k]);
        if (depth && in[top].line && in[top].keys && !in[top].pages && depth < 16) { *line = in[top].line; *now = old[0].now; return old[0].was; }
    }
    return NULL;
}
