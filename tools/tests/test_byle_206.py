"""BR28 host replay. No live sockets, firmware or serial port required."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / 'platforms/byle/src'


def replay(code):
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / 'test206'
        (Path(tmp) / 'generic').mkdir()
        (Path(tmp) / 'generic/circular_buf.h').write_text(
            'typedef struct {unsigned char *begin,*read_ptr;unsigned total_len;} cbuffer_t;')
        subprocess.run(['cc', '-std=c11', '-Werror', '-I', str(SRC), '-I', tmp,
                        '-x', 'c', '-', '-o', str(exe)], input=code, text=True, check=True)
        subprocess.run([str(exe)], check=True, timeout=5)


class Test206(unittest.TestCase):


    def test_uart(self):
        replay(r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "xiaotai_uart206.inc"
int main(void){
    unsigned char data[512]={0};
    unsigned len=0, crc=0;
    /* Wrapped header, command and CRC. The next frame is already queued. */
    data[510]=0xaa;data[511]=0x55;data[0]=0;data[1]=5;data[2]=0xa1;
    data[7]=0x12;data[8]=0x34;
    assert(header206(data,512,510,32,&len,&crc)==0xa1 && len==11 && crc==0x1234);
    assert(!header206(data,512,510,10,&len,&crc));
    assert(!header206(data,512,510,513,&len,&crc));
    assert(!header206(data,512,512,32,&len,&crc));
    data[0]=0xff;
    assert(!header206(data,512,510,32,&len,&crc));
    assert(delay206(4,0,200,2));
    assert(!delay206(5,0,200,2));
    assert(!delay206(1,1,200,2));
    assert(!delay206(1,0,1600,2));
    assert(!delay206(1,0,200,22));
    assert(bin206(0)==0 && bin206(2)==1 && bin206(5)==2 &&
           bin206(10)==3 && bin206(15)==4);
}
''')

    def test_packet_boundaries_and_nack(self):
        replay(r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#define XIAOTAI_PACE206 1
#define XBB_STORAGE
typedef unsigned xbb_word;
typedef struct {unsigned seen,at,repaired;} frame198;
static unsigned dq196[1]={1},x4_active=1,now=100,origin197=1;
static unsigned path201,in197=1,attempt197,id199,delays;
#define xbb_load(p) (*(p))
#define xbb_store(p,x) (*(p)=(x))
#define x7_inc(p) (++*(p))
static unsigned clock206(void){return now;}
#define XBB_CLOCK() clock206()
static int d1_on(void){return x4_active && dq196[0];}
static int owner197(void){return 1;}
static void max197(unsigned *p,unsigned n){if(n>*p)*p=n;}
static void os_time_dly(unsigned n){assert(n==1);delays++;}
#include "xiaotai_tx203.inc"
static void enqueue(unsigned char *p,unsigned n,unsigned id){
    p[0]=170;p[1]=85;p[2]=(n-6)>>8;p[3]=n-6;p[4]=161;
    p[5]=id;
    unsigned crc=0;
    for(unsigned i=4;i<n-2;i++)crc=crc203(crc,p[i]);
    p[n-2]=crc>>8;p[n-1]=crc;
    id199=id;br28_stamp203(161,crc);
}
int main(void){
    unsigned char buf[1024]={0};
    cbuffer_t cb={buf,buf,sizeof(buf)};
    reset203();
    enqueue(buf,160,1);enqueue(buf+160,310,2);
    assert(br28_uart206(&cb,125,470)==125);
    br28_wire203(buf,125,0,1);cb.read_ptr+=125;
    assert(br28_uart206(&cb,125,345)==35);
    br28_wire203(buf+125,35,0,1);cb.read_ptr+=35;
    now+=2;
    assert(br28_uart206(&cb,125,310)==0 && delays==1);
    assert(wire206.remaining==0);
    now+=6;
    for(unsigned left=310;left;){
        unsigned n=br28_uart206(&cb,left>125?125:left,left);
        assert(n && n<=left);
        br28_wire203(cb.read_ptr,n,0,1);
        cb.read_ptr+=n;left-=n;
    }
    assert(delays==1 && tx203[5][0]==2 && !tx203[5][3]);
    after203(2,0);assert(stats206[0][2]==1 && stats206[1][2]==1);
    assert(stats206[3][0]==1 && stats206[3][1]==1 && stats206[3][5]==1);
    enqueue(buf+470,20,3);
    assert(!br28_uart206(&cb,20,20));
    /* Even a short OS tick must not re-arm another delay. */
    now++;
    assert(br28_uart206(&cb,20,20)==20 && delays==2);
    br28_wire203(cb.read_ptr,20,0,1);
    after203(3,0);assert(stats206[1][0]==1 && stats206[1][5]==1);
    assert(stats206[3][1]==2 && stats206[3][5]==2);
    cb.read_ptr+=20;
    enqueue(buf+490,60,4);
    ++dq196[0];reset203();
    assert(br28_uart206(&cb,60,60)==60 && delays==2);
    x4_active=0;
    assert(br28_uart206(&cb,125,280)==125);
}
''')

    def test_ai_clock(self):
        body = (SRC / 'xiaotai_wx196.inc').read_text()
        replay(r'''
#include <assert.h>
static unsigned now, stopping196;
static struct {unsigned armed,due,stamp,resync,waited,late,failed,slow_call,call_max;} wx196;
static unsigned x196_round(void){return 0;}
static unsigned x196_paced(void){return 1;}
static void x196_gap(unsigned a,unsigned b){}
static unsigned jiffies_msec(void){return now;}
static void os_time_dly(unsigned ticks){now+=ticks*10;}
#define XIAOTAI_PACE206 1
#define XIAOTAI_WX197 1
''' + body[body.index('unsigned x196_prepare('):body.index('/* Control task only.')] + r'''
int main(void){
    now=100;
    assert(x196_prepare(100,100)==100 && now==110);
    now=118;
    assert(x196_prepare(118,118)==120);
    x196_sent(120,121,120,0);x196_sent(140,142,140,-3);
    assert(wx196.failed==1 && wx196.call_max==2);
    now=550;
    assert(x196_prepare(550,550)==550);
}
''')


if __name__ == '__main__':
    unittest.main()
