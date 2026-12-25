// SPDX-License-Identifier: MIT
#pragma once
#include <cjson/cJSON.h>
#include <stdbool.h>
#include <string.h>
#include <stddef.h>
#include <stdint.h>
#include <math.h>
#include <errno.h>

static inline const cJSON *field(const cJSON *v, const char *key)
{
    return cJSON_IsObject(v) ? cJSON_GetObjectItemCaseSensitive(v,key) : NULL;
}
static inline const char *str(const cJSON *v, const char *key)
{
    const cJSON *s=field(v,key);
    return cJSON_IsString(s) ? s->valuestring : "";
}
static inline bool number(const cJSON *v,const char *key,uint64_t *value)
{
    const cJSON *n=field(v,key);
    if (!cJSON_IsNumber(n) || !isfinite(n->valuedouble) || n->valuedouble<0 ||
        n->valuedouble>9007199254740991.0 || (double)(uint64_t)n->valuedouble!=n->valuedouble) return false;
    *value=(uint64_t)n->valuedouble;
    return true;
}
static inline bool copy_field(char *dst,size_t cap,const char *s)
{
    if (!s || !*s || strlen(s)>=cap) { if (cap) dst[0]=0; return false; }
    memcpy(dst,s,strlen(s)+1);
    return true;
}
#define TAKE(dst,s) copy_field(dst,sizeof(dst),s)
#define SAME(a,b) (strcmp((a),(b))==0)
static inline bool unique_fields(const cJSON *root)
{
    if (!cJSON_IsObject(root)) return false;
    unsigned fields=0;
    for (const cJSON *a=root->child; a; a=a->next) {
        if (++fields>160 || !a->string) return false;
        for (const cJSON *b=root->child; b!=a; b=b->next)
            if (SAME(a->string,b->string)) return false;
    }
    return true;
}
static inline cJSON *document(const void *data,size_t size)
{
    if (!data || !size || size>262144 || memchr(data,0,size)) return NULL;
    const char *s=data,*end=NULL;
    /* Embedded NULs are not representable in the fixed text fields. Guard
       nesting before cJSON allocates its tree on a bounded worker stack. */
    unsigned depth=0;
    bool quoted=false;
    for (size_t i=0;i<size;++i) {
        if (quoted && s[i]=='\\') {
            if (size-i>=6 && !memcmp(s+i,"\\u0000",6)) return NULL;
            ++i;
        } else if (s[i]=='"') quoted=!quoted;
        else if (!quoted && (s[i]=='{' || s[i]=='[')) { if (++depth>32) return NULL; }
        else if (!quoted && (s[i]=='}' || s[i]==']')) { if (!depth) return NULL; --depth; }
    }
    if (quoted || depth) return NULL;
    cJSON *root=cJSON_ParseWithLengthOpts(s,size,&end,0);
    if (!root) return NULL;
    while (end<s+size && strchr(" \r\n\t",*end)) ++end;
    if (end!=s+size || !unique_fields(root)) { cJSON_Delete(root); return NULL; }
    return root;
}
static inline int encode(cJSON *root,char *out,size_t capacity)
{
    bool ok=root && out && capacity>0 && capacity<=262144 &&
        cJSON_PrintPreallocated(root,out,(int)capacity,0);
    cJSON_Delete(root);
    if (ok) return (int)strlen(out);
    if (out && capacity) out[0]=0;
    return -EMSGSIZE;
}
