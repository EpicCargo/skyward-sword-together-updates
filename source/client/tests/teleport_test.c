#include "../src/sst_teleport.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static SstScene area(const char *name,uint8_t room,uint8_t layer,uint8_t entrance) {
    SstScene s={.room=room,.layer=layer,.entrance=entrance};snprintf(s.stage,sizeof s.stage,"%s",name);return s;
}
static SstPlayer player(void) {
    SstPlayer p={.active=true,.id=2,.presence_generation=9,.has_pose=true,.pose_time_ms=1000,.udp_scene=77};
    p.scene=area("F001r",0,1,2);p.pose=(SstPose){.tick=3,.pos={10,20,-30},.rot={-10,2048,20},.health=24,.max_health=24,.anim_id=26,.anim_frame=4,.action=0};
    strcpy(p.team,"other-team");return p;
}
static SstTeleportDecision step(SstTeleport *s,SstPlayer *p,SstScene local,bool ready,uint32_t instance,uint64_t now) {
    return sst_teleport_step(s,p,5,&local,ready,instance,now);
}
static void same_area_without_recovery(void) {
    SstPlayer p=player();SstTeleport s={0};assert(sst_teleport_begin(&s,&p,5,1000));
    SstScene here=p.scene;here.entrance=99;SstTeleportDecision d=step(&s,&p,here,true,30,1050);
    assert(d.action==SST_TELEPORT_PLACE && d.nonce==s.nonce);
    assert(!memcmp(d.pose.pos,p.pose.pos,sizeof p.pose.pos) && !memcmp(d.pose.rot,p.pose.rot,sizeof p.pose.rot));
    assert(!s.loading && !d.scene.stage[0]); // no entrance reload or world snapshot
    assert(!sst_teleport_complete(&s,s.nonce+1));
    assert(sst_teleport_complete(&s,d.nonce));assert(!s.active && s.reason==SST_TELEPORT_REASON_DONE);
    assert(step(&s,&p,here,true,30,1060).action==SST_TELEPORT_IDLE);
    // Each placement decision follows the latest whole pose, not coordinates at begin.
    assert(sst_teleport_begin(&s,&p,5,1100));p.pose.pos[0]=70;p.pose.rot[1]=-2048;p.pose_time_ms=1110;
    d=step(&s,&p,here,true,30,1120);assert(d.action==SST_TELEPORT_PLACE && d.pose.pos[0]==70 && d.pose.rot[1]==-2048);
}
static void crossing_load_ack_and_fresh_arrival(void) {
    SstPlayer p=player();SstTeleport s={0};SstScene other=area("F000",0,0,0);
    p.has_pose=false;assert(sst_teleport_begin(&s,&p,5,1000));
    SstTeleportDecision d=step(&s,&p,other,false,30,1001);assert(d.action==SST_TELEPORT_WAIT);
    assert(!sst_teleport_load_accepted(&s,s.nonce,30));
    d=step(&s,&p,other,true,30,1002);assert(d.action==SST_TELEPORT_LOAD_AREA);
    assert(!memcmp(&d.scene,&p.scene,sizeof p.scene) && !s.loading);
    // A native load that declined stays retryable, rather than becoming a fake load.
    assert(step(&s,&p,other,true,30,1003).action==SST_TELEPORT_LOAD_AREA);
    assert(!sst_teleport_load_accepted(&s,s.nonce+1,30));assert(!sst_teleport_load_accepted(&s,s.nonce,0));
    assert(sst_teleport_load_accepted(&s,s.nonce,30));assert(!sst_teleport_load_accepted(&s,s.nonce,30));
    assert(step(&s,&p,other,true,30,1200).action==SST_TELEPORT_WAIT);
    // Global scene fields can change before the old local actor was replaced.
    assert(step(&s,&p,p.scene,true,30,1300).action==SST_TELEPORT_WAIT && !s.arrived);
    p.has_pose=true;p.pose_time_ms=1390;
    assert(step(&s,&p,p.scene,true,31,1400).action==SST_TELEPORT_WAIT && s.arrived);
    assert(step(&s,&p,p.scene,true,31,1410).reason==SST_TELEPORT_REASON_WAIT_POSE);
    p.pose_time_ms=1400;assert(step(&s,&p,p.scene,true,31,1411).action==SST_TELEPORT_WAIT);
    p.pose_time_ms=1412;p.pose.pos[2]=987;
    d=step(&s,&p,p.scene,true,31,1413);assert(d.action==SST_TELEPORT_PLACE && d.pose.pos[2]==987);
    assert(sst_teleport_complete(&s,d.nonce));
}
static void source_identity_and_timeouts(void) {
    SstPlayer p=player();SstTeleport s={0};SstScene here=p.scene;
    assert(sst_teleport_begin(&s,&p,5,1000));assert(sst_teleport_step(&s,&p,6,&here,true,1,1001).reason==SST_TELEPORT_REASON_CONNECTION);
    assert(sst_teleport_begin(&s,&p,5,1000));p.presence_generation++;assert(step(&s,&p,here,true,1,1001).reason==SST_TELEPORT_REASON_REJOINED);
    p=player();assert(sst_teleport_begin(&s,&p,5,1000));assert(sst_teleport_step(&s,NULL,5,&here,true,1,1001).reason==SST_TELEPORT_REASON_LEFT);
    p=player();assert(sst_teleport_begin(&s,&p,5,1000));p.active=false;assert(step(&s,&p,here,true,1,1001).reason==SST_TELEPORT_REASON_LEFT);
    p=player();assert(sst_teleport_begin(&s,&p,5,1000));p.id=3;assert(step(&s,&p,here,true,1,1001).reason==SST_TELEPORT_REASON_LEFT);
    p=player();assert(sst_teleport_begin(&s,&p,5,1000));p.scene.layer++;assert(step(&s,&p,here,true,1,1001).reason==SST_TELEPORT_REASON_TARGET_AREA);
    p=player();assert(sst_teleport_begin(&s,&p,5,1000));p.udp_scene++;assert(step(&s,&p,here,true,1,1001).reason==SST_TELEPORT_REASON_TARGET_INSTANCE);
    p=player();p.udp_scene=0;assert(sst_teleport_begin(&s,&p,5,1000));p.udp_scene=88;assert(step(&s,&p,here,true,1,1001).action==SST_TELEPORT_PLACE); // legacy/no epoch at capture
    p=player();assert(sst_teleport_begin(&s,&p,5,1000));assert(step(&s,&p,here,false,1,16001).reason==SST_TELEPORT_REASON_TIMEOUT);
    assert(sst_teleport_begin(&s,&p,5,1000));assert(step(&s,&p,here,true,1,999).reason==SST_TELEPORT_REASON_TIMEOUT);
    assert(sst_teleport_begin(&s,&p,5,1000));assert(step(&s,&p,here,false,1,1001).action==SST_TELEPORT_WAIT);assert(step(&s,&p,here,true,1,1000).reason==SST_TELEPORT_REASON_TIMEOUT);
}
static void invalid_and_busy_pose_guards(void) {
    SstPlayer p=player();SstTeleport s={0};SstScene here=p.scene;
    p.pose.health=0;assert(sst_teleport_begin(&s,&p,5,1000));assert(step(&s,&p,here,true,1,1001).reason==SST_TELEPORT_REASON_DEAD);
    p=player();p.pose.health=25;assert(sst_teleport_begin(&s,&p,5,1000));assert(step(&s,&p,here,true,1,1001).reason==SST_TELEPORT_REASON_INVALID);
    p=player();p.pose.max_health=81;assert(sst_teleport_begin(&s,&p,5,1000));assert(step(&s,&p,here,true,1,1001).reason==SST_TELEPORT_REASON_INVALID);
    const float bad[]={NAN,INFINITY,-INFINITY,1000001.f,-1000001.f};
    for(unsigned j=0;j<3;j++)for(unsigned i=0;i<sizeof bad/sizeof *bad;i++) {
        p=player();p.pose.pos[j]=bad[i];assert(sst_teleport_begin(&s,&p,5,1000));assert(step(&s,&p,here,true,1,1001).reason==SST_TELEPORT_REASON_INVALID);
    }
    p=player();p.pose.anim_frame=NAN;assert(sst_teleport_begin(&s,&p,5,1000));assert(step(&s,&p,here,true,1,1001).reason==SST_TELEPORT_REASON_INVALID);
    p=player();p.pose.equip_flags=0x80;assert(sst_teleport_begin(&s,&p,5,1000));assert(step(&s,&p,here,true,1,1001).reason==SST_TELEPORT_REASON_BOSS);
    p=player();p.pose.equip_flags=0x40;assert(sst_teleport_begin(&s,&p,5,1000));assert(step(&s,&p,here,true,1,1001).reason==SST_TELEPORT_REASON_WAIT_PLAYER);
    p.pose.equip_flags=0;p.pose.action=109;assert(step(&s,&p,here,true,1,1002).reason==SST_TELEPORT_REASON_WAIT_PLAYER);
    p.pose.action=3;assert(step(&s,&p,here,true,1,1003).action==SST_TELEPORT_PLACE);
    p=player();p.pose_time_ms=1002;assert(sst_teleport_begin(&s,&p,5,1000));assert(step(&s,&p,here,true,1,1001).reason==SST_TELEPORT_REASON_WAIT_POSE);
    p=player();assert(sst_teleport_begin(&s,&p,5,1000));assert(step(&s,&p,here,true,1,2000).action==SST_TELEPORT_PLACE);assert(step(&s,&p,here,true,1,2001).reason==SST_TELEPORT_REASON_WAIT_POSE);
    p.has_pose=false;assert(step(&s,&p,here,true,1,2002).action==SST_TELEPORT_WAIT);
}
static void local_reloads_wrong_layer_and_reset(void) {
    SstPlayer p=player();SstTeleport s={0};SstScene other=area("F009r",0,0,0);
    assert(sst_teleport_begin(&s,&p,5,1000));assert(step(&s,&p,other,true,30,1001).action==SST_TELEPORT_LOAD_AREA);assert(sst_teleport_load_accepted(&s,s.nonce,30));
    // The game chose another story layer: refuse after the settle time, not after 45 s.
    SstScene wrong=p.scene;wrong.layer++;assert(step(&s,&p,wrong,true,31,1400).action==SST_TELEPORT_WAIT);
    assert(!s.arrived);assert(step(&s,&p,wrong,true,31,1400+SST_TELEPORT_SETTLE_MS-1).action==SST_TELEPORT_WAIT);
    assert(step(&s,&p,wrong,true,31,1400+SST_TELEPORT_SETTLE_MS).reason==SST_TELEPORT_REASON_STORY_LAYER && !s.active);
    assert(sst_teleport_begin(&s,&p,5,50000));assert(step(&s,&p,other,true,30,50001).action==SST_TELEPORT_LOAD_AREA);assert(sst_teleport_load_accepted(&s,s.nonce,30));
    p.pose_time_ms=51000;assert(step(&s,&p,p.scene,true,31,51000).action==SST_TELEPORT_WAIT);
    p.pose_time_ms=51001;assert(step(&s,&p,p.scene,true,32,51002).reason==SST_TELEPORT_REASON_LOCAL_INSTANCE);
    uint32_t old=s.nonce;assert(sst_teleport_begin(&s,&p,5,52000));assert(s.nonce!=old);assert(!sst_teleport_complete(&s,old));
    sst_teleport_cancel(&s,SST_TELEPORT_REASON_CANCELLED);assert(!s.active);assert(step(&s,&p,p.scene,true,32,52001).action==SST_TELEPORT_IDLE);
    sst_teleport_reset(&s);assert(!s.active && !s.nonce);assert(!sst_teleport_complete(&s,0));
    assert(!sst_teleport_begin(NULL,&p,5,0));assert(!sst_teleport_begin(&s,NULL,5,0));
    p=player();memset(p.scene.stage,'x',sizeof p.scene.stage);assert(!sst_teleport_begin(&s,&p,5,0));
    p=player();strcpy(p.scene.stage,"../../bad");assert(!sst_teleport_begin(&s,&p,5,0));
    p=player();strcpy(p.scene.stage,"F000\n");assert(!sst_teleport_begin(&s,&p,5,0));
    assert(sst_teleport_step(NULL,&p,5,&other,true,1,0).action==SST_TELEPORT_IDLE);
    for(unsigned i=0;i<=SST_TELEPORT_REASON_LAST;i++)assert(sst_teleport_reason_text((SstTeleportReason)i)[0]);
}
static SstTeleportDecision lstep(SstTeleport *s,SstPlayer *p,SstTeleportLocal l,uint64_t now) {
    return sst_teleport_step_local(s,p,5,&l,now);
}
static SstTeleportLocal here_local(SstScene scene,uint32_t instance) {
    return (SstTeleportLocal){.scene=scene,.instance=instance,.ready=true,.known=true,.health=12};
}
static void boss_arena_is_per_player(void) {
    SstScene b=area("B100",0,1,0),spring=area("B100_1",0,1,0);
    assert(sst_teleport_boss_arena(&b) && !sst_teleport_boss_arena(&spring));
    SstScene b2=area("B201",0,0,2);assert(sst_teleport_boss_arena(&b2));
    SstPlayer p=player();assert(!sst_teleport_boss_arena(&p.scene));
    // Cross-area into a boss room is refused before any load, even before a boss flag is published.
    p.scene=b;p.has_pose=false;SstTeleport s={0};assert(sst_teleport_begin(&s,&p,5,1000));
    SstTeleportDecision d=lstep(&s,&p,here_local(area("F000",0,0,0),30),1001);
    assert(d.action==SST_TELEPORT_CANCEL && d.reason==SST_TELEPORT_REASON_BOSS_ARENA && !s.active);
    assert(strstr(sst_teleport_reason_text(d.reason),"boss"));
    // Already in the same arena layer (e.g. both at the door): position-only placement is fine.
    p=player();p.scene=b;assert(sst_teleport_begin(&s,&p,5,1000));
    assert(lstep(&s,&p,here_local(b,30),1001).action==SST_TELEPORT_PLACE);
    // A miniboss arena is an ordinary room: the published encounter bit refuses it.
    p=player();p.pose.equip_flags=0x80;assert(sst_teleport_begin(&s,&p,5,1000));
    assert(lstep(&s,&p,here_local(area("F000",0,0,0),30),1001).reason==SST_TELEPORT_REASON_BOSS);
}
static void teammate_cutscene_flight_or_menu(void) {
    // Cross-area: a teammate in a cutscene is not loaded toward; the wait ends in a clear busy notice.
    SstPlayer p=player();p.pose.equip_flags=0x40;SstTeleport s={0};SstScene far=area("F000",0,0,0);
    assert(sst_teleport_begin(&s,&p,5,1000));
    SstTeleportDecision d=lstep(&s,&p,here_local(far,30),1001);
    assert(d.action==SST_TELEPORT_WAIT && d.reason==SST_TELEPORT_REASON_WAIT_PLAYER && !s.loading);
    p.pose_time_ms=16000;d=lstep(&s,&p,here_local(far,30),16001);
    assert(d.action==SST_TELEPORT_CANCEL && d.reason==SST_TELEPORT_REASON_PLAYER_BUSY);
    // Sky: a teammate on the loftwing (non-ground action) is not loaded toward either.
    p=player();strcpy(p.scene.stage,"F020");p.pose.action=40;assert(sst_teleport_begin(&s,&p,5,1000));
    assert(lstep(&s,&p,here_local(far,30),1001).reason==SST_TELEPORT_REASON_WAIT_PLAYER);
    p.pose.action=0;p.pose_time_ms=1500;d=lstep(&s,&p,here_local(far,30),1501);
    assert(d.action==SST_TELEPORT_LOAD_AREA && !strcmp(d.scene.stage,"F020"));
    // Same area: the cutscene ends, then placement happens.
    p=player();p.pose.equip_flags=0x40;assert(sst_teleport_begin(&s,&p,5,1000));
    assert(lstep(&s,&p,here_local(p.scene,30),1001).reason==SST_TELEPORT_REASON_WAIT_PLAYER);
    p.pose.equip_flags=0;assert(lstep(&s,&p,here_local(p.scene,30),1002).action==SST_TELEPORT_PLACE);
}
static void teammate_loading_or_moved(void) {
    // A teammate's SCENE bumps presence AND changes area: the notice must say they moved.
    SstPlayer p=player();SstTeleport s={0};SstScene far=area("F000",0,0,0);
    assert(sst_teleport_begin(&s,&p,5,1000));
    p.presence_generation++;p.scene=area("F001r",1,1,0);p.has_pose=false;p.udp_scene=0;
    assert(lstep(&s,&p,here_local(far,30),1001).reason==SST_TELEPORT_REASON_TARGET_AREA);
    // Moved while the local load was running: cancelled before a stale placement.
    p=player();assert(sst_teleport_begin(&s,&p,5,1000));
    assert(lstep(&s,&p,here_local(far,30),1001).action==SST_TELEPORT_LOAD_AREA);assert(sst_teleport_load_accepted(&s,s.nonce,30));
    p.scene.room=3;assert(lstep(&s,&p,here_local(p.scene,31),1500).reason==SST_TELEPORT_REASON_TARGET_AREA);
    // Same-area reload (mid-load teammate): new presence, same area.
    p=player();assert(sst_teleport_begin(&s,&p,5,1000));p.presence_generation++;
    assert(lstep(&s,&p,here_local(p.scene,30),1001).reason==SST_TELEPORT_REASON_REJOINED);
    // Teammate pose went stale (they are loading): wait, never place at an old pose.
    p=player();assert(sst_teleport_begin(&s,&p,5,1000));
    assert(lstep(&s,&p,here_local(p.scene,30),2500).reason==SST_TELEPORT_REASON_WAIT_POSE);
}
static void local_dead_carry_boss_busy(void) {
    SstPlayer p=player();SstTeleport s={0};SstTeleportLocal l=here_local(p.scene,30);
    l.health=0;assert(sst_teleport_begin(&s,&p,5,1000));
    SstTeleportDecision d=lstep(&s,&p,l,1001);assert(d.action==SST_TELEPORT_CANCEL && d.reason==SST_TELEPORT_REASON_LOCAL_DEAD);
    l=here_local(p.scene,30);l.equip_flags=SST_POSE_CONTEXT_SMALL_CARRY;assert(sst_teleport_begin(&s,&p,5,1000));
    assert(lstep(&s,&p,l,1001).reason==SST_TELEPORT_REASON_LOCAL_CARRY);
    l.equip_flags=SST_POSE_CONTEXT_UNSUPPORTED;assert(sst_teleport_begin(&s,&p,5,1000)); // barrel / big pot
    assert(lstep(&s,&p,l,1001).reason==SST_TELEPORT_REASON_LOCAL_CARRY);
    l.equip_flags=SST_POSE_CONTEXT_SMALL_CARRY;l.scene=area("F000",0,0,0);assert(sst_teleport_begin(&s,&p,5,1000));
    assert(lstep(&s,&p,l,1001).reason==SST_TELEPORT_REASON_LOCAL_CARRY && !s.loading); // no load with a pot in hand
    l=here_local(area("F000",0,0,0),30);l.equip_flags=0x80;assert(sst_teleport_begin(&s,&p,5,1000));
    assert(lstep(&s,&p,l,1001).reason==SST_TELEPORT_REASON_LOCAL_BOSS);
    // Sword/motion bits alone are not a carry.
    l=here_local(p.scene,30);l.equip_flags=0x23;assert(sst_teleport_begin(&s,&p,5,1000));
    assert(lstep(&s,&p,l,1001).action==SST_TELEPORT_PLACE);
    // Unreadable local facts only wait; a long local wait names the local cause.
    l=(SstTeleportLocal){.scene=p.scene,.instance=30};assert(sst_teleport_begin(&s,&p,5,1000));
    assert(lstep(&s,&p,l,1001).reason==SST_TELEPORT_REASON_WAIT_LOCAL);
    assert(lstep(&s,&p,l,16001).reason==SST_TELEPORT_REASON_LOCAL_BUSY);
    assert(sst_teleport_step_local(&s,&p,5,NULL,16002).action==SST_TELEPORT_IDLE);
    assert(sst_teleport_begin(&s,&p,5,1000));assert(sst_teleport_step_local(&s,&p,5,NULL,1001).reason==SST_TELEPORT_REASON_WAIT_LOCAL);
}
static void locked_area_or_layer_after_load(void) {
    // The game loads another area (e.g. a dungeon not open in this save): refuse quickly.
    SstPlayer p=player();SstTeleport s={0};SstScene far=area("F000",0,0,0),other=area("F001r",2,0,0);
    assert(sst_teleport_begin(&s,&p,5,1000));
    assert(lstep(&s,&p,here_local(far,30),1001).action==SST_TELEPORT_LOAD_AREA);assert(sst_teleport_load_accepted(&s,s.nonce,30));
    // Old actor still alive in the old area: plain wait, no refusal.
    assert(lstep(&s,&p,here_local(far,30),1200).reason==SST_TELEPORT_REASON_WAIT_LOAD);
    assert(lstep(&s,&p,here_local(far,30),5000).action==SST_TELEPORT_WAIT);
    // A brief mismatch that settles into the target is not refused.
    assert(lstep(&s,&p,here_local(other,31),6000).action==SST_TELEPORT_WAIT);
    assert(lstep(&s,&p,here_local(p.scene,31),6100).action==SST_TELEPORT_WAIT && s.arrived);
    s=(SstTeleport){0};assert(sst_teleport_begin(&s,&p,5,1000));
    assert(lstep(&s,&p,here_local(far,30),1001).action==SST_TELEPORT_LOAD_AREA);assert(sst_teleport_load_accepted(&s,s.nonce,30));
    assert(lstep(&s,&p,here_local(other,31),6000).action==SST_TELEPORT_WAIT);
    SstTeleportDecision d=lstep(&s,&p,here_local(other,31),6000+SST_TELEPORT_SETTLE_MS);
    assert(d.action==SST_TELEPORT_CANCEL && d.reason==SST_TELEPORT_REASON_LOAD_ELSEWHERE);
    // Not ready (loading screen) never counts toward the settle time.
    s=(SstTeleport){0};assert(sst_teleport_begin(&s,&p,5,1000));
    assert(lstep(&s,&p,here_local(far,30),1001).action==SST_TELEPORT_LOAD_AREA);assert(sst_teleport_load_accepted(&s,s.nonce,30));
    SstTeleportLocal busy=here_local(other,31);busy.ready=false;
    assert(lstep(&s,&p,busy,6000).reason==SST_TELEPORT_REASON_WAIT_LOCAL);
    assert(lstep(&s,&p,busy,9000).reason==SST_TELEPORT_REASON_WAIT_LOCAL);
    assert(lstep(&s,&p,here_local(other,31),9001).action==SST_TELEPORT_WAIT);
}
static void boundaries_and_refusals(void) {
    SstPlayer p=player();SstTeleport s={0};SstScene other=area("F000",0,0,0);
    // Nonce wraps to 1, never 0 (0 would match a zeroed decision).
    s.nonce=UINT32_MAX;assert(sst_teleport_begin(&s,&p,5,1000) && s.nonce==1);
    // Peer slot that is inactive or has no ID is refused with a reason.
    p.active=false;assert(!sst_teleport_begin(&s,&p,5,0) && !s.active);
    assert(s.reason==SST_TELEPORT_REASON_INVALID && s.last_action==SST_TELEPORT_CANCEL);
    p=player();p.id=0;assert(!sst_teleport_begin(&s,&p,5,0) && s.reason==SST_TELEPORT_REASON_INVALID);
    // Stage names: 1..7 of [A-Za-z0-9_]. Eight characters or empty is refused.
    p=player();strcpy(p.scene.stage,"F_0123r");assert(sst_teleport_begin(&s,&p,5,0));
    p=player();strcpy(p.scene.stage,"F_01234r");assert(!sst_teleport_begin(&s,&p,5,0));
    p=player();p.scene.stage[0]=0;assert(!sst_teleport_begin(&s,&p,5,0));
    // A local scene that is not a valid stage only waits, it never loads.
    p=player();SstScene junk=area("bad name",0,0,0);assert(sst_teleport_begin(&s,&p,5,1000));
    assert(step(&s,&p,junk,true,30,1001).reason==SST_TELEPORT_REASON_WAIT_LOCAL);
    assert(sst_teleport_step(&s,&p,5,NULL,true,30,1002).reason==SST_TELEPORT_REASON_WAIT_LOCAL);
    // Clock stepping back between two steps (but not before begin) cancels.
    assert(sst_teleport_begin(&s,&p,5,1000));assert(step(&s,&p,other,false,30,1100).action==SST_TELEPORT_WAIT);
    assert(step(&s,&p,other,false,30,1050).reason==SST_TELEPORT_REASON_TIMEOUT && !s.active);
    // After the load is accepted the 45 s load budget applies, not the 15 s wait budget.
    assert(sst_teleport_begin(&s,&p,5,1000));assert(step(&s,&p,other,true,30,1001).action==SST_TELEPORT_LOAD_AREA);
    assert(sst_teleport_load_accepted(&s,s.nonce,30) && s.load_started_ms==1001);
    assert(step(&s,&p,other,true,30,1001+SST_TELEPORT_WAIT_TIMEOUT_MS+1).reason==SST_TELEPORT_REASON_WAIT_LOAD);
    assert(step(&s,&p,other,true,30,1001+SST_TELEPORT_LOAD_TIMEOUT_MS).reason==SST_TELEPORT_REASON_WAIT_LOAD);
    assert(step(&s,&p,other,true,30,1002+SST_TELEPORT_LOAD_TIMEOUT_MS).reason==SST_TELEPORT_REASON_TIMEOUT);
    // Arrived, then the local player leaves the target area before placement: cancel.
    assert(sst_teleport_begin(&s,&p,5,1000));assert(step(&s,&p,other,true,30,1001).action==SST_TELEPORT_LOAD_AREA);
    assert(sst_teleport_load_accepted(&s,s.nonce,30));
    assert(step(&s,&p,p.scene,true,31,1100).reason==SST_TELEPORT_REASON_WAIT_POSE && s.arrived);
    assert(step(&s,&p,other,true,31,1101).reason==SST_TELEPORT_REASON_LOCAL_INSTANCE && !s.active);
    // Completion and load acceptance need a live session in the right phase.
    assert(!sst_teleport_load_accepted(NULL,1,1) && !sst_teleport_complete(NULL,1));
    assert(sst_teleport_begin(&s,&p,5,1000));assert(!sst_teleport_complete(&s,s.nonce)); // not PLACE yet
    sst_teleport_cancel(&s,SST_TELEPORT_REASON_NONE);assert(!s.active && s.reason==SST_TELEPORT_REASON_CANCELLED);
    sst_teleport_cancel(NULL,SST_TELEPORT_REASON_LEFT);
    assert(!strcmp(sst_teleport_reason_text((SstTeleportReason)999),"Teleport unavailable"));
}
int main(void) {
    same_area_without_recovery();crossing_load_ack_and_fresh_arrival();source_identity_and_timeouts();
    invalid_and_busy_pose_guards();local_reloads_wrong_layer_and_reset();boundaries_and_refusals();
    boss_arena_is_per_player();teammate_cutscene_flight_or_menu();teammate_loading_or_moved();
    local_dead_carry_boss_busy();locked_area_or_layer_after_load();
    puts("peer teleport policy PASS: exact fresh pose, acknowledged load, new actor/arrival sample, cancellation guards; no state/progress requests");
    return 0;
}
