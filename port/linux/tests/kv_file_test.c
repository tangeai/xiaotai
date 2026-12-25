// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "kv_backend.h"
#include "../kv_file.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool decode(const char *text, size_t length, unsigned char *data)
{
    if (length != 5 || text[0] != 'v') return false;
    memcpy(data, text + 1, 4);
    return true;
}

static size_t encode(const unsigned char *data, char *text, size_t capacity)
{
    if (capacity < 5 || data[0] == '!') return 0;
    text[0] = 'v';
    memcpy(text + 1, data, 4);
    return 5;
}

int main(void)
{
    char folder[] = "/tmp/xt-kv-XXXXXX";
    assert(mkdtemp(folder) && !setenv("XIAOTAI_STATE_DIR", folder, 1));
    static const xt_linux_record_t format = {
        .space = "legacy", .key = "data", .file = "compat.dat", .bytes = 4,
        .decode = decode, .encode = encode,
    };
    xt_linux_record_t bad = format;
    bad.file = "../outside";
    assert(!xt_linux_kv_map(&bad));
    bad.file = "kv-00";
    assert(!xt_linux_kv_map(&bad));
    assert(xt_linux_kv_map(&format) && !xt_linux_kv_map(&format));
    assert(!chmod(folder,0755));
    assert(xiaotai_kv_backend_init() != XIAOTAI_OK);
    assert(!chmod(folder,0700));
    assert(!xiaotai_kv_backend_init());
    xiaotai_kv_handle_t h;
    assert(xiaotai_kv_backend_open("prefs",false,&h)==XIAOTAI_ERR_NOT_FOUND);
    assert(!xiaotai_kv_backend_open("prefs",true,&h));
    assert(!xiaotai_kv_backend_set_int(h,"vol",XIAOTAI_KV_U8,67));
    assert(!xiaotai_kv_backend_set(h,"face",true,"abc",4));
    assert(!xiaotai_kv_backend_commit(h));
    xiaotai_kv_backend_close(h);
    assert(!xiaotai_kv_backend_open("prefs",true,&h));
    assert(!xiaotai_kv_backend_erase_all(h));
    xiaotai_kv_backend_close(h); /* no commit */
    assert(!xiaotai_kv_backend_open("prefs",false,&h));
    int64_t v=0;
    assert(!xiaotai_kv_backend_get_int(h,"vol",XIAOTAI_KV_U8,&v) && v==67);
    assert(xiaotai_kv_backend_get_int(h,"vol",XIAOTAI_KV_I8,&v)==XIAOTAI_ERR_NOT_FOUND);
    char text[8];
    size_t n=2;
    assert(xiaotai_kv_backend_get(h,"face",true,text,&n)==XIAOTAI_ERR_INVALID_SIZE && n==4);
    assert(!xiaotai_kv_backend_get_str_strict(h,"face",text,&n) && !strcmp(text,"abc"));
    assert(xiaotai_kv_backend_get_blob_strict(h,"face",text,&n)==XIAOTAI_ERR_INVALID_ARG);
    xiaotai_kv_backend_close(h);
    xiaotai_kv_handle_t stale = h;
    char path[256], second[256];
    snprintf(path, sizeof path, "%s/compat.dat", folder);
    snprintf(second, sizeof second, "%s/other", folder);
    assert(!xiaotai_kv_backend_open("legacy", true, &h));
    assert(h != stale && xiaotai_kv_backend_erase_all(stale) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_kv_backend_close(stale);
    assert(xiaotai_kv_backend_set(h, "other", false, "test", 4) == XIAOTAI_ERR_INVALID_ARG);
    assert(!xiaotai_kv_backend_set(h, "data", false, "test", 4));
    assert(!xiaotai_kv_backend_commit(h));
    assert(!xiaotai_kv_backend_set(h, "data", false, "!bad", 4));
    assert(xiaotai_kv_backend_commit(h) != XIAOTAI_OK);
    xiaotai_kv_backend_close(h);
    struct stat st;
    assert(!stat(path, &st) && (st.st_mode & 0777) == 0600);
    assert(!chmod(path, 0644));
    assert(xiaotai_kv_backend_open("legacy", false, &h) != XIAOTAI_OK);
    assert(!chmod(path, 0600) && !link(path, second));
    assert(xiaotai_kv_backend_open("legacy", true, &h) != XIAOTAI_OK);
    assert(!unlink(second) && !xiaotai_kv_backend_open("legacy", true, &h));
    n = sizeof text;
    assert(!xiaotai_kv_backend_get_blob_strict(h, "data", text, &n));
    assert(n == 4 && !memcmp(text, "test", n));
    assert(!xiaotai_kv_backend_erase(h, "data") && !xiaotai_kv_backend_commit(h));
    xiaotai_kv_backend_close(h);
    assert(access(path, F_OK) != 0);
    assert(!symlink("missing", path));
    assert(xiaotai_kv_backend_open("legacy", true, &h) != XIAOTAI_OK);
    assert(!unlink(path));
    snprintf(path, sizeof path, "%s/kv-7072656673", folder);
    assert(!xiaotai_kv_backend_open("prefs",true,&h));
    assert(!xiaotai_kv_backend_erase_all(h) && !xiaotai_kv_backend_commit(h));
    xiaotai_kv_backend_close(h);
    assert(!access(folder, F_OK) && access(path, F_OK) != 0);
    FILE *file = fopen(path, "wb");
    assert(file && fwrite("XTK1", 1, 4, file) == 4 && !fclose(file));
    assert(!chmod(path, 0600));
    assert(xiaotai_kv_backend_open("prefs", true, &h) == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(!unlink(path) && !rmdir(folder));
    puts("storage: typed values, stale handles, rollback, compatibility and private files passed");
    return 0;
}
