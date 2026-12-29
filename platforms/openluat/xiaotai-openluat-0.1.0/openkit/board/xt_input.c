/* Polled GT911 on J1 / I2C1. Keep the factory orientation and configuration.
 * The GC032A shares the bus. Transactions stay short; never reset the bus. */
#include "common_api.h"
#include "luat_i2c.h"
#include "xt_input.h"
#include <string.h>
static int addr;
static uint16_t le16(const uint8_t *p){return p[0]|(p[1]<<8);}
static int read_reg(uint16_t reg,uint8_t *out,unsigned n){
    uint8_t r[2]={reg>>8,(uint8_t)reg};
    return luat_i2c_transfer(1,addr,r,2,out,n);
}
int xt_input_init(uint16_t *w,uint16_t *h){
    uint8_t p[4]={0};
    if(!w||!h)return -2;
    *w=*h=0;
    if(!addr)luat_i2c_setup(1,1);
    for(int i=0;i<2;i++){
        addr=i?0x14:0x5d;
        if(!read_reg(0x8140,p,4)&&!memcmp(p,"911",3)){
            if(read_reg(0x8048,p,4))break;
            *w=le16(p); *h=le16(p+2);
            if(*w>=200 && *w<=2048 && *h>=200 && *h<=2048)return 0;
            break;
        }
    }
    addr=0;
    return -3;
}
#include "luat_rtos.h"
static uint32_t bus_owner;
void xt_io_wait_camera(void){
    while(__atomic_exchange_n(&bus_owner,1,__ATOMIC_ACQUIRE))luat_rtos_task_sleep(1);
}
void xt_io_free_camera(void){__atomic_store_n(&bus_owner,0,__ATOMIC_RELEASE);}
static int poll_touch(uint16_t *x,uint16_t *y){
    uint8_t p[6],clear[3]={0x81,0x4e,0};
    if(!addr||!x||!y)return -2;
    if(read_reg(0x814e,p,sizeof(p)))return -3;
    if(!(p[0]&0x80))return -1;
    if(luat_i2c_send(1,addr,clear,sizeof(clear),1))return -4;
    unsigned points=p[0]&15;
    if(points==0||points>5)return 0;
    *x=le16(p+2); *y=le16(p+4);
    return 1;
}

int xt_input_read(uint16_t *x,uint16_t *y){
    if(__atomic_exchange_n(&bus_owner,1,__ATOMIC_ACQUIRE))return -1;
    int status=poll_touch(x,y);
    xt_io_free_camera();
    return status;
}
