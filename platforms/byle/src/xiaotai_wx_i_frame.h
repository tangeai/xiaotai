/* Single, bounded A1 Ethernet/IPv4/UDP parser shared by cbuf and UART.
 * No fixed segment size. Capture only headers and the last bundle offset.
 * New SOF always restarts it, including after interrupted UART chunks. */
#ifndef XIAOTAI_WX_I_FRAME
#define XIAOTAI_WX_I_FRAME
enum { XI_PENDING, XI_OTHER_L2, XI_BAD_IP, XI_SKIP_IP, XI_BAD_UDP,
       XI_NON_TG, XI_BAD_INDEX, XI_HEADER, XI_BINS };
typedef struct {
 unsigned short len,pos,at,end,ip;
 unsigned char state,result,bundle,h[42];
} xi_wire;
static unsigned xi_be(const unsigned char *b){return ((unsigned)b[0]<<8)|b[1];}
static void xi_start(xi_wire *v,unsigned n){
 v->len=(unsigned short)n;v->pos=v->at=v->state=v->bundle=v->result=0;
 v->ip=v->end=0;
}
static inline void xi_feed(xi_wire *v,unsigned char ch){
 if(v->result)return;
 unsigned p=v->pos++;
 if(p<v->at)return;
 unsigned i=p-v->at;
 if(i>=42){v->result=XI_BAD_INDEX;return;}
 unsigned char *h=v->h;h[i]=ch;
 switch(v->state){
 case 0: /* Ethernet II, optional VLAN, or bare IP */
  if(i==13){
   if(xi_be(h+12)==0x8100){v->state=1;return;}
   if(xi_be(h+12)==0x0800){v->ip=v->at=14;}
   else if((h[0]>>4)!=4 || xi_be(h+2)!=v->len){v->result=XI_OTHER_L2;return;}
   v->state=2;
  }
  return;
 case 1:
  if(i==17){
   if(xi_be(h+16)!=0x0800){v->result=XI_OTHER_L2;return;}
   v->at=v->ip=18;v->state=2;
  }
  return;
 case 2:
  if(i==19){
   unsigned ihl=(h[0]&15)*4U,n=xi_be(h+2);
   if(h[0]>>4!=4 || ihl<20 || n<ihl || n+v->ip>v->len){v->result=XI_BAD_IP;return;}
   if(h[9]!=17 || (xi_be(h+6)&0x3fff)){v->result=XI_SKIP_IP;return;}
   if(n<ihl+8){v->result=XI_BAD_UDP;return;}
   v->end=v->ip+n;v->at=v->ip+ihl;v->state=3;
  }
  return;
 case 3:
  if(i==7){
   unsigned n=xi_be(h+4);
   if(n<8 || n+v->at!=v->end){v->result=XI_BAD_UDP;return;}
   if(n<8+42+172){v->result=XI_NON_TG;return;}
   v->at+=8;v->state=4;
  }
  return;
 case 4:
  if(i==4){
   if(xi_be(h)!=0x5447 || h[2]!=2 || (h[3]!=1 && h[3]!=8)){v->result=XI_NON_TG;return;}
   if(h[3]==1){v->state=6;return;}
   if(!h[4] || v->at+5U+2U*h[4]+214U>v->end){v->result=XI_BAD_INDEX;return;}
   v->bundle=h[4];v->at+=3U+2U*h[4];v->state=5;
  }
  return;
 case 5:
  if(i==1){
   unsigned off=xi_be(h),idx=3U+2U*v->bundle;
   if(off<idx+2 || v->at-idx+off+214U>v->end){v->result=XI_BAD_INDEX;return;}
   v->at=v->at-idx+off;v->state=6;
  }
  return;
 default:
  if(i==41)v->result=XI_HEADER;
 }
}
#endif
