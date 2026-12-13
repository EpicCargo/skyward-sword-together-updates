// No sockets/game/memory access. Link src/sst_remote.c + src/sst_pose_buffer.c.
// Exercise real interpolation and immutable carrier placement, not sampler counts.
#include "../src/sst_remote.h"
#include "../src/sst_props.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static uint64_t now_ms=1000;
static uint32_t generation=7;
static SstStatus status=SST_ONLINE;
static SstPlayer player;
static SstScene scene={.stage="F001r",.room=1,.layer=1,.entrance=3};
uint64_t sst_now_ms(void) { return now_ms; }
uint32_t sst_net_generation(void) { return generation; }
SstStatus sst_net_status(char *why,int size) { (void)why;(void)size;return status; }
int sst_net_players(SstPlayer *out,int capacity) {
    if(capacity<=0 || !player.active)return 0;
    out[0]=player;return 1;
}
bool sst_animation_clip(uint16_t clip,float *length,bool *loop) {
    (void)clip;if(length)*length=0;if(loop)*loop=false;return false;
}
static void observation(float x) {
    player.pose.tick++;
    player.pose.pos[0]=x;
    player.pose_time_ms=now_ms;
}
static void start(void) {
    player=(SstPlayer){.active=true,.id=2,.presence_generation=11,.has_pose=true,
        .scene=scene,.pose={.health=24,.max_health=24,.anim_id=26}};
    strcpy(player.name,"Carrier");
    observation(0);
    sst_remote_reset();
}
// Independent one-axis placement expectation for a carried object's fixed
// offset. The production bridge additionally applies yaw/matrix rotation.
static float carrier_position(const SstProp *prop,bool *aligned) {
    SstPose displayed;
    *aligned=sst_remote_displayed(&prop->scene,prop->from,prop->presence_generation,&displayed);
    return *aligned ? displayed.pos[0]+prop->pos[0]-prop->origin[0] : prop->pos[0];
}
static SstProp carried(void) {
    SstProp p={.scene=scene,.from=2,.presence_generation=player.presence_generation,.phase=SST_PROP_CARRY};
    p.origin[0]=player.pose.pos[0];p.pos[0]=p.origin[0]+12;
    return p;
}
static SstRemote one(void) {
    SstRemote out[SST_MAX_PLAYERS];
    assert(sst_remote_network_sample(&scene,out,SST_MAX_PLAYERS)==1);
    return out[0];
}
static void legacy_capture_free_interval(void) {
    start();
    for(unsigned i=0;i<80;i++) {
        now_ms+=34;observation((float)i*5);
        (void)one(); // old renderer/labels supplied the only refresh
    }
    bool aligned;SstProp p=carried();float warm=carrier_position(&p,&aligned);
    assert(aligned && p.pos[0]-warm>3 && p.pos[0]-warm<80);
    // Healthy new source observations alone do not refresh the display snapshot.
    now_ms+=300;observation(player.pose.pos[0]+45);p=carried();
    assert(carrier_position(&p,&aligned)==p.pos[0] && !aligned);
}
static void frame_driven_carrier(void) {
    start();
    for(uint64_t frame=0;frame<80;frame++) {
        now_ms+=34;observation((float)frame*5);
        sst_remote_frame(&scene,frame); // no body/label sampling at all
    }
    bool aligned;SstProp p=carried();float placed=carrier_position(&p,&aligned);
    SstRemote root=one();
    assert(aligned && fabsf(placed-(root.pose.pos[0]+12))<.001f);
    assert(p.pos[0]-placed>3 && p.pos[0]-placed<80);
    printf("carrier raw %.3f, interpolated %.3f, offset %.3f\n",p.pos[0],placed,placed-root.pose.pos[0]);
    // Further command lists, body draws and labels in this present all use the
    // same root, even when newer data/time arrives between their callbacks.
    now_ms+=5;observation(player.pose.pos[0]+5);
    sst_remote_frame(&scene,79);
    SstRemote duplicate=one();
    assert(duplicate.pose.pos[0]==root.pose.pos[0]);
    p=carried();assert(fabsf(carrier_position(&p,&aligned)-placed)<.001f && aligned);
    sst_remote_frame(&scene,80);
    assert(one().pose.pos[0]>root.pose.pos[0]);
    SstRemote out[SST_MAX_PLAYERS];
    assert(!sst_remote_network_sample(&scene,NULL,1));
    assert(!sst_remote_network_sample(&scene,out,0));
    assert(!sst_remote_network_sample(&scene,out,-1));
    assert(sst_remote_network_sample(&scene,out,1000000)==1);
    assert(!sst_remote_network_sample(NULL,out,1));
    // Serving a cached frame cannot extend its immutable display timestamp.
    now_ms+=251;
    sst_remote_frame(&scene,80); // repeated command list cannot refresh expiry
    assert(!sst_remote_network_sample(&scene,out,1));
    (void)carrier_position(&p,&aligned);assert(!aligned);
    // Nor can refreshing every render frame keep an expired SOURCE alive.
    now_ms+=1001;sst_remote_frame(&scene,81);
    assert(!sst_remote_network_sample(&scene,out,1));
    (void)carrier_position(&p,&aligned);assert(!aligned);
}
static void identities_and_resets(void) {
    start();uint64_t frame=200;sst_remote_frame(&scene,frame++);
    SstRemote out[SST_MAX_PLAYERS];SstPose pose;
    uint32_t old_presence=player.presence_generation;
    player.presence_generation++;player.pose.tick=0;observation(900);
    now_ms++;player.pose_time_ms=now_ms;sst_remote_frame(&scene,frame++);
    assert(one().pose.pos[0]==900);
    assert(!sst_remote_displayed(&scene,2,old_presence,&pose));
    assert(sst_remote_displayed(&scene,2,player.presence_generation,&pose));
    generation++;
    assert(!sst_remote_network_sample(&scene,out,1));
    assert(!sst_remote_displayed(&scene,2,player.presence_generation,&pose));
    sst_remote_frame(&scene,frame++);assert(one().pose.pos[0]==900);
    SstScene wrong=scene;wrong.room++;
    assert(!sst_remote_network_sample(&wrong,out,1));
    sst_remote_frame(&wrong,frame++);assert(!sst_remote_network_sample(&wrong,out,1));
    wrong=scene;wrong.layer++;sst_remote_frame(&wrong,frame++);
    assert(!sst_remote_network_sample(&wrong,out,1));
    sst_remote_frame(&scene,frame++);assert(one().pose.pos[0]==900);
    // Entrance is a frame-cache identity even though remote-area matching
    // intentionally groups entrances of the same stage/room/layer.
    wrong=scene;wrong.entrance++;
    assert(!sst_remote_network_sample(&wrong,out,1));
    sst_remote_frame(&wrong,frame++);assert(sst_remote_network_sample(&wrong,out,1)==1);
    assert(!sst_remote_network_sample(&scene,out,1));
    sst_remote_frame(NULL,frame++);
    assert(!sst_remote_network_sample(&wrong,out,1)); // no legacy resurrection
    sst_remote_frame(&scene,frame++);assert(one().pose.pos[0]==900);
    status=SST_OFFLINE;sst_remote_frame(&scene,frame++);
    assert(!sst_remote_network_sample(&scene,out,1));
    assert(!sst_remote_displayed(&scene,2,player.presence_generation,&pose));
    status=SST_ONLINE;sst_remote_frame(&scene,frame++);(void)one();
    // Renderer counter restart discards prior interpolation history.
    now_ms++;observation(950);sst_remote_frame(&scene,1);
    assert(one().pose.pos[0]==950);
    now_ms--;sst_remote_frame(&scene,2); // backwards clock; current source is future
    assert(!sst_remote_network_sample(&scene,out,1));
    observation(960);sst_remote_frame(&scene,3);assert(one().pose.pos[0]==960);
    sst_remote_reset();
    assert(!sst_remote_network_sample(&scene,out,1));
    assert(!sst_remote_displayed(&scene,2,player.presence_generation,&pose));
}
static void actual_carry_receipts(void) {
    start();uint64_t frame=600;
    player.pose.equip_flags=SST_POSE_CONTEXT_SMALL_CARRY;
    player.pose.anim_id=20;player.pose.action=3;player.pose.anim_frame=10;
    sst_remote_frame(&scene,frame++);
    SstRemote source=one();SstPose shown,out;
    assert(source.presence_generation==player.presence_generation);
    assert(!sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
    // Mere sampling/preparation cannot authorize a native carried object.
    sst_remote_carry_drawn(&scene,&source,NULL);
    assert(!sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
    shown=source.pose;shown.anim_id=26;shown.action=67;shown.anim_frame=6;
    sst_remote_carry_drawn(&scene,&source,&shown);
    assert(sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
    assert(out.anim_id==26 && out.action==67 && out.anim_frame==6 && out.pos[0]==source.pose.pos[0]);
    // Neutral fallback and a missing body revoke the previous carry immediately.
    shown.equip_flags=0;sst_remote_carry_drawn(&scene,&source,&shown);
    assert(!sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
    shown=source.pose;sst_remote_carry_drawn(&scene,&source,&shown);
    sst_remote_carry_drawn(&scene,&source,NULL);
    assert(!sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
    // A changed root cannot masquerade as the rendered source snapshot.
    shown.pos[0]++;sst_remote_carry_drawn(&scene,&source,&shown);
    assert(!sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
    shown=source.pose;sst_remote_carry_drawn(&scene,&source,&shown);
    SstRemote stale=source;stale.pose.tick--;
    sst_remote_carry_drawn(&scene,&stale,NULL);
    assert(sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
    // Fresh network data cannot refresh a body which stopped drawing.
    now_ms+=251;observation(100);sst_remote_frame(&scene,frame++);source=one();
    assert(!sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
    shown=source.pose;sst_remote_carry_drawn(&scene,&source,&shown);
    assert(sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
    SstRemote old=source;
    player.presence_generation++;now_ms++;observation(100);sst_remote_frame(&scene,frame++);
    source=one();sst_remote_carry_drawn(&scene,&old,&old.pose);
    assert(!sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
    sst_remote_carry_drawn(&scene,&source,&source.pose);
    assert(sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
    generation++;
    assert(!sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
    sst_remote_frame(&scene,frame++);source=one();sst_remote_carry_drawn(&scene,&source,&source.pose);
    SstScene entrance=scene;entrance.entrance++;
    sst_remote_frame(&entrance,frame++);
    assert(!sst_remote_carry_displayed(&entrance,source.id,source.presence_generation,&out));
    sst_remote_carry_drawn(&scene,&source,&source.pose); // old local incarnation
    assert(!sst_remote_carry_displayed(&entrance,source.id,source.presence_generation,&out));
    sst_remote_frame(&scene,frame++);source=one();
    shown=source.pose;shown.equip_flags|=SST_POSE_CONTEXT_UNSUPPORTED;
    sst_remote_carry_drawn(&scene,&source,&shown);
    assert(!sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
    sst_remote_carry_drawn(&scene,&source,&source.pose);
    assert(sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
    // Big pots and barrels report the unsupported context: still displayed when source and drawn agree.
    player.pose.equip_flags=SST_POSE_CONTEXT_UNSUPPORTED;now_ms++;observation(100);
    sst_remote_frame(&scene,frame++);source=one();
    sst_remote_carry_drawn(&scene,&source,&source.pose);
    assert(sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
    player.pose.equip_flags=SST_POSE_CONTEXT_SMALL_CARRY;
    now_ms+=1001;sst_remote_frame(&scene,frame++);
    assert(!sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
    status=SST_OFFLINE;
    assert(!sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
}
static void latest_source_revokes_delayed_carry(void) {
    for(unsigned invalid=0;invalid<3;invalid++) {
        status=SST_ONLINE;start();uint64_t frame=900+invalid*10;
        player.pose.equip_flags=SST_POSE_CONTEXT_SMALL_CARRY;player.pose.action=67;
        sst_remote_frame(&scene,frame++);SstRemote source=one();SstPose out;
        sst_remote_carry_drawn(&scene,&source,&source.pose);
        assert(sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
        now_ms+=34;
        if(invalid==0)player.pose.equip_flags=0;
        if(invalid==1)player.pose.equip_flags|=0x40;
        if(invalid==2)player.pose.health=0;
        observation(10);sst_remote_frame(&scene,frame++);source=one();
        // The delayed body still carries; the NEW authenticated source does not.
        assert(source.pose.health && (source.pose.equip_flags&SST_POSE_IDENTITY_MASK)==SST_POSE_CONTEXT_SMALL_CARRY);
        assert(!sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
        sst_remote_carry_drawn(&scene,&source,&source.pose);
        assert(!sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
    }
}
// Void-out: same scene and presence, no SCENE/PLACE, carry ends and the root lands >400 units away.
// The native held pointer clears, so the newest source revokes the carry at once and the playout
// snaps instead of sliding the carrier (or its released object) across the room.
static void void_out_revokes_carry_and_snaps(void) {
    status=SST_ONLINE;start();uint64_t frame=1200;SstPose out;
    player.pose.equip_flags=SST_POSE_CONTEXT_UNSUPPORTED; // big pot/barrel context
    for(unsigned i=0;i<12;i++){now_ms+=34;observation(0);sst_remote_frame(&scene,frame++);}
    SstRemote source=one();sst_remote_carry_drawn(&scene,&source,&source.pose);
    assert(sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
    player.pose.equip_flags=0;
    bool landed=false;
    for(unsigned i=0;i<30;i++) {
        now_ms+=34;observation(1000);sst_remote_frame(&scene,frame++);source=one();
        assert(!sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
        sst_remote_carry_drawn(&scene,&source,&source.pose);
        assert(!sst_remote_carry_displayed(&scene,source.id,source.presence_generation,&out));
        float x=source.pose.pos[0];
        assert(x==0 || x==1000); // never an interpolated slide between the two
        if(x==1000)landed=true;
        if(landed)assert(x==1000);
    }
    assert(landed);
}
// Local render stall (loading hitch, minimised window, a menu that stops presenting): the render
// thread calls nothing while the teammate keeps walking. No label/body may use the old snapshot,
// and on resume the avatar must appear at the fresh position, never slide or extrapolate from a
// minute-old history. A sub-second stall keeps interpolating between real samples only.
static void long_local_stall_resumes_fresh(void) {
    status=SST_ONLINE;start();uint64_t frame=2000;SstRemote out[SST_MAX_PLAYERS];
    for(unsigned i=0;i<40;i++){now_ms+=34;observation((float)i*5);sst_remote_frame(&scene,frame++);(void)one();}
    float before=one().pose.pos[0];assert(before<=195);
    // 60 s with no presented frame; the peer walked about 1800 ticks away.
    for(unsigned i=0;i<1800;i++){now_ms+=33;observation(20000.f+(float)i);}
    assert(!sst_remote_network_sample(&scene,out,SST_MAX_PLAYERS)); // stale snapshot never shown
    SstPose held;assert(!sst_remote_displayed(&scene,2,player.presence_generation,&held));
    float newest=player.pose.pos[0];
    sst_remote_frame(&scene,frame++);
    assert(one().pose.pos[0]==newest); // fresh history: exactly the newest sample, no slide
    float last=newest;
    for(unsigned i=1;i<=30;i++) {
        now_ms+=34;observation(newest+(float)i*5);sst_remote_frame(&scene,frame++);
        float x=one().pose.pos[0];
        assert(x>=last && x>=newest && x<=player.pose.pos[0]+10.f); // monotonic, bounded extrapolation
        last=x;
    }
    // 900 ms stall (under the 1 s history horizon) with real movement: the playout continues
    // between the two real samples and never overshoots the newest.
    float a=last;uint32_t tick0=player.pose.tick;
    for(unsigned i=1;i<=27;i++){now_ms+=33;observation(a+(float)i*10);}
    float b=player.pose.pos[0];assert(player.pose.tick==tick0+27);
    last=a-100;
    for(unsigned i=0;i<30;i++) {
        sst_remote_frame(&scene,frame++);float x=one().pose.pos[0];
        assert(x>=a-50 && x<=b+20 && x>=last);last=x;
        now_ms+=34;observation(b);
    }
    assert(last>=b-1);
}
// Opt-in event hiding, before any frame lifecycle: labels-only legacy sampling keeps the
// display snapshot (guest-thread consumers) warm while the renderer gets no peers.
static void legacy_event_hide(void) {
    start();SstRemote out[SST_MAX_PLAYERS];SstPose pose;
    now_ms+=34;observation(10);assert(sst_remote_network_sample(&scene,out,SST_MAX_PLAYERS)==1);
    sst_remote_set_event_hide(true);
    now_ms+=34;observation(20);
    assert(sst_remote_network_sample(&scene,out,SST_MAX_PLAYERS)==0);
    assert(sst_remote_displayed(&scene,2,player.presence_generation,&pose));
    sst_remote_set_event_hide(false);
    now_ms+=34;observation(30);assert(sst_remote_network_sample(&scene,out,SST_MAX_PLAYERS)==1);
}
// Frame lifecycle: snap-hide during the local event, back on the first frame after it ends, and a
// stale report (no tick after a scene load, crash of the hook, disconnect) never keeps peers hidden.
static void event_hide(void) {
    start();uint64_t frame=900;SstRemote out[SST_MAX_PLAYERS];SstPose pose;
    for(int i=0;i<10;i++){now_ms+=34;observation((float)i*5);sst_remote_frame(&scene,frame++);}
    assert(!sst_remote_event_hidden());
    float before=one().pose.pos[0];
    // Event begins: the game tick reports hide every tick while it lasts.
    sst_remote_set_event_hide(true);assert(sst_remote_event_hidden());
    for(int i=10;i<40;i++) {
        now_ms+=34;observation((float)i*5);sst_remote_set_event_hide(true);sst_remote_frame(&scene,frame++);
        assert(sst_remote_network_sample(&scene,out,SST_MAX_PLAYERS)==0);
        // Guest-thread snapshot keeps running (prop/pickup logic does not see a departure).
        assert(sst_remote_displayed(&scene,2,player.presence_generation,&pose));
    }
    // Event ends: visible on the very next sample, already interpolated forward (no stale pop).
    sst_remote_set_event_hide(false);
    SstRemote back=one();assert(back.pose.pos[0]>before+100);
    // Stale report: the tick stopped updating mid-event (loading screen); shown again after the TTL.
    sst_remote_set_event_hide(true);
    now_ms+=SST_REMOTE_EVENT_HIDE_MS;observation(300);sst_remote_frame(&scene,frame++);
    assert(sst_remote_network_sample(&scene,out,SST_MAX_PLAYERS)==0);
    now_ms+=1;observation(305);sst_remote_frame(&scene,frame++);
    assert(!sst_remote_event_hidden() && sst_remote_network_sample(&scene,out,SST_MAX_PLAYERS)==1);
    // A backwards clock never counts as a fresh hide.
    sst_remote_set_event_hide(true);now_ms-=10;assert(!sst_remote_event_hidden());now_ms+=10;
    // Scene change mid-event, then the event ends in the new room: peers there show at once.
    SstScene next=scene;next.room++;
    sst_remote_set_event_hide(true);player.scene=next;now_ms+=34;observation(400);
    sst_remote_frame(&next,frame++);assert(sst_remote_network_sample(&next,out,SST_MAX_PLAYERS)==0);
    sst_remote_set_event_hide(false);now_ms+=34;observation(410);sst_remote_frame(&next,frame++);
    assert(sst_remote_network_sample(&next,out,SST_MAX_PLAYERS)==1);
    player.scene=scene;
    // Disconnect mid-event, reconnect after it: nothing hidden or resurrected from the old link.
    sst_remote_set_event_hide(true);status=SST_OFFLINE;sst_remote_frame(&scene,frame++);
    assert(sst_remote_network_sample(&scene,out,SST_MAX_PLAYERS)==0);
    status=SST_ONLINE;generation++;sst_remote_set_event_hide(false);
    now_ms+=34;observation(500);sst_remote_frame(&scene,frame++);
    assert(one().pose.pos[0]==500);
    sst_remote_reset();
}
// Name tags follow the body actually drawn (sst_overlay.c): a peer that keeps sending poses but whose
// body the renderer cannot draw (stale skeleton, no replay clip) must lose its tag after the grace.
static void body_receipts_gate_tags(void) {
    status=SST_ONLINE;start();uint64_t frame=3000;
    sst_remote_frame(&scene,frame++);SstRemote source=one();
    // Sampled pose alone: no body, so no tag.
    assert(!sst_remote_body_shown(&scene,source.id,source.presence_generation));
    sst_remote_body_drawn(&scene,&source);
    assert(sst_remote_body_shown(&scene,source.id,source.presence_generation));
    assert(!sst_remote_body_shown(&scene,source.id,source.presence_generation+1));
    assert(!sst_remote_body_shown(&scene,source.id+1,source.presence_generation));
    // Poses keep coming, the body stops drawing: tag held for the grace only (no flicker), then gone.
    for(unsigned t=16;t<=SST_REMOTE_TAG_GRACE_MS;t+=16) {
        now_ms+=16;observation((float)t);sst_remote_frame(&scene,frame++);(void)one();
        assert(sst_remote_body_shown(&scene,source.id,source.presence_generation));
    }
    now_ms+=16;observation(300);sst_remote_frame(&scene,frame++);source=one();
    assert(!sst_remote_body_shown(&scene,source.id,source.presence_generation));
    // A late callback with an older frame's source snapshot cannot authorise this frame.
    SstRemote late=source;late.pose.tick--;
    sst_remote_body_drawn(&scene,&late);
    assert(!sst_remote_body_shown(&scene,source.id,source.presence_generation));
    // Intermittent draws (a clip on some frames only) keep the tag steady.
    for(unsigned i=0;i<20;i++) {
        now_ms+=16;observation(300.f+(float)i);sst_remote_frame(&scene,frame++);source=one();
        if(i%4==0)sst_remote_body_drawn(&scene,&source);
        assert(sst_remote_body_shown(&scene,source.id,source.presence_generation));
    }
    // A new presence (respawn) starts without a body: the old receipt does not carry over.
    sst_remote_body_drawn(&scene,&source);SstRemote old=source;
    player.presence_generation++;now_ms++;observation(500);sst_remote_frame(&scene,frame++);source=one();
    assert(!sst_remote_body_shown(&scene,source.id,source.presence_generation));
    sst_remote_body_drawn(&scene,&old);
    assert(!sst_remote_body_shown(&scene,source.id,source.presence_generation));
    sst_remote_body_drawn(&scene,&source);
    assert(sst_remote_body_shown(&scene,source.id,source.presence_generation));
    // Scene/entrance, link generation, offline and reset all revoke it.
    SstScene entrance=scene;entrance.entrance++;
    sst_remote_frame(&entrance,frame++);
    assert(!sst_remote_body_shown(&entrance,source.id,source.presence_generation));
    sst_remote_frame(&scene,frame++);source=one();sst_remote_body_drawn(&scene,&source);
    generation++;assert(!sst_remote_body_shown(&scene,source.id,source.presence_generation));generation--;
    assert(sst_remote_body_shown(&scene,source.id,source.presence_generation));
    status=SST_OFFLINE;assert(!sst_remote_body_shown(&scene,source.id,source.presence_generation));
    sst_remote_body_drawn(&scene,&source);status=SST_ONLINE;
    sst_remote_reset();assert(!sst_remote_body_shown(&scene,source.id,source.presence_generation));
    // NULL/zero identities are refused.
    sst_remote_body_drawn(NULL,&source);sst_remote_body_drawn(&scene,NULL);
    assert(!sst_remote_body_shown(NULL,source.id,source.presence_generation));
    assert(!sst_remote_body_shown(&scene,0,source.presence_generation));
    assert(!sst_remote_body_shown(&scene,source.id,0));
}
int main(void) {
    legacy_capture_free_interval();legacy_event_hide();sst_remote_set_event_hide(false);
    frame_driven_carrier();identities_and_resets();
    actual_carry_receipts();
    latest_source_revokes_delayed_carry();
    void_out_revokes_carry_and_snaps();
    long_local_stall_resumes_fresh();
    event_hide();
    body_receipts_gate_tags();
    puts("remote frame: tags follow body receipts with a short grace; presence, scene, generation, reset revoke PASS");
    puts("remote frame: opt-in event hide snaps out, restores on event end, TTL, scene change and reconnect PASS");
    puts("remote frame: carrier stays interpolated without labels/body; frame reuse, TTL, source expiry and identities PASS");
    return 0;
}
