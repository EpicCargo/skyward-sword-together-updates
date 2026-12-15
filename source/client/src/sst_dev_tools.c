#include "sst_dev_tools.h"
#include "sst_destinations.h"
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static pthread_mutex_t mutex=PTHREAD_MUTEX_INITIALIZER;
static SstDevControls controls={.flight_speed=600};
static SstDevRequest request;
static SstDevStatus status;
static uint32_t serial;
// Owner decision 2026-12-13: the travel tools are available to every player; nothing gates them.
// Kept as a function because engine patch 0125 (Developer tab, game thread, diagnostics) calls it.
bool sst_dev_tools_unlocked(void) {return true;}
SstDevControls sst_dev_controls(void) {
    pthread_mutex_lock(&mutex);SstDevControls out=controls;pthread_mutex_unlock(&mutex);
    return out;
}
void sst_dev_set_controls(SstDevControls value) {
    if(!isfinite(value.flight_speed))value.flight_speed=600;
    value.flight_speed=fmaxf(50,fminf(3000,value.flight_speed));
    pthread_mutex_lock(&mutex);controls=value;pthread_mutex_unlock(&mutex);
}
static bool queue(SstDevRequest value) {
    pthread_mutex_lock(&mutex);
    bool accept=!status.busy && !request.kind;
    if(accept) { value.serial=++serial;if(!value.serial)value.serial=++serial;value.queued_ms=sst_now_ms();request=value;status.busy=true;snprintf(status.message,sizeof status.message,"Teleport queued; waiting for gameplay"); }
    pthread_mutex_unlock(&mutex);return accept;
}
bool sst_dev_queue_destination(size_t index) {
    if(!sst_destination_at(index))return false;
    return queue((SstDevRequest){.kind=SST_DEV_DESTINATION,.destination=index});
}
bool sst_dev_queue_peer(uint16_t peer) {
    if(!peer || peer==sst_net_my_id() || sst_net_status(NULL,0)!=SST_ONLINE)return false;
    uint32_t generation=sst_net_generation();SstPlayer players[SST_MAX_PLAYERS];
    int count=sst_net_players(players,SST_MAX_PLAYERS);
    if(generation!=sst_net_generation())return false;
    for(int i=0;i<count;i++)if(players[i].active && players[i].id==peer && players[i].scene.stage[0]) {
        SstDevRequest value={.kind=SST_DEV_PEER,.peer=peer,.connection_generation=generation,
            .presence_generation=players[i].presence_generation,.peer_scene_generation=players[i].udp_scene,
            .peer_scene=players[i].scene};
        return queue(value);
    }
    return false;
}
bool sst_dev_take_request(SstDevRequest *out) {
    if(!out)return false;
    pthread_mutex_lock(&mutex);bool have=request.kind!=SST_DEV_NONE;
    if(have){*out=request;request=(SstDevRequest){0};}
    pthread_mutex_unlock(&mutex);return have;
}
SstDevStatus sst_dev_status(void) {pthread_mutex_lock(&mutex);SstDevStatus out=status;pthread_mutex_unlock(&mutex);return out;}
void sst_dev_report(bool available,bool busy,const char *text) {
    pthread_mutex_lock(&mutex);status.available=available;status.busy=busy || request.kind!=SST_DEV_NONE;
    if(text)snprintf(status.message,sizeof status.message,"%s",text);
    pthread_mutex_unlock(&mutex);
}
void sst_dev_finish(bool success,const char *text) {
    pthread_mutex_lock(&mutex);status.busy=false;
    if(success)status.completed++;else status.rejected++;
    snprintf(status.message,sizeof status.message,"%s",text?text:success?"Teleport complete":"Teleport cancelled");
    pthread_mutex_unlock(&mutex);
}
void sst_dev_reset(void) {
    pthread_mutex_lock(&mutex);controls=(SstDevControls){.flight_speed=600};request=(SstDevRequest){0};status=(SstDevStatus){0};serial=0;pthread_mutex_unlock(&mutex);
}
// docs/debug-switches.md holds the full inventory; this table is what the start-up warning names.
static const SstDebugSwitch switches[]={
    {"LARECOMP_DEBUG_DATA",SST_SWITCH_PROGRESS|SST_SWITCH_TEST},
    {"SST_DEV_REQUEST_FILE",SST_SWITCH_PROGRESS|SST_SWITCH_TEST},{"SST_STORY_TRIAL",SST_SWITCH_PROGRESS},
    {"SST_PICKUP_TEST_FILE",SST_SWITCH_PROGRESS|SST_SWITCH_TEST},{"SST_RECOVERY_FILE",SST_SWITCH_PROGRESS|SST_SWITCH_TEST},
    {"SST_ENEMY_PROBE",SST_SWITCH_HEAVY},{"SST_MESH_CENSUS",SST_SWITCH_HEAVY},{"SST_POSE_PROBE",SST_SWITCH_HEAVY},
    {"SST_TEST_PEER_DEPTH_LOG",SST_SWITCH_HEAVY|SST_SWITCH_TEST},
    {"LARECOMP_VK_VALIDATION",SST_SWITCH_HEAVY},{"LARECOMP_VK_TRACE",SST_SWITCH_HEAVY},{"LARECOMP_VK_PROF",SST_SWITCH_HEAVY},
    {"LARECOMP_FNPROF",SST_SWITCH_HEAVY},{"LARECOMP_TRACE_SVC",SST_SWITCH_HEAVY},{"LARECOMP_PROF_SVC",SST_SWITCH_HEAVY},
    {"LARECOMP_SYNC_ALL",SST_SWITCH_HEAVY},{"LARECOMP_SLOW_FRAME_MS",SST_SWITCH_HEAVY|SST_SWITCH_TEST},
    {"LARECOMP_TICK_SCALE",SST_SWITCH_HEAVY|SST_SWITCH_TEST},{"LARECOMP_SCREENSHOT_EVERY",SST_SWITCH_HEAVY},
    {"LARECOMP_UNBUFFERED_LOG",SST_SWITCH_HEAVY},{"LARECOMP_TEST_COUNTER_DELAY_MS",SST_SWITCH_HEAVY|SST_SWITCH_TEST},
    {"SST_TRACE",SST_SWITCH_LOG},{"SST_PERF",SST_SWITCH_LOG},{"SST_PROP_TRACE",SST_SWITCH_LOG},{"SST_THROW_TRACE",SST_SWITCH_LOG},
    {"SST_NO_PLAYER_READ",SST_SWITCH_TEST},{"SST_PREVIEW_FILE",SST_SWITCH_TEST},{"SST_SOURCE74_HIDE_SWITCH",SST_SWITCH_TEST},
    {"SST_VIS71_METHODS",SST_SWITCH_TEST},{"SST_VIS72_MODEL_METHODS",SST_SWITCH_TEST},{"SST_VIS73_QUEUE_MODELS",SST_SWITCH_TEST},
    {"SST_VIS73_QUEUE_LOG",SST_SWITCH_TEST},{"SST_TEST_MODEL_BIRTH_LOG",SST_SWITCH_TEST},{"SST_TEST_MODEL_RECOVERY",SST_SWITCH_TEST},
    {"SST_TEST_SOURCE_GPU_DRAIN",SST_SWITCH_TEST},{"SST_TEST_SOURCE_GPU_DEFER",SST_SWITCH_TEST},
    {"SST_TEST_SOURCE_HARD_STOP",SST_SWITCH_TEST},{"SST_TEST_DELAY_SOURCE_REQUEST",SST_SWITCH_TEST},
    {"SST_TEST_DELAY_SOURCE_EXECUTE",SST_SWITCH_TEST},{"SST_TEST_RECOVERY_OLD_RECORD",SST_SWITCH_TEST},
    {"SST_TEST_AVATAR_REQUEST",SST_SWITCH_TEST},{"SST_TEST_RIGID_DROP_FILE",SST_SWITCH_TEST},
    {"LARECOMP_INPUT",SST_SWITCH_TEST},{"LARECOMP_INPUT_FILE",SST_SWITCH_TEST},{"LARECOMP_HOST_INPUT",SST_SWITCH_TEST},
    {"LARECOMP_NO_USER_INPUT",SST_SWITCH_TEST},{"LARECOMP_GAME_LIB",SST_SWITCH_TEST},
};
size_t sst_debug_switch_count(void) {return sizeof switches/sizeof *switches;}
const SstDebugSwitch *sst_debug_switch_at(size_t index) {return index<sst_debug_switch_count()?&switches[index]:NULL;}
unsigned sst_debug_switches_active(char *names,size_t cap,unsigned *risk) {
    unsigned count=0,classes=0;size_t used=0;
    if(names && cap)names[0]=0;
    for(size_t i=0;i<sst_debug_switch_count();i++) {
        if(!getenv(switches[i].name))continue;
        count++;classes|=switches[i].risk;
        size_t length=strlen(switches[i].name);
        if(names && used+length+2<=cap) {
            if(used)names[used++]=' ';
            memcpy(names+used,switches[i].name,length+1);used+=length;
        }
    }
    if(risk)*risk=classes;
    return count;
}
unsigned sst_debug_switches_banner(char *text,size_t cap) {
    char names[640];unsigned risk=0,count=sst_debug_switches_active(names,sizeof names,&risk);
    if(text && cap)text[0]=0;
    if(count && text && cap)snprintf(text,cap,"WARNING: %u debug switch%s active, not a normal play session: %s%s%s",
        count,count==1?"":"es",names,
        risk&SST_SWITCH_HEAVY?" | heavy probes can lower the frame rate":"",
        risk&SST_SWITCH_PROGRESS?" | test commands can change this save and the team's shared progress":"");
    return count;
}
bool sst_dev_flight_delta(const float view[12],int32_t x,int32_t y,bool up,bool down,bool boost,float speed,double seconds,float out[3]) {
    if(!view || !out || !isfinite(speed) || speed<50 || speed>3000 || !isfinite(seconds) || seconds<0 || seconds>.1)return false;
    for(unsigned i=0;i<12;i++)if(!isfinite(view[i]))return false;
    float right[2]={view[0],view[2]},forward[2]={-view[8],-view[10]};
    float rn=hypotf(right[0],right[1]),fn=hypotf(forward[0],forward[1]);
    if(rn<.001f && fn<.001f)return false;
    if(rn<.001f){right[0]=-forward[1]/fn;right[1]=forward[0]/fn;rn=1;}
    if(fn<.001f){forward[0]=right[1]/rn;forward[1]=-right[0]/rn;fn=1;}
    float lx=fmaxf(-1,fminf(1,x/32767.f)),ly=fmaxf(-1,fminf(1,y/32767.f));
    if(hypotf(lx,ly)<.18f)lx=ly=0;
    float direction[3]={lx*right[0]/rn+ly*forward[0]/fn,(float)up-(float)down,lx*right[1]/rn+ly*forward[1]/fn};
    float length=sqrtf(direction[0]*direction[0]+direction[1]*direction[1]+direction[2]*direction[2]);
    if(length>1)for(unsigned i=0;i<3;i++)direction[i]/=length;
    float result[3];for(unsigned i=0;i<3;i++)result[i]=direction[i]*speed*(boost?3:1)*(float)seconds;
    memcpy(out,result,sizeof result);return true;
}

static bool sceneflag_number(const char **p, unsigned max, unsigned *out) {
    while (**p == ' ' || **p == '\t') (*p)++;
    if (**p < '0' || **p > '9') return false;
    unsigned v = 0;
    for (; **p >= '0' && **p <= '9'; (*p)++) { v = v * 10 + (unsigned)(**p - '0'); if (v > max) return false; }
    *out = v; return true;
}
SstTestPlaceStep sst_dev_test_place_step(unsigned ticks, bool same_actor, const float target[2], const float read_back[2]) {
    if (!same_actor || !target || !read_back) return SST_TEST_PLACE_ABANDON;
    float dx = read_back[0] - target[0], dz = read_back[1] - target[1];
    if (isfinite(dx) && isfinite(dz) && fabsf(dx) <= SST_TEST_PLACE_TOLERANCE && fabsf(dz) <= SST_TEST_PLACE_TOLERANCE)
        return SST_TEST_PLACE_HELD;
    return ticks >= SST_TEST_PLACE_MAX_TICKS ? SST_TEST_PLACE_MISSED : SST_TEST_PLACE_REASSERT;
}
SstSceneflagParse sst_dev_parse_sceneflag(const char *line, unsigned *table, unsigned *bit, unsigned *value) {
    if (!getenv("LARECOMP_DEBUG_DATA")) return SST_SCENEFLAG_LOCKED;
    static const char name[] = "sceneflag";
    if (!line || strncmp(line, name, sizeof name - 1) || (line[sizeof name - 1] != ' ' && line[sizeof name - 1] != '\t'))
        return SST_SCENEFLAG_USAGE;
    const char *p = line + sizeof name - 1; unsigned n[3], count = 0;
    while (count < 3 && sceneflag_number(&p, 127, &n[count])) count++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p || count < 2) return SST_SCENEFLAG_USAGE;
    unsigned t = count == 3 ? n[0] : SST_SCENEFLAG_LIVE_TABLE, b = n[count - 2], v = n[count - 1];
    if ((count == 3 && t >= 26) || b > 127 || v > 1) return SST_SCENEFLAG_USAGE;
    *table = t; *bit = b; *value = v; return SST_SCENEFLAG_OK;
}
