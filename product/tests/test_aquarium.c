#include "xiaotai_aquarium.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { unsigned calls[4], sends, mic_on, mic_off; uint8_t packet[512]; size_t len; bool fail_send; } fake_t;
static int call(aquarium_call_action_t op,const char*p,const char*v,void*c){(void)p;(void)v;((fake_t*)c)->calls[op]++;return 0;}
static int send(uint32_t cmd,const void*d,size_t n,void*c){fake_t*f=c;assert(cmd==AQUARIUM_COMMAND);assert(n<=512);if(f->fail_send)return -1;memcpy(f->packet,d,n);f->len=n;f->sends++;return (int)n;}
static void mic(bool on,void*c){fake_t*f=c;if(on)f->mic_on++;else f->mic_off++;}
static void check_swimming(const aquarium_scene_t *scene)
{
 aquarium_t aquarium;
 aquarium_port_t port={0};
 aquarium_view_t view;
 aquarium_init(&aquarium,scene,&port);
 aquarium_view(&aquarium,&view);
 int previous=view.positions[0],previous_y=view.positions[1],low=previous,high=previous;
 int low_y=previous_y,high_y=previous_y;
 bool left=false,right=false;
 for(uint32_t now=40;now<=90000;now+=40){
  uint8_t previous_heading=aquarium.swimmers[0].heading;
  aquarium_tick(&aquarium,now);
  aquarium_view(&aquarium,&view);
  int x=view.positions[0],y=view.positions[1],delta=x-previous;
  uint8_t turn=(uint8_t)(aquarium.swimmers[0].heading-previous_heading);
  assert(turn<=2||turn>=254);
  assert(x>=7000&&x<=58500&&y>=14000&&y<=53500);
  assert(delta>=-352&&delta<=352&&y-previous_y>=-704&&y-previous_y<=704);
  if(x<low)low=x;
  if(x>high)high=x;
  if(y<low_y)low_y=y;
  if(y>high_y)high_y=y;
  left|=delta<0;
  right|=delta>0;
  previous=x;previous_y=y;
 }
 assert(high-low>=20000&&high_y-low_y>=12000&&left&&right);
 assert(aquarium_feed(&aquarium)&&aquarium.swim_feed_active);
 aquarium_tick(&aquarium,94000);
 assert(!aquarium.swim_feed_active);
}
static void check_waiting_swim(const aquarium_scene_t *scene, bool host)
{
 aquarium_t aquarium;
 fake_t wire={0};
 aquarium_port_t port={call,send,mic,&wire};
 aquarium_init(&aquarium,scene,&port);
 aquarium_tick(&aquarium,1000);
 assert(host?aquarium_incoming(&aquarium,"peer","delayed",true):
             aquarium_request(&aquarium,"peer","delayed",true));
 for(unsigned phase=0;phase<2;phase++){
  if(phase){
   if(host)assert(aquarium_decide(&aquarium,true));
   aquarium_connected(&aquarium,17);
  }
  aquarium_view_t before,after;
  aquarium_view(&aquarium,&before);
  for(unsigned i=0;i<2000;i+=40)aquarium_tick(&aquarium,aquarium.now+40);
  aquarium_view(&aquarium,&after);
  assert(after.fish_count==1&&after.phase==before.phase&&!after.mic_enabled);
  assert(abs((int)after.positions[0]-before.positions[0])+
         abs((int)after.positions[1]-before.positions[1])>1200);
 }
 aquarium_return(&aquarium);
 assert(aquarium.phase==AQUARIUM_HOME);
}
static void check_personalization(void)
{
 aquarium_scene_t first, second, restored;
 aquarium_default_scene(&first,"0123456789abcdef0123456789abcdef",11);
 aquarium_default_scene(&second,"fedcba9876543210fedcba9876543210",22);
 aquarium_fish_t original=first.fish;
 assert(aquarium_personalize_default_fish(&first.fish));
 assert(aquarium_personalize_default_fish(&second.fish));
 assert(!strcmp(first.fish.id,original.id)&&first.fish.seed==original.seed);
 assert(first.fish.color!=second.fish.color);
 assert(memcmp(first.fish.outline,second.fish.outline,sizeof(first.fish.outline)));
 original=first.fish;
 assert(!aquarium_personalize_default_fish(&first.fish));
 assert(!memcmp(&original,&first.fish,sizeof(original)));
 uint8_t encoded[338];
 int n=aquarium_scene_encode(&first,encoded,sizeof(encoded));
 assert(n>0&&aquarium_scene_decode(&restored,encoded,(size_t)n));
 assert(!aquarium_personalize_default_fish(&restored.fish));
 assert(!memcmp(&original,&restored.fish,sizeof(original)));
 aquarium_default_scene(&restored,"imported-fish",11);
 assert(!aquarium_personalize_default_fish(&restored.fish));
 aquarium_default_scene(&restored,"0123456789abcdef0123456789abcdef",11);
 restored.fish.color=0x123456;
 assert(!aquarium_personalize_default_fish(&restored.fish)&&restored.fish.color==0x123456);
 for(uint32_t seed=0;seed<256;seed++) {
  uint8_t mesh[6][3];
  aquarium_default_scene(&restored,"0123456789abcdef0123456789abcdef",seed);
  assert(aquarium_personalize_default_fish(&restored.fish));
  assert(aquarium_fish_triangles(&restored.fish,mesh)==6);
 }
}
static void check_mesh(const aquarium_fish_t*f){
 uint8_t mesh[6][3];unsigned count=aquarium_fish_triangles(f,mesh);assert(count==0||count==6);
 if(!count)return;
 int64_t polygon=0,triangles=0;
 for(unsigned i=0;i<8;i++)polygon+=(int64_t)f->outline[i].x*f->outline[(i+1)%8].y-(int64_t)f->outline[(i+1)%8].x*f->outline[i].y;
 for(unsigned i=0;i<count;i++){
  for(unsigned j=0;j<3;j++)assert(mesh[i][j]<8);
  aquarium_point_t a=f->outline[mesh[i][0]],b=f->outline[mesh[i][1]],c=f->outline[mesh[i][2]];
  int64_t cross=((int64_t)b.x-a.x)*((int64_t)c.y-a.y)-((int64_t)b.y-a.y)*((int64_t)c.x-a.x);
  assert(cross&&((cross>0)==(polygon>0)));triangles+=cross;
 }assert(triangles==polygon);
}
int main(void){
 check_personalization();
 aquarium_scene_t a_layout,b_layout,reloaded;
 aquarium_default_scene(&a_layout,"fish-a",11);
 aquarium_default_scene(&b_layout,"fish-b",22);
 assert(aquarium_seed_device_habitat(&a_layout,"test-device-a"));
 assert(aquarium_seed_device_habitat(&b_layout,"test-device-b"));
 assert(aquarium_scene_valid(&a_layout)&&aquarium_scene_valid(&b_layout));
 assert(a_layout.background!=b_layout.background);
 assert(a_layout.count!=b_layout.count||a_layout.elements[0].x!=b_layout.elements[0].x);
 for(unsigned i=0;i<a_layout.count;i++)assert(a_layout.elements[i].kind==3);
 for(unsigned i=0;i<b_layout.count;i++)assert(b_layout.elements[i].kind==3);
 aquarium_default_scene(&reloaded,"fish-a",11);
 assert(aquarium_seed_device_habitat(&reloaded,"test-device-a"));
 assert(memcmp(&a_layout,&reloaded,sizeof(a_layout))==0);
 assert(!aquarium_seed_device_habitat(&reloaded,"test-device-b"));
 aquarium_default_scene(&reloaded,"fish-a",11);
 reloaded.elements[1].color=0x123456;
 assert(!aquarium_seed_device_habitat(&reloaded,"test-device-a")&&reloaded.elements[1].kind==4);
 aquarium_scene_t s,t;uint8_t blob[512];aquarium_default_scene(&s,"host-fish",11);
 check_swimming(&s);
 check_waiting_swim(&s,false);
 check_waiting_swim(&s,true);
 uint8_t triangles[6][3];assert(aquarium_fish_triangles(&s.fish,triangles)==6);
 aquarium_fish_t degenerate=s.fish;memset(degenerate.outline,0,sizeof(degenerate.outline));
 assert(aquarium_fish_triangles(&degenerate,triangles)==0);
 check_mesh(&s.fish);aquarium_fish_t reversed=s.fish;
 for(unsigned i=0;i<8;i++)reversed.outline[i]=s.fish.outline[7-i];
 assert(aquarium_fish_triangles(&reversed,triangles)==6);check_mesh(&reversed);
 uint32_t random=17;
 for(unsigned sample=0;sample<1000;sample++){
  for(unsigned i=0;i<8;i++){random=random*1664525U+1013904223U;degenerate.outline[i].x=(uint16_t)(random>>16);random=random*1664525U+1013904223U;degenerate.outline[i].y=(uint16_t)(random>>16);}
  check_mesh(&degenerate);
 }
 int n=aquarium_scene_encode(&s,blob,sizeof(blob));assert(n>0);assert(aquarium_scene_decode(&t,blob,n));assert(memcmp(&s,&t,sizeof(s))==0);
 t=s;assert(!aquarium_scene_decode(&t,blob,n-1));assert(memcmp(&s,&t,sizeof(s))==0);
 for(int i=0;i<n;i++)assert(!aquarium_scene_decode(&t,blob,(size_t)i));
 uint8_t malformed[512];memcpy(malformed,blob,(size_t)n);malformed[n-73+32]=1;
 assert(!aquarium_scene_decode(&t,malformed,(size_t)n));
 fake_t hf={0},gf={0};aquarium_port_t hp={call,send,mic,&hf},gp={call,send,mic,&gf};aquarium_t h,g;
 aquarium_default_scene(&s,"0123456789abcdef0123456789abcdef",11);
 aquarium_default_scene(&t,"fedcba9876543210fedcba9876543210",22);
 assert(aquarium_personalize_default_fish(&s.fish));
 assert(aquarium_personalize_default_fish(&t.fish));
 assert(aquarium_seed_device_habitat(&s,"test-device-a"));
 assert(aquarium_seed_device_habitat(&t,"test-device-b"));
 aquarium_init(&h,&s,&hp);aquarium_init(&g,&t,&gp);
 assert(!aquarium_request(&g,"host","request-1",false));assert(aquarium_request(&g,"host","request-1",true));
 assert(!aquarium_bind_visit(&g,"wrong","request-1","v1"));
 assert(!aquarium_bind_visit(&g,"host","stale-request","v1"));
 assert(aquarium_bind_visit(&g,"host","request-1","v1"));
 assert(aquarium_incoming(&h,"guest","v1",true));assert(h.phase==AQUARIUM_PENDING&&!h.mic_enabled);
 assert(!aquarium_local_mic(&h,true));assert(hf.calls[AQUARIUM_ACCEPT]==0); /* friend != visit approval */
 assert(aquarium_decide(&h,true));assert(!aquarium_decide(&h,true));
 aquarium_connected(&h,10);aquarium_connected(&g,20);assert(gf.len>0);
 assert(!aquarium_bind_visit(&g,"host","v1","late-room"));
 assert(!aquarium_receive(&h,10,"forged",gf.packet,gf.len));
 hf.fail_send=true;
 assert(!aquarium_receive(&h,10,"guest",gf.packet,gf.len));
 assert(h.phase==AQUARIUM_CONNECTING&&g.phase==AQUARIUM_CONNECTING);
 hf.fail_send=false;
 assert(aquarium_receive(&h,10,"guest",gf.packet,gf.len));
 assert(g.phase==AQUARIUM_CONNECTING);
 assert(!aquarium_receive(&g,20,"host",hf.packet,hf.len-1));
 assert(g.phase==AQUARIUM_CONNECTING);
 assert(aquarium_receive(&g,20,"host",hf.packet,hf.len));
 assert(h.phase==AQUARIUM_ACTIVE&&g.phase==AQUARIUM_ACTIVE);assert(!h.mic_enabled&&!g.mic_enabled);
 aquarium_view_t v;aquarium_view(&g,&v);assert(v.fish_count==2&&v.scene.background==s.background&&v.visit_generation==20);
 assert(g.local.background==t.background&&!memcmp(&v.scene,&s,sizeof(s)));
 assert(!memcmp(&v.fish[0],&s.fish,sizeof(s.fish))&&!memcmp(&v.fish[1],&t.fish,sizeof(t.fish)));
 uint8_t old_snapshot[512];size_t old_n=hf.len;memcpy(old_snapshot,hf.packet,old_n);
 uint8_t different_echo[512];memcpy(different_echo,old_snapshot,old_n);
 size_t echo_start=old_n-89;
 different_echo[echo_start+37]^=1; /* RGB */
 different_echo[echo_start+41]^=1; /* First outline vertex */
 assert(aquarium_receive(&g,20,"host",different_echo,old_n));
 aquarium_view(&g,&v);
 assert(!memcmp(&v.fish[1],&t.fish,sizeof(t.fish)));
 aquarium_view(&h,&v);
 assert(!memcmp(&v.fish[0],&s.fish,sizeof(s.fish))&&!memcmp(&v.fish[1],&t.fish,sizeof(t.fish)));
 aquarium_tick(&h,200);assert(aquarium_receive(&g,20,"host",hf.packet,hf.len));
 uint16_t newest_x=g.positions[0];
 assert(aquarium_receive(&g,20,"host",old_snapshot,old_n));
 assert(g.positions[0]==newest_x); /* late snapshot must not rewind newer motion */
 uint8_t late_motion[20]={ 'A','Q','V','1',3,2,'v','1' };
 assert(aquarium_receive(&g,20,"host",late_motion,sizeof(late_motion)));
 assert(g.positions[0]==newest_x); /* a reordered motion packet also leaves the render target alone */
 for(size_t size=0;size<old_n;size++)assert(!aquarium_receive(&g,20,"host",old_snapshot,size));
 assert(g.phase==AQUARIUM_ACTIVE);
 assert(aquarium_local_mic(&g,true));assert(gf.mic_on==1);assert(aquarium_local_mic(&g,false));assert(g.phase==AQUARIUM_ACTIVE);
 assert(aquarium_feed(&g));uint8_t feed[512];size_t fl=gf.len;memcpy(feed,gf.packet,fl);
 assert(aquarium_receive(&h,10,"guest",feed,fl));assert(h.feed_count==1);
 assert(aquarium_receive(&h,10,"guest",feed,fl));assert(h.feed_count==1);
 assert(aquarium_receive(&g,20,"host",hf.packet,hf.len));
 assert(aquarium_feed_at(&g,9000,47000));
 assert(aquarium_receive(&h,10,"guest",gf.packet,gf.len));
 aquarium_view(&h,&v);assert(v.feed_visible&&v.feed_point.x==9000&&v.feed_point.y==47000);
 assert(aquarium_receive(&g,20,"host",hf.packet,hf.len));
 aquarium_view(&g,&v);assert(v.feed_visible&&v.feed_point.x==9000&&v.feed_point.y==47000);
 assert(aquarium_feed_at(&h,48000,12000));
 assert(aquarium_receive(&g,20,"host",hf.packet,hf.len));
 aquarium_view(&g,&v);assert(v.feed_visible&&v.feed_point.x==48000&&v.feed_point.y==12000);
 aquarium_contact_removed(&h,"guest",false);assert(h.phase==AQUARIUM_ACTIVE);
 aquarium_contact_removed(&h,"unrelated",true);assert(h.phase==AQUARIUM_ACTIVE);
 aquarium_contact_event(&h,"callers_update","voip","delete","guest",true);assert(h.phase==AQUARIUM_ACTIVE);
 aquarium_contact_event(&h,"callers_update","device","delete","guest",false);assert(h.phase==AQUARIUM_ACTIVE);
 aquarium_contact_event(&h,"callers_update","device","delete","guest",true);assert(h.phase==AQUARIUM_HOME&&hf.calls[AQUARIUM_HANGUP]==1);
 aquarium_contact_removed(&h,"guest",true);aquarium_disconnected(&h,10);assert(hf.calls[AQUARIUM_HANGUP]==1);
 assert(aquarium_receive(&g,20,"host",hf.packet,hf.len));assert(g.phase==AQUARIUM_HOME&&!memcmp(&g.display,&t,sizeof(t)));
 aquarium_view(&g,&v);assert(!v.visit_generation);
 assert(!aquarium_incoming(&h,"guest","v1",true)); /* duplicate retired visit */
 assert(aquarium_request(&g,"host","v2",true));aquarium_connected(&g,21);aquarium_disconnected(&g,20);assert(g.phase==AQUARIUM_CONNECTING);
 aquarium_disconnected(&g,21);assert(g.phase==AQUARIUM_HOME&&!g.mic_enabled);
 assert(aquarium_incoming(&h,"guest","v3",true));assert(aquarium_decide(&h,false));assert(h.phase==AQUARIUM_HOME&&hf.calls[AQUARIUM_REJECT]==1);
 assert(aquarium_request(&g,"host","v4",true));aquarium_tick(&g,30001);assert(g.phase==AQUARIUM_HOME);
 assert(aquarium_request(&g,"host","v5",true));
 aquarium_cancelled(&g,"host","old");assert(g.phase==AQUARIUM_REQUESTING);
 aquarium_cancelled(&g,"wrong","v5");assert(g.phase==AQUARIUM_REQUESTING);
 aquarium_cancelled(&g,"host","v5");assert(g.phase==AQUARIUM_HOME);
 unsigned hangs=gf.calls[AQUARIUM_HANGUP];aquarium_cancelled(&g,"host","v5");assert(gf.calls[AQUARIUM_HANGUP]==hangs);

 /* The same devices can visit in the opposite direction without saving the other layout. */
 assert(aquarium_request(&h,"guest","reverse-request",true));
 assert(aquarium_bind_visit(&h,"guest","reverse-request","reverse-visit"));
 assert(aquarium_incoming(&g,"host","reverse-visit",true));
 assert(aquarium_decide(&g,true));
 aquarium_connected(&g,22);aquarium_connected(&h,11);
 assert(aquarium_receive(&g,22,"host",hf.packet,hf.len));
 assert(aquarium_receive(&h,11,"guest",gf.packet,gf.len));
 assert(h.phase==AQUARIUM_ACTIVE&&g.phase==AQUARIUM_ACTIVE);
 aquarium_view(&h,&v);assert(v.fish_count==2&&v.scene.background==t.background);
 assert(!memcmp(&v.scene,&t,sizeof(t)));
 assert(!memcmp(&v.fish[0],&t.fish,sizeof(t.fish))&&!memcmp(&v.fish[1],&s.fish,sizeof(s.fish)));
 aquarium_view(&g,&v);
 assert(!memcmp(&v.fish[0],&t.fish,sizeof(t.fish))&&!memcmp(&v.fish[1],&s.fish,sizeof(s.fish)));
 aquarium_return(&h);assert(aquarium_receive(&g,22,"host",hf.packet,hf.len));
 assert(h.phase==AQUARIUM_HOME&&g.phase==AQUARIUM_HOME);
 assert(h.display.background==s.background&&g.display.background==t.background);
 aquarium_view(&h,&v);assert(v.fish_count==1&&!memcmp(&v.fish[0],&s.fish,sizeof(s.fish)));
 aquarium_view(&g,&v);assert(v.fish_count==1&&!memcmp(&v.fish[0],&t.fish,sizeof(t.fish)));

 aquarium_scene_t largest=s;largest.count=AQUARIUM_ELEMENTS_MAX;
 for(unsigned i=0;i<AQUARIUM_ELEMENTS_MAX;i++)largest.elements[i]=(aquarium_element_t){(uint16_t)(i+1),1,1000,1000,500,500,0x123456};
 assert(aquarium_scene_encode(&largest,blob,sizeof(blob))==338);
 aquarium_init(&h,&largest,&hp);char long_visit[65];memset(long_visit,'v',64);long_visit[64]=0;
 assert(aquarium_request(&g,"host",long_visit,true));assert(aquarium_incoming(&h,"guest",long_visit,true));
 assert(aquarium_decide(&h,true));aquarium_connected(&h,30);aquarium_connected(&g,40);
 assert(aquarium_receive(&h,30,"guest",gf.packet,gf.len));assert(hf.len==497);
 assert(aquarium_receive(&g,40,"host",hf.packet,hf.len));assert(g.display.count==16);

 /* Solo active audio call (peer outside aquarium or older FW without AQV1):
  * local aquarium shows 2 fish (own + default visitor), survives >10s with no
  * peer packets, upgrades seamlessly if HELLO arrives later, and detaches cleanly
  * without hanging up when transitioning to video call. */
 aquarium_init(&h,&s,&hp);
 unsigned pre_hangups=hf.calls[AQUARIUM_HANGUP];
 assert(aquarium_incoming(&h,"guest","solo-v1",true));
 assert(aquarium_decide(&h,true));
 aquarium_connected(&h,50);
 assert(h.phase==AQUARIUM_CONNECTING);
 assert(aquarium_enter_solo_active(&h));
 assert(h.phase==AQUARIUM_ACTIVE&&h.solo_call&&h.guest_known);
 aquarium_tick(&h,20000); /* >5s with zero peer AQV1 packets: must stay active */
 assert(h.phase==AQUARIUM_ACTIVE&&hf.calls[AQUARIUM_HANGUP]==pre_hangups);
 aquarium_view(&h,&v);
 assert(v.fish_count==2&&v.visiting&&!v.remote_motion&&v.visit_generation==50);
 /* Detach without hanging up (e.g. video call acceptance): */
 aquarium_detach_keep_call(&h);
 assert(h.phase==AQUARIUM_HOME&&!h.solo_call&&hf.calls[AQUARIUM_HANGUP]==pre_hangups);
 aquarium_view(&h,&v);assert(v.fish_count==1&&!v.visiting);
 /* Mid-call entry into aquarium during an already-active device audio call: */
 assert(aquarium_attach_audio_call(&h,"guest","mid-v2",51,true));
 assert(h.phase==AQUARIUM_ACTIVE&&h.solo_call&&h.mic_enabled&&h.generation==51);
 aquarium_view(&h,&v);assert(v.fish_count==2&&v.visiting&&v.mic_enabled);
 aquarium_disconnected(&h,51);
 assert(h.phase==AQUARIUM_HOME&&!h.solo_call&&!h.mic_enabled);
 puts("aquarium: codec, per-visit approval, two fish, persistence isolation, mute, idempotent feed, solo-active/mid-call/detach cleanup passed");
}
