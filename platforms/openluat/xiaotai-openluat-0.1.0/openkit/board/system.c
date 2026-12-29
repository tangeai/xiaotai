/* All access to native module, modem and storage APIs stays in the BSP. */
#include "common_api.h"
#include "rng.h"
#include "luat_pm.h"
#include "luat_mobile.h"
#include "luat_rtos.h"
#include "lwip/netif.h"
#include "lwip/ip_addr.h"
#include "lfs_port.h"
#include "xt_system.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

extern int xt_lfs_mounted(void);
extern size_t xPortGetMaximumFreeBlockSizeEc(void);
uint32_t xt_heap_max(void){return xPortGetMaximumFreeBlockSizeEc();}
#include "reset.h"
#include "plat_config.h"
#include "exception_dump.h"
#include "exception_process.h"
#include <stddef.h>
#include "xt_internal.h"
/* Only the numeric SDK header is examined. Never copy a dump, task name,
 * assert text, or other register contents out of the device. The existing
 * SDK record may predate this boot or build, so use separate field names. */
static void xt_dump_probe(void){
    unsigned mode=BSP_GetPlatConfigItemValue(PLAT_CONFIG_ITEM_FAULT_ACTION);
    xt_report("diag.action",mode);
    uint32_t start=ecGetDumpStartFlashAddr();
    if(start!=0x6d0000u||ecGetDumpFlashBlockNums()!=4u)return;
    int has=ecFlashDumpOccuredCheck();
    xt_report("diag.sdk_exists",has);
    if(!has)return;
    const volatile EcExcepKeyInfoStore_s *entry=(const volatile EcExcepKeyInfoStore_s *)(uintptr_t)(0x800000u+start);
    uint32_t flag=entry->uiExcepFlag;
    if(flag==EC_AP_ASSERT_TASK_FLAG || flag==EC_AP_ASSERT_INT_FLAG ||
       flag==EC_AP_HARDFAULT_TASK_FLAG || flag==EC_AP_HARDFAULT_INT_FLAG){
        xt_report("diag.sdk_type",flag);
        xt_report("diag.sdk_pc",entry->excep_regs.stack_frame.pc);
        xt_report("diag.sdk_lr",entry->excep_regs.stack_frame.lr);
        xt_report("diag.sdk_ipsr",entry->excep_regs.stack_frame.psr.value&255u);
    }
}
int xt_reset_reason(void){
    static unsigned traced;
    if(!traced){
        traced=1;LastResetState_e ap,cp; ResetStateGet(&ap,&cp);
        xt_report("diag.ap",ap);xt_report("diag.cp",cp);
        extern void xt_trace_boot(unsigned);
        xt_trace_boot((unsigned)ap);
        xt_dump_probe();
        extern void xt_diag_prepare(unsigned);
        xt_diag_prepare((unsigned)ap);
    }
    int r=luat_pm_get_poweron_reason();
    return r==LUAT_PM_POWERON_REASON_EXCEPTION?0xe1:r;
}
int xt_entropy(void *dst,size_t n){
    if(!dst||!n||n>4096)return -1;
    /* Each fetch uses a fresh hardware batch. */
    static volatile uint32_t busy;
    uint8_t block[24];
    unsigned char *p=dst;
    while(n){
        while(__atomic_exchange_n(&busy,1,__ATOMIC_ACQUIRE))luat_rtos_task_sleep(1);
        int result=rngGenRandom(block);
        __atomic_store_n(&busy,0,__ATOMIC_RELEASE);
        if(result!=RNGDRV_OK){memset(dst,0,(size_t)(p-(unsigned char*)dst)+n);return -2;}
        size_t take=n>sizeof(block)?sizeof(block):n;
        memcpy(p,block,take);p+=take;n-=take;
    }
    memset(block,0,sizeof(block));return 0;
}
int xt_cell_identity(int which,char *dst,size_t n){
    if(!dst||n<16||which<0||which>1)return -1;
    char tmp[32]={0};
    int rc=which?luat_mobile_get_iccid(0,tmp,sizeof(tmp)-1):luat_mobile_get_imei(0,tmp,sizeof(tmp)-1);
    dst[0]=0;
    if(rc>0&&tmp[0]&&strlen(tmp)<n){memcpy(dst,tmp,strlen(tmp)+1);rc=0;}else rc=-1;
    memset(tmp,0,sizeof(tmp));return rc;
}
int xt_cell_get(xt_cell_t *st){
    if(!st)return -1;
    memset(st,0,sizeof(*st));
    st->sim=(int)luat_mobile_get_sim_status();
    st->reg=(int)luat_mobile_get_register_status();
    uint8_t csq=99;
    luat_mobile_get_signal_strength(&csq);
    st->csq=csq;
    st->rsrp=st->rsrq=st->snr=st->rssi=-999;
    luat_mobile_signal_strength_info_t radio={0};
    if(!luat_mobile_get_signal_strength_info(&radio)&&radio.luat_mobile_lte_signal_strength_vaild){
        st->rsrp=radio.lte_signal_strength.rsrp;
        st->rsrq=radio.lte_signal_strength.rsrq;
        st->rssi=radio.lte_signal_strength.rssi;
        st->snr=radio.lte_signal_strength.snr;
    }
    if(st->sim==LUAT_MOBILE_SIM_READY&&(st->reg==1||st->reg==5)){
        ip_addr_t v4={0},v6={0};
        luat_mobile_get_local_ip(0,1,&v4,&v6);
        if(IP_IS_V4(&v4)&&ip4_addr_get_u32(ip_2_ip4(&v4))!=0){
            ip4addr_ntoa_r(ip_2_ip4(&v4),st->ip,sizeof(st->ip));
            st->online=1;
            luat_mobile_get_apn(0,1,st->apn,sizeof(st->apn)-1);
        }
    }
    return 0;
}
/* User-requested radio attach retry, without changing SIM slot or saved APN. */
int xt_cell_reconnect(void){
    int r=luat_mobile_set_flymode(0,1);
    if(r<0)return r;
    luat_rtos_task_sleep(1400);
    return luat_mobile_set_flymode(0,0);
}
/* Flat private namespace, never forward a path into another application's
 * storage. Only use the mounted LittleFS daemon. No format or raw flash I/O. */
static int name(char out[64],const char *p){
    if(!xt_lfs_mounted()||!p||!*p||strlen(p)>52)return -1;
    for(const char *q=p;*q;q++){
        char c=*q;
        if(!(c>='0'&&c<='9')&&!(c>='a'&&c<='z')&&!(c>='A'&&c<='Z')&&c!='_'&&c!='.'&&c!='-')return -1;
    }
    strcpy(out,"xtv1_");strcat(out,p);return 0;
}
int xt_store_info(uint32_t *cap,uint32_t *free_bytes){
    lfs_status_t st={0};
    if(!cap||!free_bytes||!xt_lfs_mounted()||LFS_statfs(&st)||!st.total_block||
        !st.block_size||st.block_used>st.total_block||st.total_block>1048576u/st.block_size)return -1;
    *cap=st.total_block*st.block_size;*free_bytes=(st.total_block-st.block_used)*st.block_size;
    return 0;
}
int xt_store_stat(const char *path,uint32_t *n){
    char p[64];struct lfs_info info={0};
    if(!n||name(p,path))return -1;
    int ret=LFS_stat(p,&info);
    if(!ret){if(info.type!=LFS_TYPE_REG)return -1;*n=info.size;}
    return ret;
}
void *xt_store_open(const char *path,const char *mode){
    char p[64];int flags=0;
    if(!mode||name(p,path))return NULL;
    if(!strcmp(mode,"rb")||!strcmp(mode,"r"))flags=LFS_O_RDONLY;
    else if(!strcmp(mode,"wb")||!strcmp(mode,"w"))flags=LFS_O_WRONLY|LFS_O_CREAT|LFS_O_TRUNC;
    else if(!strcmp(mode,"a")||!strcmp(mode,"ab"))flags=LFS_O_WRONLY|LFS_O_CREAT|LFS_O_APPEND;
    else if(!strcmp(mode,"r+"))flags=LFS_O_RDWR;
    else return NULL;
    lfs_file_t *f=calloc(1,sizeof(*f));if(!f)return NULL;
    if(LFS_fileOpen(f,p,flags)){free(f);return NULL;}
    return f;
}
int xt_store_read(void *f,void *p,unsigned n){return f&&p?LFS_fileRead(f,p,n):-1;}
int xt_store_write(void *f,const void *p,unsigned n){return f&&p?LFS_fileWrite(f,p,n):-1;}
int xt_store_sync(void *f){return f?LFS_fileSync(f):-1;}
int xt_store_seek(void *f,int off,int whence){return f?LFS_fileSeek(f,off,whence):-1;}
int xt_store_resize(void *f,uint32_t size){return f?LFS_fileTruncate(f,size):-1;}
int xt_store_close(void *f){if(!f)return -1;int rc=LFS_fileClose(f);free(f);return rc;}
int xt_store_rename(const char *a,const char *b){char p[64],q[64];return !name(p,a)&&!name(q,b)?LFS_rename(p,q):-1;}
int xt_store_remove(const char *a){char p[64];return !name(p,a)?LFS_remove(p):-1;}
