// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "kv_backend.h"
#include "../rv1106/legacy_store.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int main(void)
{
    char folder[] = "/tmp/xt-kv-XXXXXX";
    assert(mkdtemp(folder) && !setenv("XIAOTAI_STATE_DIR", folder, 1));
    assert(xt_linux_map_legacy_storage());
    assert(!xiaotai_kv_backend_init());
    xiaotai_kv_handle_t h;
    size_t n;
    char path[256];
    snprintf(path,sizeof path,"%s/identity.json",folder);
    FILE *fp=fopen(path,"wb");
    assert(fp);
    fputs("{\"device_id\":\"unit\",\"device_key\":\"fixture\"}",fp);
    assert(!fclose(fp) && !chmod(path,0600));
    assert(!xiaotai_kv_backend_open("identity",true,&h));
    unsigned char record[322]={0};
    n=sizeof(record);
    assert(!xiaotai_kv_backend_get(h,"identity",false,record,&n) && n==322);
    assert(!strcmp((char *)record,"unit") && !strcmp((char *)record+65,"fixture"));
    memcpy(record+65,"updated",8);
    assert(!xiaotai_kv_backend_set(h,"identity",false,record,n));
    assert(!xiaotai_kv_backend_commit(h));
    xiaotai_kv_backend_close(h);
    struct stat st;
    assert(!stat(path,&st) && (st.st_mode&0777)==0600);
    assert(!chmod(path,0644));
    assert(xiaotai_kv_backend_open("identity",false,&h)!=XIAOTAI_OK);
    assert(!chmod(path,0600) && !xiaotai_kv_backend_open("identity",true,&h));
    assert(!xiaotai_kv_backend_get(h,"identity",false,record,&n) && !strcmp((char *)record+65,"updated"));
    assert(!xiaotai_kv_backend_erase(h,"identity") && !xiaotai_kv_backend_commit(h));
    xiaotai_kv_backend_close(h);
    assert(access(path,F_OK)!=0);
    assert(!symlink("missing",path));
    assert(xiaotai_kv_backend_open("identity",true,&h)!=XIAOTAI_OK);
    assert(!unlink(path));
    fp=fopen(path,"wb");
    assert(fp);
    fputs("{\"device_id\":\"unit\",\"device_key\":\"a\\u0000b\"}",fp);
    assert(!fclose(fp) && !chmod(path,0600));
    assert(xiaotai_kv_backend_open("identity",false,&h)==XIAOTAI_ERR_INVALID_RESPONSE);
    assert(!unlink(path) && !rmdir(folder));
    puts("storage: legacy binding round trip, invalid format and permissions passed");
    return 0;
}
