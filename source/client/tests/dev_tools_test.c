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
// Owner decision 2026-12-13 (docs/debug-switches.md): moon jump, noclip and Teleport anywhere are
// available to every player with no switch, and a leftover SST_DEV_TOOLS neither gates nor warns.
static void travel_for_everyone(void){
 env("LARECOMP_DEBUG_DATA",NULL);env("SST_DEV_TOOLS",NULL);sst_dev_reset();assert(sst_dev_tools_unlocked());
 SstDevControls c=sst_dev_controls();assert(!c.moon_jump&&!c.noclip); // available, not enabled
 c.moon_jump=c.noclip=true;c.flight_speed=900;sst_dev_set_controls(c);
 c=sst_dev_controls();assert(c.moon_jump&&c.noclip);near(c.flight_speed,900);
 assert(sst_dev_queue_destination(0));SstDevRequest q={0};
 assert(sst_dev_take_request(&q)&&q.kind==SST_DEV_DESTINATION);sst_dev_finish(true,"warp");
 assert(sst_dev_queue_peer(2));assert(sst_dev_take_request(&q)&&q.kind==SST_DEV_PEER);sst_dev_finish(true,"peer");
 char banner[768]="x";
 env("SST_DEV_TOOLS","1");sst_dev_reset();assert(sst_dev_tools_unlocked());
 assert(!sst_debug_switches_banner(banner,sizeof banner)&&!banner[0]); // the tools never raise the warning
 env("SST_DEV_TOOLS","0");sst_dev_reset();assert(sst_dev_tools_unlocked()); // ignored, not an off switch
 c=sst_dev_controls();c.noclip=true;sst_dev_set_controls(c);assert(sst_dev_controls().noclip);
 env("SST_DEV_TOOLS",NULL);
 // A real debug switch still warns.
 env("LARECOMP_DEBUG_DATA","1");assert(sst_debug_switches_banner(banner,sizeof banner)==1&&strstr(banner,"LARECOMP_DEBUG_DATA"));
 env("LARECOMP_DEBUG_DATA",NULL);sst_dev_reset();assert(!sst_dev_controls().moon_jump&&!sst_dev_controls().noclip);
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
// Test-only 'sceneflag [<table>] <bit> <0|1>' (docs/debug-switches.md): the same LARECOMP_DEBUG_DATA gate
// as storyflag, so a release session (no debug data) never parses it; strict syntax and ranges.
static void sceneflag_command(void){
 unsigned t=99,b=99,v=99;
 env("LARECOMP_DEBUG_DATA",NULL);
 assert(sst_dev_parse_sceneflag("sceneflag 21 1\n",&t,&b,&v)==SST_SCENEFLAG_LOCKED&&t==99&&b==99&&v==99);
 env("LARECOMP_DEBUG_DATA","1");
 assert(sst_dev_parse_sceneflag("sceneflag 21 1\n",&t,&b,&v)==SST_SCENEFLAG_OK&&t==SST_SCENEFLAG_LIVE_TABLE&&b==21&&v==1);
 assert(sst_dev_parse_sceneflag("sceneflag 10 29 0",&t,&b,&v)==SST_SCENEFLAG_OK&&t==10&&b==29&&v==0);
 assert(sst_dev_parse_sceneflag("sceneflag 0 127 1 \r\n",&t,&b,&v)==SST_SCENEFLAG_OK&&t==0&&b==127&&v==1);
 assert(sst_dev_parse_sceneflag("sceneflag 25 0 1",&t,&b,&v)==SST_SCENEFLAG_OK&&t==25&&b==0);
 const char *bad[]={"sceneflag","sceneflag 21","sceneflag 128 1","sceneflag 21 2","sceneflag 26 0 1",
  "sceneflag 10 128 1","sceneflag 21 1 x","sceneflag 10 21 1 1","sceneflag -1 1","sceneflag 21 -1",
  "sceneflag x 1","sceneflags 21 1","storyflag 21 1","sceneflag 99999999999 1",NULL};
 for(int i=0;bad[i];i++){t=b=v=77;assert(sst_dev_parse_sceneflag(bad[i],&t,&b,&v)==SST_SCENEFLAG_USAGE&&t==77&&b==77&&v==77);}
 assert(sst_dev_parse_sceneflag(NULL,&t,&b,&v)==SST_SCENEFLAG_USAGE);
 env("LARECOMP_DEBUG_DATA","0"); // set at all is the debug switch, exactly as ENV() reads it
 assert(sst_dev_parse_sceneflag("sceneflag 21 1",&t,&b,&v)==SST_SCENEFLAG_OK);
 env("LARECOMP_DEBUG_DATA",NULL);
}
// Test-only 'place' follow-up: re-assert until the read-back holds, bounded, and never across a load.
static void place_followup(void){
 const float t[2]={2883,-1000},at[2]={2883.5f,-1000.5f},stepped[2]={2920,-1040},off[2]={2940,-1000},clamped[2]={3156.42f,-2215.4f},nan2[2]={NAN,-1000};
 assert(sst_dev_test_place_step(1,true,t,at)==SST_TEST_PLACE_HELD);
 assert(sst_dev_test_place_step(SST_TEST_PLACE_MAX_TICKS,true,t,at)==SST_TEST_PLACE_HELD);
 assert(sst_dev_test_place_step(1,true,t,clamped)==SST_TEST_PLACE_REASSERT);
 assert(sst_dev_test_place_step(SST_TEST_PLACE_MAX_TICKS-1,true,t,clamped)==SST_TEST_PLACE_REASSERT);
 assert(sst_dev_test_place_step(SST_TEST_PLACE_MAX_TICKS,true,t,clamped)==SST_TEST_PLACE_MISSED);
 assert(sst_dev_test_place_step(SST_TEST_PLACE_MAX_TICKS+5,true,t,clamped)==SST_TEST_PLACE_MISSED);
 assert(sst_dev_test_place_step(1,true,t,stepped)==SST_TEST_PLACE_HELD);  // a step after the write is not a clamp
 assert(sst_dev_test_place_step(1,true,t,off)==SST_TEST_PLACE_REASSERT);
 assert(sst_dev_test_place_step(1,true,t,nan2)==SST_TEST_PLACE_REASSERT);
 assert(sst_dev_test_place_step(1,false,t,at)==SST_TEST_PLACE_ABANDON);  // loaded, voided out or player changed
 assert(sst_dev_test_place_step(1,false,t,clamped)==SST_TEST_PLACE_ABANDON);
 assert(sst_dev_test_place_step(0,true,t,clamped)==SST_TEST_PLACE_REASSERT);
 assert(sst_dev_test_place_step(1,true,NULL,at)==SST_TEST_PLACE_ABANDON);
}
int main(void){
 sceneflag_command();
 place_followup();
 switch_report();travel_for_everyone();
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
