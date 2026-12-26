// SPDX-License-Identifier: MIT
#include "kv_backend.h"
#include "liot_fs_api.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>

extern int fail_sync, fail_rename, short_write;
static void verify(void)
{
    xiaotai_kv_handle_t h;
    int64_t value = 0;
    char buf[8];
    size_t n = 2;
    assert(!xiaotai_kv_backend_open("a", false, &h));
    assert(xiaotai_kv_backend_get(h, "name", true, buf, &n) == XIAOTAI_ERR_INVALID_SIZE);
    assert(n == 5 && !xiaotai_kv_backend_get(h, "name", true, buf, &n) && !strcmp(buf, "test"));
    assert(xiaotai_kv_backend_get(h, "name", false, buf, &n) == XIAOTAI_ERR_NOT_FOUND);
    assert(xiaotai_kv_backend_get_blob_strict(h, "name", buf, &n) == XIAOTAI_ERR_INVALID_ARG);
    assert(!xiaotai_kv_backend_get_int(h, "vol", XIAOTAI_KV_I64, &value) && value == -7);
    assert(xiaotai_kv_backend_erase_all(h) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_kv_backend_close(h);
    assert(xiaotai_kv_backend_get(h, "name", false, buf, &n) == XIAOTAI_ERR_INVALID_STATE);
}

int main(void)
{
    xiaotai_kv_handle_t h, other;
    assert(!xiaotai_kv_backend_init());
    assert(xiaotai_kv_backend_open("a", false, &h) == XIAOTAI_ERR_NOT_FOUND);
    assert(!xiaotai_kv_backend_open("a", true, &h));
    assert(xiaotai_kv_backend_open("b", true, &other) == XIAOTAI_ERR_BUSY);
    assert(!xiaotai_kv_backend_set(h, "name", true, "temp", 5));
    assert(!xiaotai_kv_backend_set_int(h, "vol", XIAOTAI_KV_I64, -7));
    assert(!xiaotai_kv_backend_commit(h));
    assert(!xiaotai_kv_backend_set(h, "name", true, "test", 5));
    assert(!xiaotai_kv_backend_commit(h));
    xiaotai_kv_backend_close(h);
    verify();
    int *failures[] = {&fail_sync, &fail_rename, &short_write};
    for (unsigned i = 0; i < 3; ++i) {
        *failures[i] = 1;
        assert(!xiaotai_kv_backend_open("a", true, &h));
        assert(!xiaotai_kv_backend_erase_all(h));
        assert(xiaotai_kv_backend_commit(h) == XIAOTAI_FAIL);
        xiaotai_kv_backend_close(h);
        *failures[i] = 0;
        verify();
        assert(!liot_file_exist("xt3_kv.tmp"));
    }
    FILE *broken = fopen("xt3_61", "wb");
    assert(broken && fwrite("XKV\1\1", 1, 5, broken) == 5 && !fclose(broken));
    assert(xiaotai_kv_backend_open("a", true, &h) == XIAOTAI_FAIL);
    assert(!xiaotai_kv_backend_open("b", true, &h));
    xiaotai_kv_backend_close(h);
    return 0;
}
