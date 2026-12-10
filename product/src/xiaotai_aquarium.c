#include "xiaotai_aquarium.h"
#include <string.h>

enum { HELLO=1, SNAPSHOT, MOTION, FEED, FEED_ACK, LEAVE, FEED_SPOT, GROWTH_CAPS, GROWTH_STATE=AQUARIUM_STATE_TYPE, GROWTH_EXIT };
static void put16(uint8_t *p,uint16_t v){p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8);}
static void put32(uint8_t *p,uint32_t v){put16(p,(uint16_t)v);put16(p+2,(uint16_t)(v>>16));}
static uint16_t get16(const uint8_t*p){return (uint16_t)(p[0]|((uint16_t)p[1]<<8));}
static uint32_t get32(const uint8_t*p){return get16(p)|((uint32_t)get16(p+2)<<16);}
static bool id_valid(const char*s,size_t max){
 if(!s||!s[0])return false;
 for(size_t i=0;i<max;i++){
  unsigned char c=(unsigned char)s[i];if(!c)return true;
  if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c==':'))return false;
 }return false;
}
static bool fish_valid(const aquarium_fish_t*f){return id_valid(f->id,sizeof(f->id))&&f->color<=0xffffffU;}
#ifndef XIAOTAI_AQUARIUM_TRANSPORT_ONLY
static int64_t turn(aquarium_point_t a,aquarium_point_t b,aquarium_point_t c){
 return ((int64_t)b.x-a.x)*((int64_t)c.y-a.y)-((int64_t)b.y-a.y)*((int64_t)c.x-a.x);
}
static bool on_edge(aquarium_point_t a,aquarium_point_t b,aquarium_point_t p){
 return turn(a,b,p)==0 && p.x>=(a.x<b.x?a.x:b.x)&&p.x<=(a.x>b.x?a.x:b.x)&&
        p.y>=(a.y<b.y?a.y:b.y)&&p.y<=(a.y>b.y?a.y:b.y);
}
static bool edges_cross(aquarium_point_t a,aquarium_point_t b,aquarium_point_t c,aquarium_point_t d){
 int64_t x=turn(a,b,c),y=turn(a,b,d),z=turn(c,d,a),w=turn(c,d,b);
 return on_edge(a,b,c)||on_edge(a,b,d)||on_edge(c,d,a)||on_edge(c,d,b)||
        ((x>0)!=(y>0)&&(z>0)!=(w>0));
}
unsigned aquarium_fish_triangles(const aquarium_fish_t*f,uint8_t out[6][3]){
 if(!f||!out||!fish_valid(f))return 0;
 const aquarium_point_t*p=f->outline;int64_t area=0;
 for(unsigned i=0;i<8;i++){
  unsigned next=(i+1)%8;area+=(int64_t)p[i].x*p[next].y-(int64_t)p[next].x*p[i].y;
  for(unsigned j=i+1;j<8;j++){
   if(p[i].x==p[j].x&&p[i].y==p[j].y)return 0;
   if(j!=next&&(j+1)%8!=i&&edges_cross(p[i],p[next],p[j],p[(j+1)%8]))return 0;
  }
 }
 if(!area)return 0;
 int sign=area>0?1:-1;uint8_t ids[8]={0,1,2,3,4,5,6,7};unsigned n=8,count=0;
 /* At most five ear removals, eight candidates and eight point tests each. */
 for(unsigned pass=0;pass<5;pass++){
  bool found=false;
  for(unsigned i=0;i<n;i++){
   unsigned before=(i+n-1)%n,after=(i+1)%n;
   aquarium_point_t a=p[ids[before]],b=p[ids[i]],c=p[ids[after]];
   if(turn(a,b,c)*sign<=0)continue;
   bool inside=false;
   for(unsigned j=0;j<n;j++)if(j!=before&&j!=i&&j!=after){
    aquarium_point_t q=p[ids[j]];
    if(turn(a,b,q)*sign>=0&&turn(b,c,q)*sign>=0&&turn(c,a,q)*sign>=0){inside=true;break;}
   }
   if(inside)continue;
   out[count][0]=ids[before];out[count][1]=ids[i];out[count++][2]=ids[after];
   for(unsigned j=i;j+1<n;j++)ids[j]=ids[j+1];
   n--;found=true;break;
  }
  if(!found)return 0;
 }
 if(turn(p[ids[0]],p[ids[1]],p[ids[2]])*sign<=0)return 0;
 for(unsigned j=0;j<3;j++)out[count][j]=ids[j];
 return count+1;
}
#endif

bool aquarium_scene_valid(const aquarium_scene_t*s){
 if(!s||s->count>AQUARIUM_ELEMENTS_MAX||s->background>0xffffffU||!fish_valid(&s->fish))return false;
 for(unsigned i=0;i<s->count;i++){
  const aquarium_element_t*e=&s->elements[i];
  if(!e->id||e->kind<1||e->kind>4||!e->w||!e->h||e->color>0xffffffU)return false;
  if((uint32_t)e->x+e->w>65535U||(uint32_t)e->y+e->h>65535U)return false;
  for(unsigned j=0;j<i;j++)if(s->elements[j].id==e->id)return false;
 }return true;
}
#ifndef XIAOTAI_AQUARIUM_TRANSPORT_ONLY
static const aquarium_point_t builtin_outline[8]={
 {0,10000},{16000,26000},{38000,8000},{65535,32768},
 {38000,57000},{16000,39000},{0,55000},{7000,32768}
};
static const uint32_t builtin_fish_color=0xf0b54c;
static const aquarium_element_t legacy_habitat[]={
 {1,3,5000,48000,7000,17000,0x35a877},
 {2,4,40000,57000,12000,7000,0x799499},
};
bool aquarium_fish_is_builtin(const aquarium_fish_t *fish){
 return fish&&memcmp(fish->outline,builtin_outline,sizeof(builtin_outline))==0;
}
void aquarium_default_scene(aquarium_scene_t*s,const char*id,uint32_t seed){
 memset(s,0,sizeof(*s));s->background=0x103d58;s->count=2;
 memcpy(s->elements,legacy_habitat,sizeof(legacy_habitat));
 if(id_valid(id,33))memcpy(s->fish.id,id,strlen(id)+1);
 s->fish.seed=seed;s->fish.color=builtin_fish_color;
 memcpy(s->fish.outline,builtin_outline,sizeof(builtin_outline));
}
bool aquarium_seed_device_habitat(aquarium_scene_t *scene,const char *device_id)
{
 if(!scene||!device_id||!device_id[0]||scene->background!=0x103d58||scene->count!=2||
    memcmp(scene->elements,legacy_habitat,sizeof(legacy_habitat)))return false;
 static const uint32_t water[]={0x103d58,0x105054,0x1c3453,0x183e62,0x243a58,0x154861};
 static const uint32_t leaves[]={0x41ba8b,0x378f82,0x65bb7f,0x2da891,0x4c9c6e};
 uint32_t state=2166136261U;
 for(const unsigned char *c=(const unsigned char *)device_id;*c;c++)
  state=(state^*c)*16777619U;
 scene->background=water[state%6U];
 scene->count=(uint8_t)(3U+((state>>8)&1U));
 for(unsigned i=0;i<scene->count;i++) {
  state=state*1664525U+1013904223U;
  unsigned slot=58000U/scene->count;
  uint16_t width=(uint16_t)(6100U+((state>>8)%3900U));
  uint16_t height=(uint16_t)(11400U+((state>>16)%8900U));
  uint16_t x=(uint16_t)(3400U+i*slot+((state>>4)%4200U));
  uint16_t y=(uint16_t)(64900U-height-(state%2600U));
  scene->elements[i]=(aquarium_element_t){(uint16_t)(i+1U),3,x,y,width,height,
                                         leaves[(state>>22)%5U]};
 }
 return true;
}
static uint32_t fish_style_hash(uint32_t style)
{
 style^=style>>16;style*=0x7feb352dU;style^=style>>15;style*=0x846ca68bU;
 return style^(style>>16);
}

bool aquarium_personalize_default_fish(aquarium_fish_t *fish)
{
 if(!aquarium_fish_is_builtin(fish)||fish->color!=builtin_fish_color||fish->id[32])
  return false;
 for(unsigned i=0;i<32;i++) {
  char c=fish->id[i];
  if((c<'0'||c>'9')&&(c<'a'||c>'f'))return false;
 }
 static const uint32_t colors[]={
  0xffb857,0x5de1b2,0xf77d9f,0x8eb8ff,0xe19aff,0xff9068,0xf4ec7a,0x55d9f4
 };
 uint32_t style=fish_style_hash(fish->seed);
 unsigned height=(style>>3)&7U,tail=(style>>6)&7U,body=(style>>9)&7U;
 aquarium_point_t outline[8]={
  {0,(uint16_t)(4000+tail*2300)},{15000,26500},
  {(uint16_t)(29000+body*3400),(uint16_t)(18500-height*2300)},{65535,32768},
  {(uint16_t)(29000+body*3400),(uint16_t)(46500+height*2400)},{15000,39200},
  {0,(uint16_t)(61500-tail*2100)},{(uint16_t)(3500+body*1200),32768}
 };
 fish->color=colors[style&7U];
 memcpy(fish->outline,outline,sizeof(outline));
 return true;
}
#endif

static void fish_write(const aquarium_fish_t*f,uint8_t*p){
 memset(p,0,73);memcpy(p,f->id,strlen(f->id));put32(p+33,f->seed);put32(p+37,f->color);
 for(unsigned i=0;i<8;i++){put16(p+41+i*4,f->outline[i].x);put16(p+43+i*4,f->outline[i].y);}
}
static bool fish_read(aquarium_fish_t*f,const uint8_t*p){
 memset(f,0,sizeof(*f));memcpy(f->id,p,33);if(!memchr(f->id,0,33))return false;
 size_t end_id=strlen(f->id);for(size_t i=end_id;i<33;i++)if(p[i])return false;
 f->seed=get32(p+33);f->color=get32(p+37);
 for(unsigned i=0;i<8;i++){f->outline[i].x=get16(p+41+i*4);f->outline[i].y=get16(p+43+i*4);}
 return fish_valid(f);
}
int aquarium_scene_encode(const aquarium_scene_t*s,uint8_t*p,size_t size){
 if(!aquarium_scene_valid(s))return -1;
 size_t n=9U+s->count*16U+73U;if(!p||size<n)return -1;
 memcpy(p,"AQS1",4);put32(p+4,s->background);p[8]=s->count;
 for(unsigned i=0;i<s->count;i++){
  const aquarium_element_t*e=&s->elements[i];uint8_t*q=p+9+i*16;
  put16(q,e->id);put16(q+2,e->kind);put16(q+4,e->x);put16(q+6,e->y);put16(q+8,e->w);put16(q+10,e->h);put32(q+12,e->color);
 }fish_write(&s->fish,p+n-73);return (int)n;
}
bool aquarium_scene_decode(aquarium_scene_t*s,const uint8_t*p,size_t n){
 if(!s||!p||n<82||memcmp(p,"AQS1",4)||p[8]>AQUARIUM_ELEMENTS_MAX||n!=9U+p[8]*16U+73U)return false;
 aquarium_scene_t t;memset(&t,0,sizeof(t));t.background=get32(p+4);t.count=p[8];
 for(unsigned i=0;i<t.count;i++){
  aquarium_element_t*e=&t.elements[i];const uint8_t*q=p+9+i*16;
  e->id=get16(q);e->kind=get16(q+2);e->x=get16(q+4);e->y=get16(q+6);e->w=get16(q+8);e->h=get16(q+10);e->color=get32(q+12);
 }if(!fish_read(&t.fish,p+n-73)||!aquarium_scene_valid(&t))return false;
 *s=t;return true;
}
enum { SAVE_HEADER=24, GRASS_MAX_SECONDS=14*86400, LIGHT_UNKNOWN=65535 };
#ifndef XIAOTAI_AQUARIUM_TRANSPORT_ONLY
static uint32_t device_seed(const char *id)
{
 uint32_t hash=2166136261U;
 if(id)for(;*id;id++)hash=(hash^(uint8_t)*id)*16777619U;
 return hash?hash:1U;
}

#endif

void aquarium_peer_caption(char *out,size_t size,const char *remark,const char *peer_id)
{
 if(!out||!size)return;
 if(!peer_id)peer_id="";
 size_t length=strlen(peer_id);
 const char *text=remark&&remark[0]?remark:peer_id+(length>4?length-4:0);
 size_t n=strlen(text);
 if(n>=size){
  n=size-1;
  while(n&&((unsigned char)text[n]&0xc0U)==0x80U)n--;
 }
 memcpy(out,text,n);out[n]='\0';
}

#ifndef XIAOTAI_AQUARIUM_TRANSPORT_ONLY
static const uint32_t default_fish_palette[]={0xf7a35c,0x65dfb0,0xff92b7,0xaeb4ff,
                                              0x86e26e,0xff957d,0xf5de6b,0x58d6ff};

unsigned aquarium_fish_style(const aquarium_fish_t *fish)
{
 int body_width=(int)fish->outline[3].x-fish->outline[1].x;
 int body_depth=(int)fish->outline[4].y-fish->outline[2].y;
 if(body_width<=0||body_depth<=0)return fish->seed&3U;
 if(body_depth*100<body_width*70)return 2;
 if(body_depth*100>body_width*140)return 1;
 return body_depth*100>body_width*120?0:3;
}

unsigned aquarium_growth_bonus(unsigned eaten,unsigned maximum)
{
 unsigned cap=AQUARIUM_GROWTH_CAP;
 unsigned n=eaten<cap?eaten:cap;
 /* Concave ease-out. Never below the former linear size at the same count. */
 return (unsigned)((uint64_t)maximum*n*(2U*cap-n)/(cap*cap));
}

bool aquarium_update_default_fish(aquarium_scene_t *scene,const aquarium_progress_t *progress)
{
 if(!scene||!progress||!progress->automatic_layout||!progress->layout_seed)return false;
 aquarium_fish_t *fish=&scene->fish;
 aquarium_fish_t previous=*fish;
 previous.color=builtin_fish_color;
 memcpy(previous.outline,builtin_outline,sizeof(previous.outline));
 if(!aquarium_personalize_default_fish(&previous))return false;
 uint32_t device_color=default_fish_palette[progress->layout_seed%8U];
 bool original=aquarium_fish_is_builtin(fish)&&fish->color==builtin_fish_color;
 bool generated=(fish->color==previous.color||fish->color==device_color)&&
    !memcmp(fish->outline,previous.outline,sizeof(previous.outline));
 if(!original&&!generated)return false;

 /* Encode intrinsic size as inset vertices in the existing 36×22 frame.
  * AQS1 and AQV1 already carry these points, including to older renderers. */
 static const int8_t profiles[4][8][2]={
  {{-90,-59},{-41,-28},{7,-96},{84,-12},{42,68},{-39,24},{-91,51},{-88,0}}, /* high back */
  {{-67,-44},{-38,-19},{16,-91},{79,1},{18,86},{-39,23},{-67,44},{-64,0}},  /* round */
  {{-98,-42},{-55,-16},{14,-39},{98,7},{12,36},{-54,18},{-96,45},{-93,0}},  /* slender */
  {{-85,-48},{-38,-16},{26,-72},{91,-16},{30,74},{-39,16},{-75,67},{-79,0}}, /* angular */
 };
 static const int basis_scale[]={86,94,100};
 uint32_t style=fish_style_hash(progress->layout_seed);
 const int8_t (*profile)[2]=profiles[(style>>4)&3U];
 int scale=basis_scale[(style>>12)%3U];
 bool fork=(style>>16)&1U;
 int tip=(profile[0][0]+profile[6][0])/2,root=(profile[1][0]+profile[5][0])/2;
 for(unsigned i=0;i<8;i++){
  int x=i==7&&fork?tip+(root-tip)*3/4:profile[i][0];
  fish->outline[i]=(aquarium_point_t){
      (uint16_t)(32768+x*scale*32767/10000),
      (uint16_t)(32768+profile[i][1]*scale*32767/10000)
  };
 }
 return true;
}

void aquarium_upgrade(aquarium_scene_t *scene,aquarium_progress_t *progress,
                      const char *hardware_id,const char *legacy_layout_id)
{
 aquarium_scene_t stock;
 aquarium_default_scene(&stock,"stock",0);
 bool original=scene->background==stock.background&&scene->count==stock.count&&
     !memcmp(scene->elements,stock.elements,stock.count*sizeof(stock.elements[0]));
 (void)aquarium_seed_device_habitat(&stock,legacy_layout_id);
 bool generated=scene->background==stock.background&&scene->count==stock.count&&
     !memcmp(scene->elements,stock.elements,stock.count*sizeof(stock.elements[0]));
 *progress=(aquarium_progress_t){.layout_seed=device_seed(hardware_id),
     .light_minute=LIGHT_UNKNOWN,.automatic_layout=original||generated};
 if(original)(void)aquarium_seed_device_habitat(scene,hardware_id);
 if(aquarium_update_default_fish(scene,progress))
  scene->fish.color=default_fish_palette[progress->layout_seed%8U];
}

int aquarium_save_encode(const aquarium_scene_t *scene,const aquarium_progress_t *progress,
                         uint8_t *out,size_t size)
{
 if(!out||!progress||size<SAVE_HEADER||!progress->layout_seed||
    progress->grass_seconds>GRASS_MAX_SECONDS||progress->eaten>AQUARIUM_GROWTH_CAP||
    (progress->light_minute>=1440&&progress->light_minute!=LIGHT_UNKNOWN))return -1;
 int length=aquarium_scene_encode(scene,out+SAVE_HEADER,size-SAVE_HEADER);
 if(length<0)return -1;
 memset(out,0,SAVE_HEADER);memcpy(out,"AQP1",4);
 out[4]=1;out[5]=progress->automatic_layout;
 put32(out+8,progress->layout_seed);put32(out+12,progress->grass_seconds);
 put32(out+16,progress->checkpoint_epoch);put16(out+20,progress->eaten);
 put16(out+22,progress->light_minute);
 return length+SAVE_HEADER;
}
#endif

bool aquarium_save_decode(aquarium_scene_t *scene,aquarium_progress_t *progress,
                          const uint8_t *data,size_t length)
{
 if(!scene||!progress||!data||length<SAVE_HEADER||memcmp(data,"AQP1",4)||
    data[4]!=1||data[5]>1||data[6]||data[7])return false;
 aquarium_progress_t parsed={.layout_seed=get32(data+8),.grass_seconds=get32(data+12),
     .checkpoint_epoch=get32(data+16),.eaten=get16(data+20),.light_minute=get16(data+22),
     .automatic_layout=data[5]!=0};
 if(!parsed.layout_seed||parsed.grass_seconds>GRASS_MAX_SECONDS||parsed.eaten>AQUARIUM_GROWTH_CAP||
    (parsed.light_minute>=1440&&parsed.light_minute!=LIGHT_UNKNOWN)||
    !aquarium_scene_decode(scene,data+SAVE_HEADER,length-SAVE_HEADER))return false;
 *progress=parsed;return true;
}

#ifndef XIAOTAI_AQUARIUM_TRANSPORT_ONLY
static uint32_t tint_water(uint32_t color,uint16_t minute)
{
 static const uint8_t tone[]={76,76,76,83,96,102,102,102,102,97,87,77,76};
 if(minute>=1440)return color;
 unsigned slot=minute/120U,weight=minute%120U;
 unsigned factor=(tone[slot]*(120U-weight)+tone[slot+1]*weight)/120U;
 unsigned red=((color>>16)*factor)/100U,green=(((color>>8)&255U)*factor)/100U;
 unsigned blue=((color&255U)*(factor+6U))/106U;
 return ((red>255U?255U:red)<<16)|((green>255U?255U:green)<<8)|(blue>255U?255U:blue);
}

static void update_habitat(aquarium_t *a)
{
 a->display=a->local;
 a->display.background=tint_water(a->local.background,a->progress.light_minute);
 if(!a->progress.automatic_layout)return;
 enum { DAY=86400, LEAF_LIMIT=26000, SHOOTS=3 };
 uint32_t seconds=a->progress.grass_seconds/900U*900U;
 unsigned day=seconds/DAY;
 unsigned roots[AQUARIUM_ELEMENTS_MAX],root_count=0;
 for(unsigned i=0;i<a->display.count;i++){
  aquarium_element_t *e=&a->display.elements[i];
  if(e->kind!=3&&e->kind!=4)continue;
  roots[root_count++]=i;
  unsigned growth=seconds*(5U+i%3U)/1200U;
  unsigned daily=day*(640U+(fish_style_hash(a->progress.layout_seed+e->id)%301U));
  if(daily>growth)growth=daily;
  if(growth>e->y)growth=e->y;
  if(e->h>=LEAF_LIMIT)growth=0;
  else if(growth>(unsigned)(LEAF_LIMIT-e->h))growth=(unsigned)(LEAF_LIMIT-e->h);
  e->h+=growth;e->y-=growth;
 }
 if(!root_count)return;
 for(unsigned i=0;i<SHOOTS&&a->display.count<AQUARIUM_ELEMENTS_MAX;i++){
  unsigned gate=(i+1U)*3U;
  if(day<gate)break;
  uint32_t seed=fish_style_hash(a->progress.layout_seed);
  const aquarium_element_t *root=&a->local.elements[roots[(seed+i)%root_count]];
  unsigned width=4000U, bottom=root->y+root->h;
  int position=root->x+(int)((seed>>(i*5U))%2801U)-1400;
  unsigned x=position<0?0U:((unsigned)position>65535U-width?65535U-width:(unsigned)position);
  unsigned height=5300U+(day-gate)*280U;
  if(height>bottom)height=bottom;
  if(!height)continue;
  a->display.elements[a->display.count++]=(aquarium_element_t){
      (uint16_t)(101U+i),3,(uint16_t)x,(uint16_t)(bottom-height),(uint16_t)width,
      (uint16_t)height,0x41937c};
 }
}

void aquarium_progress_restore(aquarium_t *a,const aquarium_progress_t *progress)
{
 if(!a||!progress)return;
 a->progress=*progress;a->growth_enabled=true;
 update_habitat(a);
}

void aquarium_clock(aquarium_t *a,uint32_t uptime_ms,uint32_t epoch,uint16_t local_minute)
{
 if(!a->growth_enabled)return;
 int32_t elapsed=(int32_t)(uptime_ms-a->growth_clock);
 uint32_t seconds=elapsed>0?(uint32_t)elapsed/1000U:0;
 a->growth_clock+=seconds*1000U;
 uint32_t old=a->progress.grass_seconds;
 uint16_t minute=a->progress.light_minute;
 /* Only running time grows plants. Time-zone changes or time corrections
  * cannot advance growth, including the first trusted time after a reboot. */
 if(epoch>=1700000000U&&epoch<4102444800U&&local_minute<1440U&&
    epoch>=a->progress.checkpoint_epoch){
  a->progress.checkpoint_epoch=epoch;
  a->progress.light_minute=(uint16_t)(local_minute/10U*10U);
 }
 uint32_t next=old+seconds;
 a->progress.grass_seconds=next<GRASS_MAX_SECONDS?next:GRASS_MAX_SECONDS;
 bool local=a->phase!=AQUARIUM_ACTIVE||a->host;
 if(local&&(minute!=a->progress.light_minute||old/900U!=next/900U))update_habitat(a);
}

#endif

static bool send_packet(aquarium_t*a,unsigned type,const uint8_t*data,size_t n){
 uint8_t p[AQUARIUM_PACKET_MAX];size_t idn=strlen(a->visit),header=6+idn;
 if(!a->linked||!a->port.send||header+n>sizeof(p))return false;
 memcpy(p,"AQV1",4);p[4]=(uint8_t)type;p[5]=(uint8_t)idn;memcpy(p+6,a->visit,idn);
 if(n)memcpy(p+header,data,n);
 return a->port.send(AQUARIUM_COMMAND,p,header+n,a->port.ctx)>0;
}
static void mic_off(aquarium_t*a){a->mic_enabled=false;if(a->port.mic)a->port.mic(false,a->port.ctx);}
enum { SWIM_STEP_MS=40, SWIM_LEFT=7000, SWIM_RIGHT=58500, SWIM_TOP=14000, SWIM_BOTTOM=53500 };

#ifndef XIAOTAI_AQUARIUM_TRANSPORT_ONLY
static uint32_t swim_random(aquarium_swimmer_t *fish)
{
 uint32_t state=fish->random;
 state^=state<<13;state^=state>>17;state^=state<<5;
 fish->random=state;
 return state;
}

static int swim_clamp(int value,int low,int high)
{
 return value<low ? low : (value>high ? high : value);
}

/* A 256-unit turn. The quarter-wave table uses a scale of 1024. */
static int swim_sin(uint8_t heading)
{
 static const int16_t quarter[]={0,100,200,297,392,483,569,650,724,792,851,903,946,980,1004,1019,1024};
 unsigned quadrant=heading/64U,offset=heading%64U;
 if(quadrant&1U)offset=64U-offset;
 unsigned index=offset/4U,fraction=offset%4U;
 int value=quarter[index];
 if(fraction)value+=(quarter[index+1]-value)*(int)fraction/4;
 return quadrant>=2U ? -value : value;
}

static void swim_init(aquarium_swimmer_t *fish,const aquarium_fish_t *identity,uint32_t now,bool guest)
{
 uint32_t seed=identity->seed;
 *fish=(aquarium_swimmer_t){
  .random=seed ? seed : (guest ? 0xf4a51dU : 0x78f35dU),
  .x=guest ? 43000 : 22000,.y=guest ? 41000 : 27000,
  .speed=4200,.heading=guest ? 142 : 18,.behavior_until=now,
  .style=(uint8_t)aquarium_fish_style(identity),
 };
}

static void swim_choose(aquarium_swimmer_t *fish,uint32_t now,int forward_x,int forward_y)
{
 /* Favor a destination ahead, but allow the far side when leaving a wall. */
 int best_score=-2147483647;
 for(unsigned i=0;i<4;i++){
  int x=12500+(int)(swim_random(fish)%40000U);
  int y=20000+(int)(swim_random(fish)%28000U);
  int dx=x-fish->x,dy=y-fish->y;
  int score=(dx*forward_x+2*dy*forward_y)/1024;
  if(score>best_score){best_score=score;fish->target_x=x;fish->target_y=y;}
 }
 uint32_t cadence=swim_random(fish);
 /* A short push followed by a slower glide, with occasional longer darts. */
 fish->desired_speed=cadence%6U==0 ? 8800 : (fish->desired_speed>4800 ? 2600 : 6100);
 static const uint16_t glide_ms[]={1450,1570,1180,1300};
 fish->behavior_until=now+glide_ms[fish->style]+cadence%2300U;
}

static void swim_update(aquarium_swimmer_t *fish,const aquarium_swimmer_t *neighbor,
                        uint32_t now,const aquarium_point_t *food)
{
 int forward_x=swim_sin((uint8_t)(fish->heading+64)),forward_y=swim_sin(fish->heading);
 if((int32_t)(now-fish->behavior_until)>=0)
  swim_choose(fish,now,forward_x,forward_y);
 int dx=(food ? swim_clamp(food->x,SWIM_LEFT,SWIM_RIGHT) : fish->target_x)-fish->x;
 int dy=2*((food ? swim_clamp(food->y,SWIM_TOP,SWIM_BOTTOM) : fish->target_y)-fish->y);
 if(neighbor){
  int gap_x=fish->x-neighbor->x,gap_y=2*(fish->y-neighbor->y);
  int distance=(gap_x<0 ? -gap_x : gap_x)+(gap_y<0 ? -gap_y : gap_y);
  if(distance>0&&distance<11000){dx+=gap_x*(11000-distance)/2200;dy+=gap_y*(11000-distance)/2200;}
 }
 /* Wall steering grows before the visible fish outline reaches the wall. */
 dx+=3*(swim_clamp(fish->x,SWIM_LEFT+14000,SWIM_RIGHT-14000)-fish->x);
 dy+=5*(swim_clamp(fish->y,SWIM_TOP+10000,SWIM_BOTTOM-10000)-fish->y);
 int cross=forward_x*dy-forward_y*dx;
 int dot=forward_x*dx+forward_y*dy;
 int threshold=((dx<0 ? -dx : dx)+(dy<0 ? -dy : dy))*40;
 int target_turn=0;
 if(cross>threshold)target_turn=cross>threshold*8?2:1;
 else if(cross<-threshold)target_turn=cross<-threshold*8?-2:-1;
 else if(dot<0)target_turn=fish->turn_rate<0?-2:2;
 fish->turn_rate+=swim_clamp(target_turn-fish->turn_rate,-1,1);
 fish->heading=(uint8_t)(fish->heading+fish->turn_rate);
 int speed=food ? (threshold<150000 ? 2100 : 7800) : fish->desired_speed;
 if(dot<0&&speed>3600)speed=3600;
 fish->speed+=swim_clamp(speed-fish->speed,-360,240);
 /* At most 70.3125 degrees/s, with bounded catch-up after a stalled UI/task. */
 fish->x=swim_clamp(fish->x+swim_sin((uint8_t)(fish->heading+64))*fish->speed/25600,SWIM_LEFT,SWIM_RIGHT);
 fish->y=swim_clamp(fish->y+swim_sin(fish->heading)*fish->speed/12800,SWIM_TOP,SWIM_BOTTOM);
}

aquarium_point_t aquarium_cruise_preview(aquarium_cruise_t *cruise,uint32_t now)
{
 uint32_t lag=now-cruise->step_ms;
 if(lag>5U*SWIM_STEP_MS)cruise->step_ms=now-5U*SWIM_STEP_MS;
 while(now-cruise->step_ms>=SWIM_STEP_MS){
  cruise->step_ms+=SWIM_STEP_MS;
  swim_update(&cruise->swimmer,NULL,cruise->step_ms,NULL);
 }
 aquarium_swimmer_t next=cruise->swimmer;
 swim_update(&next,NULL,cruise->step_ms+SWIM_STEP_MS,NULL);
 int elapsed=(int)(now-cruise->step_ms);
 return (aquarium_point_t){
  (uint16_t)(cruise->swimmer.x+(next.x-cruise->swimmer.x)*elapsed/(int)SWIM_STEP_MS),
  (uint16_t)(cruise->swimmer.y+(next.y-cruise->swimmer.y)*elapsed/(int)SWIM_STEP_MS),
 };
}

static void swim_positions(aquarium_t *a)
{
 for(unsigned i=0;i<2;i++){
  a->positions[2*i]=(uint16_t)a->swimmers[i].x;
  a->positions[2*i+1]=(uint16_t)a->swimmers[i].y;
 }
}

static aquarium_point_t pellet_position(const aquarium_food_t *food,unsigned i,uint32_t age)
{
 static const int drift[]={-2480,720,1950};
 int x=food->origin.x+drift[i]*(int)age/(int)AQUARIUM_FOOD_LIFETIME_MS;
 int y=food->origin.y+(int)((2600U+i*1050U)*age/AQUARIUM_FOOD_LIFETIME_MS);
 return (aquarium_point_t){(uint16_t)swim_clamp(x,0,65535),(uint16_t)swim_clamp(y,0,65535)};
}

static bool food_room(const aquarium_t *a)
{
 for(unsigned i=0;i<AQUARIUM_FOOD_GROUPS;i++)
  if(!a->food[i].remaining||a->now-a->food[i].born>=AQUARIUM_FOOD_LIFETIME_MS)return true;
 return false;
}

static void food_birth(aquarium_t *a)
{
 for(unsigned i=0;i<AQUARIUM_FOOD_GROUPS;i++){
  aquarium_food_t *food=&a->food[i];
  if(food->remaining&&a->now-food->born<AQUARIUM_FOOD_LIFETIME_MS)continue;
  *food=(aquarium_food_t){.origin=a->feed_point,.born=a->now,.remaining=7};
  return;
 }
}

static const aquarium_point_t *follow_food(aquarium_t *a,unsigned role,aquarium_point_t *target)
{
 aquarium_swimmer_t *fish=&a->swimmers[role];
 uint32_t best=UINT32_MAX;
 aquarium_food_t *nearest=NULL;
 unsigned bit=0;
 for(unsigned i=0;i<AQUARIUM_FOOD_GROUPS;i++){
  aquarium_food_t *food=&a->food[i];
  uint32_t age=(int32_t)(a->swim_at-food->born)<0?0:a->swim_at-food->born;
  if(age>=AQUARIUM_FOOD_LIFETIME_MS){food->remaining=0;continue;}
  for(unsigned j=0;j<AQUARIUM_FOOD_PARTICLES;j++){
   if(!(food->remaining&(1U<<j)))continue;
   aquarium_point_t q=pellet_position(food,j,age);
   /* Menu/header and edge taps are visible, but the fish stays inside its safe swimming area. */
   int dx=fish->x-q.x,dy=fish->y-q.y;
   uint32_t distance=(uint32_t)((dx<0?-dx:dx)+2*(dy<0?-dy:dy));
   if(distance<best){best=distance;nearest=food;bit=1U<<j;*target=q;}
  }
 }
 if(!nearest)return NULL;
 if(best<4200U){
  nearest->remaining&=(uint8_t)~bit;
  uint16_t *credit=role?&a->guest_eaten:&a->progress.eaten;
  if((!role||a->growth_peer)&&*credit<AQUARIUM_GROWTH_CAP)(*credit)++;
 }
 return target;
}

static void swim_tick(aquarium_t *a,uint32_t now)
{
 uint32_t lag=now-a->swim_at;
 if(lag>5U*SWIM_STEP_MS)a->swim_at=now-5U*SWIM_STEP_MS;
 bool pair=a->phase==AQUARIUM_ACTIVE&&a->host&&a->guest_known;
 bool moving=(a->phase!=AQUARIUM_ACTIVE||a->host)&&!a->quitting;
 bool feeding=a->swim_feed_active&&now-a->swim_feed_at<4000U;
 if(!feeding)a->swim_feed_active=false;
 const aquarium_point_t *food=feeding?&a->feed_point:NULL;
 while(now-a->swim_at>=SWIM_STEP_MS){
  a->swim_at+=SWIM_STEP_MS;
  if(moving){
   aquarium_point_t target;
   const aquarium_point_t *own=a->growth_enabled?follow_food(a,0,&target):food;
   swim_update(&a->swimmers[0],pair?&a->swimmers[1]:NULL,a->swim_at,own);
   if(pair){
    const aquarium_point_t *guest=a->growth_enabled?follow_food(a,1,&target):food;
    swim_update(&a->swimmers[1],&a->swimmers[0],a->swim_at,guest);
   }
  }
 }
 if(pair)swim_positions(a);
}

static void swim_feed(aquarium_t *a,const aquarium_point_t *point)
{
 a->swim_feed_active=true;a->swim_feed_at=a->now;
 a->feed_marked=point!=NULL;
 a->feed_point=point?*point:(aquarium_point_t){32768,25500};
 if(a->growth_enabled&&(a->phase==AQUARIUM_HOME||a->host))food_birth(a);
}
#endif

static void end(aquarium_t*a,bool notify){
 if(a->phase==AQUARIUM_HOME)return;
 a->linked=false;mic_off(a);
 a->phase=AQUARIUM_HOME;a->display=a->local;a->guest_known=false;a->pending_feed=0;
 a->swim_feed_active=false;a->quitting=false;a->solo_call=false;a->follows_call=false;
 memset(a->food,0,sizeof(a->food));
#ifndef XIAOTAI_AQUARIUM_TRANSPORT_ONLY
 if(a->growth_enabled)update_habitat(a);
#endif
 if(notify&&a->port.call)a->port.call(AQUARIUM_HANGUP,a->peer,a->visit,a->port.ctx);
}
#ifdef XIAOTAI_AQUARIUM_TRANSPORT_ONLY
void aquarium_transport_init(aquarium_t *a,const char *id,const aquarium_port_t *p)
{
 memset(a,0,sizeof(*a));a->port=*p;
 /* AQV1 still requires an endpoint ID in its HELLO/SNAPSHOT envelope. The
  * script supplies its own scene and receives only the RTC session state. */
 if(id_valid(id,sizeof(a->local.fish.id)))strcpy(a->local.fish.id,id);
 a->display=a->local;
 mic_off(a);
}
#else
void aquarium_init(aquarium_t*a,const aquarium_scene_t*s,const aquarium_port_t*p){
 memset(a,0,sizeof(*a));if(p)a->port=*p;
 if(aquarium_scene_valid(s))a->local=*s;else aquarium_default_scene(&a->local,"local-fish",1);
 a->display=a->local;swim_init(&a->swimmers[0],&a->local.fish,0,false);mic_off(a);
}
#endif

static bool begin(aquarium_t*a,const char*peer,const char*visit,bool contact,bool host){
 if(a->phase!=AQUARIUM_HOME||!contact||!id_valid(peer,65)||!id_valid(visit,65))return false;
 if(!strcmp(visit,a->visit))return false; /* retired call IDs never recreate an approval */
 strcpy(a->peer,peer);strcpy(a->visit,visit);a->host=host;a->guest_known=false;
 a->phase=host?AQUARIUM_PENDING:AQUARIUM_REQUESTING;a->deadline=a->now+AQUARIUM_APPROVAL_MS;
 a->feed_count=0;a->last_feed=0;a->next_feed=0;a->pending_feed=0;a->motion_seq=0;a->rx_motion=0;
 a->snapshots=(aquarium_snapshot_stats_t){0};
 a->remote_feed_count=0;
 a->growth_peer=a->growth_synced=a->quitting=a->solo_call=a->follows_call=false;
 a->growth_offers=0;a->growth_seq=a->growth_received=0;
 a->guest_eaten=a->remote_host_eaten=0;
 memset(a->food,0,sizeof(a->food));
 a->swim_feed_active=false;
 mic_off(a);return true;
}
bool aquarium_request(aquarium_t*a,const char*p,const char*v,bool contact){
 if(!begin(a,p,v,contact,false))return false;
 if(!a->port.call||a->port.call(AQUARIUM_DIAL,p,v,a->port.ctx)!=0){end(a,false);return false;}return true;
}
bool aquarium_bind_visit(aquarium_t*a,const char*peer,const char*request,const char*visit){
 if(a->phase!=AQUARIUM_REQUESTING||a->linked||!peer||!request||
    strcmp(peer,a->peer)||strcmp(request,a->visit)||!id_valid(visit,65))return false;
 strcpy(a->visit,visit);return true;
}
bool aquarium_incoming(aquarium_t*a,const char*p,const char*v,bool contact){
 return begin(a,p,v,contact,true);
}
bool aquarium_decide(aquarium_t*a,bool accept){
 if(a->phase!=AQUARIUM_PENDING)return false;
 a->phase=accept?AQUARIUM_CONNECTING:AQUARIUM_HOME;
 if(accept)a->deadline=a->now+10000U;
 int rc=a->port.call?a->port.call(accept?AQUARIUM_ACCEPT:AQUARIUM_REJECT,a->peer,a->visit,a->port.ctx):-1;
 if(!accept||rc!=0){a->phase=AQUARIUM_PENDING;end(a,false);}
 return rc==0;
}
static void init_default_visitor(aquarium_t *a){
#ifdef XIAOTAI_AQUARIUM_TRANSPORT_ONLY
 memset(&a->guest,0,sizeof(a->guest));
 strcpy(a->guest.id,"visitor-fish");
 a->guest.seed=a->local.fish.seed^0x5a5a5a5aU;
 a->guest.color=0x9ae1deU;
 a->guest_known=true;
#else
 aquarium_scene_t fallback;
 aquarium_default_scene(&fallback,"visitor-fish",a->local.fish.seed^0x5a5a5a5aU);
 a->guest=fallback.fish;
 a->guest.color=0x9ae1deU;
 a->guest_known=true;
 swim_init(&a->swimmers[1],&a->guest,a->now,true);
 swim_positions(a);
#endif
}
bool aquarium_enter_solo_active(aquarium_t *a){
 if(!a||a->phase!=AQUARIUM_CONNECTING||!a->linked)return false;
 a->host=true;a->solo_call=true;a->phase=AQUARIUM_ACTIVE;a->display=a->local;
 a->last_rx=a->now;
 init_default_visitor(a);
 return true;
}
bool aquarium_attach_audio_call(aquarium_t *a,const char *peer,const char *visit,
                                uint32_t generation,bool mic_enabled){
 if(!a||a->phase!=AQUARIUM_HOME||!generation||!id_valid(peer,65)||!id_valid(visit,65))return false;
 strcpy(a->peer,peer);strcpy(a->visit,visit);
 a->generation=generation;a->linked=true;a->host=true;a->solo_call=true;a->follows_call=true;
 a->phase=AQUARIUM_ACTIVE;a->display=a->local;
 a->last_rx=a->now;a->last_tx=a->now;
 a->feed_count=0;a->last_feed=0;a->next_feed=0;a->pending_feed=0;a->motion_seq=0;a->rx_motion=0;
 a->snapshots=(aquarium_snapshot_stats_t){0};
 a->remote_feed_count=0;
 a->growth_peer=a->growth_synced=a->quitting=false;
 a->growth_offers=0;a->growth_seq=a->growth_received=0;
 a->guest_eaten=a->remote_host_eaten=0;
 memset(a->food,0,sizeof(a->food));
 a->swim_feed_active=false;
 a->mic_enabled=mic_enabled;
 init_default_visitor(a);
 return true;
}
void aquarium_detach_keep_call(aquarium_t *a){
 if(!a)return;
 end(a,false);
}
void aquarium_connected(aquarium_t*a,uint32_t generation){
 if((a->phase!=AQUARIUM_REQUESTING&&a->phase!=AQUARIUM_CONNECTING)||a->linked||!generation)return;
 a->generation=generation;a->linked=true;a->phase=AQUARIUM_CONNECTING;a->last_rx=a->now;a->deadline=a->now+10000U;
 a->last_tx=a->now;mic_off(a);
 if(!a->host){uint8_t p[73];fish_write(&a->local.fish,p);(void)send_packet(a,HELLO,p,sizeof(p));}
}
static bool snapshot(aquarium_t*a){
 uint8_t p[448];int n=aquarium_scene_encode(&a->display,p,sizeof(p));if(n<0)return false;
 fish_write(&a->guest,p+n);for(unsigned i=0;i<4;i++)put16(p+n+73+i*2,a->positions[i]);put32(p+n+81,a->feed_count);
 put32(p+n+85,a->motion_seq);
 return send_packet(a,SNAPSHOT,p,(size_t)n+89);
}

#ifndef XIAOTAI_AQUARIUM_TRANSPORT_ONLY
static bool send_growth_state(aquarium_t *a)
{
 uint8_t p[AQUARIUM_STATE_PAYLOAD];
 put32(p,++a->growth_seq);
 for(unsigned i=0;i<4;i++)put16(p+4+2*i,a->positions[i]);
 put16(p+12,a->progress.eaten);put16(p+14,a->guest_eaten);p[16]=a->quitting;
 for(unsigned i=0;i<AQUARIUM_FOOD_GROUPS;i++){
  uint8_t *entry=p+17+7*i;
  const aquarium_food_t *food=&a->food[i];
  uint32_t age=a->now-food->born;
  put16(entry,food->origin.x);put16(entry+2,food->origin.y);
  put16(entry+4,(uint16_t)(age<AQUARIUM_FOOD_LIFETIME_MS?age:AQUARIUM_FOOD_LIFETIME_MS));
  entry[6]=age<AQUARIUM_FOOD_LIFETIME_MS?food->remaining:0;
 }
 return send_packet(a,GROWTH_STATE,p,sizeof(p));
}

static void begin_growth_exit(aquarium_t *a)
{
 if(a->quitting)return;
 a->quitting=true;a->exit_deadline=a->now+1800U;mic_off(a);
 if(a->host)(void)send_growth_state(a);
 else (void)send_packet(a,GROWTH_EXIT,NULL,0);
}

static bool receive_growth_state(aquarium_t *a,const uint8_t *p)
{
 uint32_t seq=get32(p);
 if(!seq||p[16]>1||get16(p+12)>AQUARIUM_GROWTH_CAP||get16(p+14)>AQUARIUM_GROWTH_CAP)return false;
 for(unsigned i=0;i<AQUARIUM_FOOD_GROUPS;i++){
  const uint8_t *entry=p+17+7*i;
  if(entry[6]>7||get16(entry+4)>AQUARIUM_FOOD_LIFETIME_MS)return false;
 }
 if(seq<=a->growth_received)return true;
 a->growth_received=seq;a->growth_peer=true;
 a->remote_host_eaten=get16(p+12);
 uint16_t eaten=get16(p+14);
 if(eaten>=a->progress.eaten)a->progress.eaten=eaten;
 for(unsigned i=0;i<4;i++)a->positions[i]=get16(p+4+i*2);
 for(unsigned i=0;i<AQUARIUM_FOOD_GROUPS;i++){
  const uint8_t *entry=p+17+7*i;
  aquarium_food_t next={.origin={get16(entry),get16(entry+2)},
      .born=a->now-get16(entry+4),.remaining=entry[6]};
  aquarium_food_t *old=&a->food[i];
  uint32_t old_age=a->now-old->born;
  if(old->remaining&&next.remaining&&old_age<AQUARIUM_FOOD_LIFETIME_MS&&
     old->origin.x==next.origin.x&&old->origin.y==next.origin.y&&a->now-next.born<old_age)
   next.born=old->born;
  *old=next;
 }
 a->growth_synced=true;
 if(p[16]&&send_packet(a,LEAVE,NULL,0))end(a,true);
 return true;
}

#endif

bool aquarium_receive(aquarium_t*a,uint32_t generation,const char*peer,const uint8_t*p,size_t n){
 if(!a||!a->linked||generation!=a->generation||!peer||strcmp(peer,a->peer)||!p||n<6||n>AQUARIUM_PACKET_MAX)return false;
 size_t v=p[5];if(memcmp(p,"AQV1",4)||v!=strlen(a->visit)||n<6+v||memcmp(p+6,a->visit,v)){a->bad_packets++;return false;}
 unsigned type=p[4];p+=6+v;n-=6+v;bool ok=false;
#ifndef XIAOTAI_AQUARIUM_TRANSPORT_ONLY
 if(type==GROWTH_CAPS&&a->growth_enabled&&a->host&&a->phase==AQUARIUM_ACTIVE&&n==3&&p[0]==1){
  uint16_t base=get16(p+1);
  if(base>AQUARIUM_GROWTH_CAP)return false;
  if(!a->growth_peer){a->growth_peer=true;a->guest_eaten=base;}
  ok=send_growth_state(a);
 }else if(type==GROWTH_STATE&&a->growth_enabled&&!a->host&&a->phase==AQUARIUM_ACTIVE&&n==AQUARIUM_STATE_PAYLOAD){
  ok=receive_growth_state(a,p);
 }else if(type==GROWTH_EXIT&&a->growth_peer&&a->host&&a->phase==AQUARIUM_ACTIVE&&!n){
  begin_growth_exit(a);ok=true;
 }else
#endif
 if(type==HELLO&&a->host&&n==73){
  aquarium_fish_t guest;if(!fish_read(&guest,p)||!strcmp(guest.id,a->local.fish.id))return false;
  if(!a->guest_known||a->solo_call){
   a->guest=guest;a->guest_known=true;a->solo_call=false;
#ifndef XIAOTAI_AQUARIUM_TRANSPORT_ONLY
   swim_init(&a->swimmers[1],&a->guest,a->now,true);
   swim_positions(a);
#endif
  }
  ok=snapshot(a);
  if(ok)a->phase=AQUARIUM_ACTIVE;
 }else if(type==SNAPSHOT&&!a->host&&n>=171){
  size_t sn=n-89;aquarium_scene_t scene;aquarium_fish_t guest;
  if(!aquarium_scene_decode(&scene,p,sn)||!fish_read(&guest,p+sn)||strcmp(guest.id,a->local.fish.id))return false;
  uint32_t count=get32(p+sn+81),seq=get32(p+sn+85);
  if(a->phase==AQUARIUM_ACTIVE&&(count<a->feed_count||seq<a->rx_motion))return true;
  a->rx_motion=seq;
  if(a->snapshots.count) {
   uint32_t gap=a->now-a->snapshots.at_ms;
   if(a->snapshots.count==1||gap<a->snapshots.min_gap_ms)a->snapshots.min_gap_ms=gap;
   if(gap>a->snapshots.max_gap_ms)a->snapshots.max_gap_ms=gap;
  }
  a->snapshots.at_ms=a->now;a->snapshots.count++;
  /* The host synchronizes the layout and poses. The echoed ID assigns our slot. */
  a->display=scene;a->guest=a->local.fish;a->guest_known=true;a->feed_count=count;
  if(!a->growth_synced)for(unsigned i=0;i<4;i++)a->positions[i]=get16(p+sn+73+i*2);
  a->phase=AQUARIUM_ACTIVE;ok=true;
 }else if(type==MOTION&&!a->host&&a->phase==AQUARIUM_ACTIVE&&n==12){
  uint32_t seq=get32(p);if(a->growth_synced||seq<=a->rx_motion)return true;a->rx_motion=seq;
  for(unsigned i=0;i<4;i++)a->positions[i]=get16(p+4+i*2);
  ok=true;
#ifndef XIAOTAI_AQUARIUM_TRANSPORT_ONLY
 }else if(type==FEED&&a->host&&a->phase==AQUARIUM_ACTIVE&&(n==4||n==8)){
  uint32_t id=get32(p);if(!id||id>a->last_feed+1U)return false;
  if(id>a->last_feed){
   aquarium_point_t point=n==8?(aquarium_point_t){get16(p+4),get16(p+6)}:(aquarium_point_t){0};
   a->last_feed=id;
   if(!a->quitting&&(!a->growth_enabled||food_room(a))){
    a->feed_count++;swim_feed(a,n==8?&point:NULL);
   }
  }
  uint8_t ack[8];put32(ack,id);put32(ack+4,a->feed_count);ok=send_packet(a,FEED_ACK,ack,8);
 }else if(type==FEED_ACK&&!a->host&&a->phase==AQUARIUM_ACTIVE&&n==8){
  uint32_t id=get32(p);if(id!=a->pending_feed)return false;
  a->pending_feed=0;a->feed_count=get32(p+4);ok=true;
 }else if(type==FEED_SPOT&&!a->host&&a->phase==AQUARIUM_ACTIVE&&n==8){
  uint32_t count=get32(p);
  if(count>a->remote_feed_count&&count>=a->feed_count){
   aquarium_point_t point={get16(p+4),get16(p+6)};
   a->remote_feed_count=count;a->feed_count=count;swim_feed(a,&point);
  }
  ok=true;
#endif
 }else if(type==LEAVE&&n==0){end(a,true);return true;}
 if(ok)a->last_rx=a->now;else a->bad_packets++;
 return ok;
}
void aquarium_disconnected(aquarium_t*a,uint32_t generation){if(a->linked&&a->generation==generation)end(a,false);}
void aquarium_cancelled(aquarium_t*a,const char*peer,const char*visit){
 if(peer&&visit&&a->phase!=AQUARIUM_HOME&&!strcmp(peer,a->peer)&&!strcmp(visit,a->visit))end(a,false);
}
void aquarium_return(aquarium_t*a){
 if(a->phase==AQUARIUM_HOME)return;
#ifndef XIAOTAI_AQUARIUM_TRANSPORT_ONLY
 if(a->phase==AQUARIUM_ACTIVE&&a->growth_peer){
  begin_growth_exit(a);return;
 }
#endif
 (void)send_packet(a,LEAVE,NULL,0);end(a,true);
}
void aquarium_contact_removed(aquarium_t*a,const char*peer,bool authoritative){
 if(authoritative&&peer&&a->phase!=AQUARIUM_HOME&&!strcmp(peer,a->peer))aquarium_return(a);
}
void aquarium_contact_event(aquarium_t*a,const char*type,const char*contact_type,
                            const char*action,const char*peer,bool authenticated){
 if(authenticated&&type&&contact_type&&action&&!strcmp(type,"callers_update")&&
    !strcmp(contact_type,"device")&&!strcmp(action,"delete"))aquarium_contact_removed(a,peer,true);
}
bool aquarium_local_mic(aquarium_t*a,bool on){
 if(a->phase!=AQUARIUM_ACTIVE||a->quitting)return false;
 if(a->mic_enabled!=on){a->mic_enabled=on;if(a->port.mic)a->port.mic(on,a->port.ctx);}return true;
}
#ifndef XIAOTAI_AQUARIUM_TRANSPORT_ONLY
static bool send_feed_request(aquarium_t *a)
{
 uint8_t p[8];put32(p,a->pending_feed);
 if(!a->pending_feed_marked)return send_packet(a,FEED,p,4);
 put16(p+4,a->pending_feed_point.x);put16(p+6,a->pending_feed_point.y);
 return send_packet(a,FEED,p,8);
}
static bool feed_at(aquarium_t *a,const aquarium_point_t *point)
{
 if(a->quitting)return false;
 if(a->phase==AQUARIUM_HOME){
  if(a->growth_enabled&&!food_room(a))return false;
  swim_feed(a,point);return true;
 }
 if(a->phase!=AQUARIUM_ACTIVE||a->pending_feed)return false;
 if(a->host){
  if(a->growth_enabled&&!food_room(a))return false;
  a->feed_count++;swim_feed(a,point);
  if(!point)return snapshot(a);
  uint8_t p[8];put32(p,a->feed_count);put16(p+4,point->x);put16(p+6,point->y);
  return send_packet(a,FEED_SPOT,p,sizeof(p));
 }
 if(a->next_feed==UINT32_MAX)return false;
 a->pending_feed=++a->next_feed;a->feed_started=a->now;
 a->pending_feed_marked=point!=NULL;
 if(point){a->pending_feed_point=*point;if(!a->growth_synced)swim_feed(a,point);}
 return send_feed_request(a);
}
bool aquarium_feed(aquarium_t *a){return feed_at(a,NULL);}
bool aquarium_feed_at(aquarium_t *a,uint16_t x,uint16_t y)
{
 aquarium_point_t point={x,y};
 return feed_at(a,&point);
}
#endif

void aquarium_tick(aquarium_t*a,uint32_t now){
 a->now=now;
#ifndef XIAOTAI_AQUARIUM_TRANSPORT_ONLY
 swim_tick(a,now);
#endif
 if(a->phase==AQUARIUM_HOME)return;
 if(a->phase!=AQUARIUM_ACTIVE){
  if((int32_t)(now-a->deadline)>=0){aquarium_return(a);return;}
  if(a->linked&&!a->host&&now-a->last_tx>=500U){uint8_t p[73];fish_write(&a->local.fish,p);(void)send_packet(a,HELLO,p,73);a->last_tx=now;}
  return;
 }
#ifdef XIAOTAI_AQUARIUM_TRANSPORT_ONLY
 if(!a->solo_call&&!a->follows_call&&now-a->last_rx>5000U){end(a,true);return;}
 if(a->solo_call||now-a->last_tx<200U)return;
 a->last_tx=now;
 if(a->host){
  uint8_t p[12]={0};put32(p,++a->motion_seq);(void)send_packet(a,MOTION,p,sizeof(p));
 }else{
  uint8_t p[73];fish_write(&a->local.fish,p);(void)send_packet(a,HELLO,p,sizeof(p));
 }
#else
 if(a->quitting&&(int32_t)(now-a->exit_deadline)>=0){
  (void)send_packet(a,LEAVE,NULL,0);end(a,true);return;
 }
 if(!a->solo_call&&!a->follows_call&&now-a->last_rx>5000U){end(a,true);return;}
 if(a->solo_call)return;
 if(a->pending_feed&&now-a->feed_started>3000U){aquarium_return(a);return;}
 if(now-a->last_tx<200U)return;
 a->last_tx=now;
 if(a->quitting){
  if(a->host)(void)send_growth_state(a);
  else (void)send_packet(a,GROWTH_EXIT,NULL,0);
 }else if(a->host&&a->growth_peer){
  (void)send_growth_state(a);
 }else if(a->host){
  uint8_t p[12];put32(p,++a->motion_seq);for(unsigned i=0;i<4;i++)put16(p+4+i*2,a->positions[i]);(void)send_packet(a,MOTION,p,12);
 }else if(a->pending_feed){(void)send_feed_request(a);}
 else if(a->growth_enabled&&!a->growth_peer&&a->growth_offers<3U&&(a->growth_offers==0U||now-a->last_rx<380U)){
  uint8_t caps[3]={1,0,0};put16(caps+1,a->progress.eaten);
  a->growth_offers++;(void)send_packet(a,GROWTH_CAPS,caps,sizeof(caps));
 }
 else {uint8_t p[73];fish_write(&a->local.fish,p);(void)send_packet(a,HELLO,p,73);}
#endif
}
void aquarium_view(const aquarium_t*a,aquarium_view_t*v){
 memset(v,0,sizeof(*v));
#ifdef XIAOTAI_AQUARIUM_TRANSPORT_ONLY
 v->phase=a->phase;v->mic_enabled=a->mic_enabled;v->snapshots=a->snapshots;
 v->remote_motion=a->phase==AQUARIUM_ACTIVE&&!a->host;
 v->visiting=a->phase==AQUARIUM_ACTIVE&&a->guest_known;
 if(a->linked&&a->phase==AQUARIUM_ACTIVE)v->visit_generation=a->generation;
#else
 v->scene=a->display;v->fish[0]=a->display.fish;
 v->fish_count=1;v->positions[0]=(uint16_t)a->swimmers[0].x;v->positions[1]=(uint16_t)a->swimmers[0].y;
 v->cruise=(aquarium_cruise_t){a->swimmers[0],a->swim_at};
 v->phase=a->phase;v->mic_enabled=a->mic_enabled;v->snapshots=a->snapshots;
 v->remote_motion=a->phase==AQUARIUM_ACTIVE&&!a->host;
 if(a->phase==AQUARIUM_ACTIVE&&a->linked&&!a->quitting)v->visit_generation=a->generation;
 v->feed_visible=a->swim_feed_active&&a->feed_marked;v->feed_point=a->feed_point;
 v->eaten[0]=a->progress.eaten;
 if(a->phase==AQUARIUM_ACTIVE&&a->guest_known){
  v->visiting=true;v->fish_count=2;v->fish[1]=a->guest;memcpy(v->positions,a->positions,sizeof(v->positions));
  v->eaten[0]=a->host?a->progress.eaten:a->remote_host_eaten;
  v->eaten[1]=a->host?a->guest_eaten:a->progress.eaten;
 }
 if(a->growth_enabled&&(!v->remote_motion||a->growth_synced)){
  v->feed_visible=false;
  for(unsigned i=0;i<AQUARIUM_FOOD_GROUPS;i++){
   const aquarium_food_t *food=&a->food[i];
   uint32_t age=a->now-food->born;
   if(age>=AQUARIUM_FOOD_LIFETIME_MS)continue;
   unsigned remaining=AQUARIUM_FOOD_LIFETIME_MS-age;
   uint8_t opacity=(uint8_t)(remaining>=AQUARIUM_FOOD_FADE_MS?255U:
       remaining*255U/AQUARIUM_FOOD_FADE_MS);
   for(unsigned j=0;j<AQUARIUM_FOOD_PARTICLES;j++){
    if(!(food->remaining&(1U<<j)))continue;
    v->pellets[i*AQUARIUM_FOOD_PARTICLES+j]=(aquarium_pellet_t){pellet_position(food,j,age),opacity};
   }
  }
 }
#endif
}
