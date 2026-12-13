#include "../src/sst_dev_tools.h"
#include "../src/sst_destinations.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void near(float a,float b);
static void env(const char *name,const char *value){
#ifdef _WIN32
 assert(!_putenv_s(name,value?value:""));
#else
 assert(!(value?setenv(name,value,1):unsetenv(name)));
#endif
}
// Release gate (docs/debug-switches.md): with no debug switch a player cannot reach moon jump,
// noclip or Teleport anywhere; Teleport to player stays a normal feature.
static void release_gate(void){
 assert(!sst_dev_tools_gate(NULL,NULL)&&!sst_dev_tools_gate(NULL,"")&&!sst_dev_tools_gate(NULL,"0")&&!sst_dev_tools_gate(NULL,"yes")&&!sst_dev_tools_gate(NULL,"11"));
 assert(sst_dev_tools_gate(NULL,"1")&&sst_dev_tools_gate("1",NULL)&&sst_dev_tools_gate("1","0"));
 env("LARECOMP_DEBUG_DATA",NULL);env("SST_DEV_TOOLS",NULL);sst_dev_reset();assert(!sst_dev_tools_unlocked());
 SstDevControls c=sst_dev_controls();c.moon_jump=c.noclip=true;c.flight_speed=900;sst_dev_set_controls(c);
 c=sst_dev_controls();assert(!c.moon_jump&&!c.noclip);near(c.flight_speed,900);
 assert(!sst_dev_queue_destination(0));assert(!sst_dev_status().busy);
 SstDevRequest q={0};assert(!sst_dev_take_request(&q));
 assert(sst_dev_queue_peer(2));assert(sst_dev_take_request(&q)&&q.kind==SST_DEV_PEER);sst_dev_finish(true,"peer");
 // The harness switch alone (launch-client.ps1 sets LARECOMP_DEBUG_DATA=1) keeps warp/moon/noclip.
 env("LARECOMP_DEBUG_DATA","1");sst_dev_reset();assert(sst_dev_tools_unlocked());
 c=sst_dev_controls();c.moon_jump=c.noclip=true;sst_dev_set_controls(c);c=sst_dev_controls();assert(c.moon_jump&&c.noclip);
 assert(sst_dev_queue_destination(0));assert(sst_dev_take_request(&q)&&q.kind==SST_DEV_DESTINATION);
 // Controls latched on do not survive losing the gate.
 env("LARECOMP_DEBUG_DATA",NULL);sst_dev_reset();c=sst_dev_controls();assert(!c.moon_jump&&!c.noclip);
}
// Active-switch report: one table, heavy and progress classes flagged, nothing when clean.
static void switch_report(void){
 size_t n=sst_debug_switch_count();assert(n>20&&!sst_debug_switch_at(n));
 bool probe=false,story=false,trace=false;
 for(size_t i=0;i<n;i++){
  const SstDebugSwitch *s=sst_debug_switch_at(i);assert(s&&s->name&&s->name[0]&&s->risk);env(s->name,NULL);
  for(size_t j=0;j<i;j++)assert(strcmp(s->name,sst_debug_switch_at(j)->name));
  if(!strcmp(s->name,"SST_ENEMY_PROBE"))probe=(s->risk&SST_SWITCH_HEAVY)!=0;
  if(!strcmp(s->name,"SST_STORY_TRIAL"))story=(s->risk&SST_SWITCH_PROGRESS)!=0;
  if(!strcmp(s->name,"SST_TRACE"))trace=s->risk==SST_SWITCH_LOG;
 }
 assert(probe&&story&&trace);
 char text[512]="x";unsigned risk=9;assert(!sst_debug_switches_active(text,sizeof text,&risk)&&!text[0]&&!risk);
 assert(!sst_debug_switches_banner(text,sizeof text)&&!text[0]);
 env("SST_TRACE","1");assert(sst_debug_switches_active(text,sizeof text,&risk)==1&&!strcmp(text,"SST_TRACE")&&risk==SST_SWITCH_LOG);
 env("SST_ENEMY_PROBE","1");env("LARECOMP_DEBUG_DATA","1");env("SST_STORY_TRIAL","476");
 assert(sst_debug_switches_active(text,sizeof text,&risk)==4);
 assert(strstr(text,"LARECOMP_DEBUG_DATA")&&strstr(text,"SST_ENEMY_PROBE")&&strstr(text,"SST_STORY_TRIAL")&&strstr(text,"SST_TRACE"));
 assert((risk&SST_SWITCH_HEAVY)&&(risk&SST_SWITCH_PROGRESS)&&(risk&SST_SWITCH_LOG));
 assert(sst_debug_switches_active(NULL,0,NULL)==4);
 char tiny[12];assert(sst_debug_switches_active(tiny,sizeof tiny,&risk)==4&&strlen(tiny)<sizeof tiny); // bounded, still counted
 char banner[768];assert(sst_debug_switches_banner(banner,sizeof banner)==4);
 assert(strstr(banner,"4 debug switches active")&&strstr(banner,"frame rate")&&strstr(banner,"shared progress"));
 env("SST_ENEMY_PROBE",NULL);env("LARECOMP_DEBUG_DATA",NULL);env("SST_STORY_TRIAL",NULL);
 assert(sst_debug_switches_banner(banner,sizeof banner)==1&&!strstr(banner,"frame rate")&&!strstr(banner,"shared progress"));
 env("SST_TRACE",NULL);
}
uint16_t sst_net_my_id(void){return 7;}
uint64_t sst_now_ms(void){return 1000;}
uint32_t sst_net_generation(void){return 23;}
SstStatus sst_net_status(char *why,int capacity){(void)why;(void)capacity;return SST_ONLINE;}
int sst_net_players(SstPlayer *out,int capacity){
 if(!out||capacity<1)return 0;
 *out=(SstPlayer){.id=2,.active=true,.presence_generation=12,.udp_scene=9};
 strcpy(out->scene.stage,"F001r");out->scene.room=1;out->scene.layer=1;return 1;
}
static void near(float a,float b){assert(fabsf(a-b)<.001f);}
int main(void){
 release_gate();switch_report();env("SST_DEV_TOOLS","1");
 sst_dev_reset();SstDevControls c=sst_dev_controls();assert(!c.moon_jump&&!c.noclip);near(c.flight_speed,600);
 c.moon_jump=c.noclip=true;c.flight_speed=NAN;sst_dev_set_controls(c);near(sst_dev_controls().flight_speed,600);
 c.flight_speed=-1;sst_dev_set_controls(c);near(sst_dev_controls().flight_speed,50);
 c.flight_speed=1e8;sst_dev_set_controls(c);near(sst_dev_controls().flight_speed,3000);
 assert(!sst_dev_queue_destination(sst_destination_count()));assert(sst_dev_queue_destination(0));assert(!sst_dev_queue_peer(2));
 SstDevRequest q={0};assert(!sst_dev_take_request(NULL));assert(sst_dev_take_request(&q));assert(q.kind==SST_DEV_DESTINATION&&q.serial);
 assert(!sst_dev_take_request(&q));assert(!sst_dev_queue_peer(2));sst_dev_finish(true,"done");assert(sst_dev_status().completed==1);
 assert(!sst_dev_queue_peer(0)&&!sst_dev_queue_peer(7));assert(sst_dev_queue_peer(2));assert(sst_dev_take_request(&q));assert(q.peer==2&&q.serial==2&&q.connection_generation==23&&q.presence_generation==12&&q.peer_scene_generation==9&&q.queued_ms==1000&&!strcmp(q.peer_scene.stage,"F001r"));
 sst_dev_finish(false,"left");assert(sst_dev_status().rejected==1&&!sst_dev_status().busy);
 float view[12]={1,0,0,0,0,1,0,0,0,0,1,0},out[3];
 assert(sst_dev_flight_delta(view,0,32767,false,false,false,600,.016,out));near(out[0],0);near(out[1],0);near(out[2],-9.6f);
 assert(sst_dev_flight_delta(view,32767,0,true,false,true,600,.016,out));near(hypotf(out[0],out[1]),28.8f);
 assert(sst_dev_flight_delta(view,0,0,true,true,false,600,.016,out));near(out[1],0);
 assert(sst_dev_flight_delta(view,1000,1000,false,false,false,600,.016,out));near(out[0],0);near(out[2],0);
 float vertical[12]={1,0,0,0,0,0,-1,0,0,1,0,0};
 assert(sst_dev_flight_delta(vertical,0,32767,true,false,false,600,.016,out));assert(out[1]>0&&out[2]<0);
 out[0]=7;out[1]=8;out[2]=9;assert(!sst_dev_flight_delta(view,0,0,false,false,false,NAN,.01,out));near(out[0],7);
 assert(!sst_dev_flight_delta(view,0,0,false,false,false,600,-1,out));assert(!sst_dev_flight_delta(view,0,0,false,false,false,600,1,out));
 view[0]=INFINITY;assert(!sst_dev_flight_delta(view,0,0,false,false,false,600,.01,out));near(out[1],8);
 sst_dev_reset();assert(!sst_dev_controls().noclip&&!sst_dev_controls().moon_jump&&!sst_dev_status().busy&&!sst_dev_status().completed);
 puts("developer controls: ephemeral defaults, bounded queue, reset and camera-relative motion PASS");return 0;
}
