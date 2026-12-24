// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "kv_backend.h"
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
    assert(!xiaotai_kv_backend_open("prefs",true,&h));
    assert(!xiaotai_kv_backend_erase_all(h) && !xiaotai_kv_backend_commit(h));
    xiaotai_kv_backend_close(h);
    assert(!rmdir(folder));
    puts("storage: durable typed transactions and private legacy identity passed");
    return 0;
}
