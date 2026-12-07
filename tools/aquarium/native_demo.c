/* Actual product core, fake call/RTC ports. The demo never claims real TiRTC/audio. */
#include "xiaotai_aquarium.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct {unsigned from;size_t n;uint8_t data[AQUARIUM_PACKET_MAX];} packet_t;
static aquarium_t nodes[2];static unsigned indices[2]={0,1};
static packet_t queue[64];static unsigned head,tail,packets,hangups,audio_frames;static uint32_t clock_ms,visit_number;
static const char*names[2]={"host","guest"};
static bool cancelled[2];
static int control(aquarium_call_action_t action,const char*peer,const char*visit,void*ctx){
 (void)peer;(void)visit;unsigned from=*(unsigned*)ctx;
 if(action==AQUARIUM_HANGUP)hangups++;
 if(action==AQUARIUM_HANGUP||action==AQUARIUM_REJECT)cancelled[from]=true;
 return 0;
}
static int wire(uint32_t cmd,const void*data,size_t n,void*ctx){
 if(cmd!=AQUARIUM_COMMAND||n>512||tail-head>=64)return -1;
 packet_t*p=&queue[tail++%64];p->from=*(unsigned*)ctx;p->n=n;memcpy(p->data,data,n);packets++;return (int)n;
}
static void mic(bool on,void*ctx){(void)on;(void)ctx;}
static void pump(void){
 for(unsigned from=0;from<2;from++)if(cancelled[from]){
  cancelled[from]=false;aquarium_cancelled(&nodes[1-from],names[from],nodes[from].visit);
 }
 unsigned budget=64;while(head<tail&&budget--){packet_t p=queue[head++%64];unsigned to=1-p.from;
 (void)aquarium_receive(&nodes[to],nodes[to].generation,names[p.from],p.data,p.n);}}
static void tick(void){clock_ms+=200;for(unsigned i=0;i<2;i++){aquarium_tick(&nodes[i],clock_ms);if(nodes[i].mic_enabled)audio_frames+=10;}pump();}
static void scene_json(const aquarium_scene_t*s){uint8_t p[512];int n=aquarium_scene_encode(s,p,512);printf("\"sceneHex\":\"");for(int i=0;i<n;i++)printf("%02x",p[i]);printf("\"");}
static void output(void){
 printf("{\"simulationOnly\":true,\"packets\":%u,\"hangups\":%u,\"mockAudioFrames\":%u,\"now\":%u,\"nodes\":[",packets,hangups,audio_frames,clock_ms);
 for(unsigned i=0;i<2;i++){aquarium_view_t v;aquarium_view(&nodes[i],&v);if(i)printf(",");
  printf("{\"phase\":%u,\"mic\":%s,\"fishCount\":%u,\"feedCount\":%u,",v.phase,v.mic_enabled?"true":"false",v.fish_count,nodes[i].feed_count);scene_json(&v.scene);
  printf(",\"guestColor\":%u,\"guestOutline\":[",v.fish[1].color);
  for(unsigned j=0;j<8;j++)printf("%s[%u,%u]",j?",":"",v.fish[1].outline[j].x,v.fish[1].outline[j].y);
  printf("],\"positions\":[%u,%u,%u,%u]}",v.positions[0],v.positions[1],v.positions[2],v.positions[3]);
 }printf("]}\n");fflush(stdout);
}
int main(int argc,char**argv){
 aquarium_scene_t scenes[2];for(unsigned i=0;i<2;i++){
  aquarium_default_scene(&scenes[i],i?"guest-fish":"host-fish",i?22:11);
  if(i){scenes[i].background=0x34224f;scenes[i].fish.color=0x64bdf0;}
  if(argc==3){uint8_t data[513];FILE*f=fopen(argv[i+1],"rb");if(!f)return 2;size_t n=fread(data,1,sizeof(data),f);fclose(f);if(!aquarium_scene_decode(&scenes[i],data,n))return 3;}
  aquarium_port_t port={control,wire,mic,&indices[i]};aquarium_init(&nodes[i],&scenes[i],&port);
 }
 char line[64];while(fgets(line,sizeof(line),stdin)){
  line[strcspn(line,"\r\n")]=0;
  if(!strcmp(line,"request")){char id[65];snprintf(id,sizeof(id),"visit-%u",++visit_number);if(aquarium_request(&nodes[1],"host",id,true))aquarium_incoming(&nodes[0],"guest",id,true);}
  else if(!strcmp(line,"accept")){if(aquarium_decide(&nodes[0],true)){aquarium_connected(&nodes[0],visit_number*2);aquarium_connected(&nodes[1],visit_number*2+1);}}
  else if(!strcmp(line,"reject")){if(aquarium_decide(&nodes[0],false))aquarium_return(&nodes[1]);}
  else if(!strcmp(line,"return"))aquarium_return(&nodes[1]);
  else if(!strcmp(line,"delete"))aquarium_contact_event(&nodes[0],"callers_update","device","delete","guest",true);
  else if(!strcmp(line,"drop")){head=tail;aquarium_disconnected(&nodes[0],nodes[0].generation);aquarium_disconnected(&nodes[1],nodes[1].generation);}
  else if(!strcmp(line,"feed"))(void)aquarium_feed(&nodes[1]);
  else if(!strcmp(line,"host-mic"))(void)aquarium_local_mic(&nodes[0],!nodes[0].mic_enabled);
  else if(!strcmp(line,"guest-mic"))(void)aquarium_local_mic(&nodes[1],!nodes[1].mic_enabled);
  else if(strcmp(line,"tick")&&strcmp(line,"status"))return 4;
  pump();tick();output();
 }return 0;
}
