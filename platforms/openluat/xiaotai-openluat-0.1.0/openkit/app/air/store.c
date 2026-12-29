#include "liot_fs_api.h"
#include "liot_nv.h"
#include "xt_system.h"
#include <stdio.h>

int air_file_stat(const char *name,liot_stat_s *info){
    if(!info)return -1;
    memset(info,0,sizeof(*info));
    int rc=xt_store_stat(name,&info->size);
    if(!rc)info->type=LIOT_FS_TYPE_FILE;
    return rc;
}
int liot_internal_fs_free_size_get(void){
    uint32_t total,avail;
    return xt_store_info(&total,&avail)?-1:(int)avail;
}
int liot_remove(const char *n){return xt_store_remove(n);}
int liot_rename(const char *a,const char *b){return xt_store_rename(a,b);}
LFILE liot_fopen(const char *n,const char *m){
    void *p=xt_store_open(n,m);
    return p?(intptr_t)p:-1;
}
static void *file_handle(LFILE fd){return fd>0?(void *)(uintptr_t)fd:NULL;}
int liot_fclose(LFILE f){return xt_store_close(file_handle(f));}
int liot_fsync(LFILE f){return xt_store_sync(file_handle(f));}
int liot_ftruncate(LFILE f,uint32_t n){return xt_store_resize(file_handle(f),n);}
int liot_fseek(LFILE f,long n,int whence){return xt_store_seek(file_handle(f),n,whence)<0?-1:0;}
int liot_fread(void *p,uint32_t n,uint32_t count,LFILE f){return count&&n<=UINT32_MAX/count?xt_store_read(file_handle(f),p,n*count):-1;}
int liot_fwrite(const void *p,uint32_t n,uint32_t count,LFILE f){return count&&n<=UINT32_MAX/count?xt_store_write(file_handle(f),p,n*count):-1;}
int liot_nvm_fread(const char *name,void *p,size_t n,size_t count){
    LFILE f=liot_fopen(name,"rb");if(f<0)return -1;
    int rc=liot_fread(p,n,count,f);
    return xt_store_close(file_handle(f))?-1:rc;
}
int liot_nvm_fwrite(const char *name,const void *p,size_t n,size_t count){
    if(!name||!p||!n||count>1048576/n||!count||strlen(name)>44)return -1;
    char tmp[56];
    snprintf(tmp,sizeof(tmp),"%s.pending",name);
    LFILE f=liot_fopen(tmp,"wb");if(f<0)return -1;
    int rc=liot_fwrite(p,n,count,f);
    if(xt_store_sync(file_handle(f)))rc=-1;
    if(xt_store_close(file_handle(f))||rc!=(int)(n*count)||xt_store_rename(tmp,name)){
        xt_store_remove(tmp);return -1;
    }
    return rc;
}
