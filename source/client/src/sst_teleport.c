#include "sst_teleport.h"
#include "sst_destinations.h"
#include <math.h>
#include <string.h>

static bool scene_valid(const SstScene *s) {
    if (!s) return false;
    const char *end=memchr(s->stage,0,sizeof s->stage);
    if (!end || end==s->stage || end-s->stage>7) return false;
    for (const char *p=s->stage;p<end;p++) {
        unsigned char c=(unsigned char)*p;
        if (!((c>='A' && c<='Z') || (c>='a' && c<='z') ||
              (c>='0' && c<='9') || c=='_')) return false;
    }
    return true; // native catalogue membership remains the caller's responsibility
}
static bool same_area(const SstScene *a,const SstScene *b) {
    return scene_valid(a) && scene_valid(b) && !strcmp(a->stage,b->stage) &&
        a->room==b->room && a->layer==b->layer;
}
static bool same_room(const SstScene *a,const SstScene *b) {
    return scene_valid(a) && scene_valid(b) && !strcmp(a->stage,b->stage) && a->room==b->room;
}
static bool travel_action(uint16_t action) {return action==0 || action==2 || action==3;}
bool sst_teleport_boss_arena(const SstScene *scene) {
    if (!scene_valid(scene)) return false;
    for (size_t i=0,n=sst_destination_count();i<n;i++) {
        const SstDestination *d=sst_destination_at(i);
        if (d && (d->flags&SST_DEST_BOSS_ARENA) && d->room==scene->room && !strcmp(d->stage,scene->stage)) return true;
    }
    return false;
}
static bool pose_valid(const SstPose *p) {
    for (unsigned i=0;i<3;i++) if (!isfinite(p->pos[i]) || fabsf(p->pos[i])>1e6f) return false;
    return p->health<=p->max_health && p->max_health<=80 && isfinite(p->anim_frame);
}
static SstTeleportDecision decision(SstTeleport *s,SstTeleportAction action,SstTeleportReason reason) {
    SstTeleportDecision d={.action=action,.reason=reason,.nonce=s?s->nonce:0};
    if (s) {s->last_action=action;s->reason=reason;}
    return d;
}
static SstTeleportDecision cancel(SstTeleport *s,SstTeleportReason reason) {
    if (s) s->active=false;
    return decision(s,SST_TELEPORT_CANCEL,reason);
}
void sst_teleport_reset(SstTeleport *s) {if (s) memset(s,0,sizeof *s);}
void sst_teleport_cancel(SstTeleport *s,SstTeleportReason reason) {
    if (s) (void)cancel(s,reason==SST_TELEPORT_REASON_NONE?SST_TELEPORT_REASON_CANCELLED:reason);
}
bool sst_teleport_begin(SstTeleport *s,const SstPlayer *p,uint32_t generation,uint64_t now) {
    if (!s) return false;
    uint32_t nonce=s->nonce+1;if (!nonce) nonce=1;
    memset(s,0,sizeof *s);s->nonce=nonce;
    if (!p || !p->active || !p->id || !scene_valid(&p->scene)) {
        s->reason=SST_TELEPORT_REASON_INVALID;s->last_action=SST_TELEPORT_CANCEL;return false;
    }
    s->active=true;s->peer_id=p->id;s->presence_generation=p->presence_generation;
    s->connection_generation=generation;s->peer_scene_generation=p->udp_scene;
    s->target=p->scene;s->target_boss_arena=sst_teleport_boss_arena(&p->scene);s->began_ms=now;s->last_step_ms=now;s->last_action=SST_TELEPORT_WAIT;
    return true;
}
// A timeout says what the request was waiting for, so the notice is actionable.
static SstTeleportReason timeout_reason(const SstTeleport *s) {
    if (s->reason==SST_TELEPORT_REASON_WAIT_PLAYER) return SST_TELEPORT_REASON_PLAYER_BUSY;
    if (s->reason==SST_TELEPORT_REASON_WAIT_LOCAL && !s->loading) return SST_TELEPORT_REASON_LOCAL_BUSY;
    return SST_TELEPORT_REASON_TIMEOUT;
}
static SstTeleportDecision step(SstTeleport *s,const SstPlayer *p,uint32_t generation,
    const SstTeleportLocal *l,uint64_t now) {
    if (!s || !s->active) return decision(s,SST_TELEPORT_IDLE,s?s->reason:SST_TELEPORT_REASON_NONE);
    if (now<s->began_ms || now<s->last_step_ms) return cancel(s,SST_TELEPORT_REASON_TIMEOUT);
    s->last_step_ms=now;
    uint64_t began=s->loading?s->load_started_ms:s->began_ms;
    uint64_t timeout=s->loading?SST_TELEPORT_LOAD_TIMEOUT_MS:SST_TELEPORT_WAIT_TIMEOUT_MS;
    if (now<began || now-began>timeout) return cancel(s,timeout_reason(s));
    if (generation!=s->connection_generation) return cancel(s,SST_TELEPORT_REASON_CONNECTION);
    if (!p || !p->active || p->id!=s->peer_id) return cancel(s,SST_TELEPORT_REASON_LEFT);
    // Every SCENE also bumps presence, so check the area first: a teammate who
    // simply moved must read "changed areas", not "rejoined".
    if (!same_area(&p->scene,&s->target)) return cancel(s,SST_TELEPORT_REASON_TARGET_AREA);
    if (p->presence_generation!=s->presence_generation) return cancel(s,SST_TELEPORT_REASON_REJOINED);
    if (s->peer_scene_generation && p->udp_scene && p->udp_scene!=s->peer_scene_generation)
        return cancel(s,SST_TELEPORT_REASON_TARGET_INSTANCE);
    // A published boss encounter is deliberately not bypassed by player travel.
    if (p->has_pose && (p->pose.equip_flags&0x80)) return cancel(s,SST_TELEPORT_REASON_BOSS);
    bool fresh=p->has_pose && now>=p->pose_time_ms && now-p->pose_time_ms<=SST_TELEPORT_POSE_MAX_AGE_MS;
    if (fresh && !pose_valid(&p->pose)) return cancel(s,SST_TELEPORT_REASON_INVALID);
    if (fresh && !p->pose.health) return cancel(s,SST_TELEPORT_REASON_DEAD);
    const SstScene *local=&l->scene;bool ready=l->ready;uint32_t instance=l->instance;
    // Local refusals: a load or placement now would desync a carried object,
    // skip a local boss fight, or fight the native defeat/respawn sequence.
    if (l->known && !s->arrived) {
        if (!l->health) return cancel(s,SST_TELEPORT_REASON_LOCAL_DEAD);
        if (l->equip_flags&0x80) return cancel(s,SST_TELEPORT_REASON_LOCAL_BOSS);
        if (l->equip_flags&SST_POSE_CONTEXT_MASK) return cancel(s,SST_TELEPORT_REASON_LOCAL_CARRY);
    }
    if (s->arrived && (!same_area(local,&s->target) || instance!=s->arrived_instance))
        return cancel(s,SST_TELEPORT_REASON_LOCAL_INSTANCE);
    if (!ready || !instance || !scene_valid(local))
        return decision(s,SST_TELEPORT_WAIT,SST_TELEPORT_REASON_WAIT_LOCAL);
    if (!same_area(local,&s->target)) {
        if (s->loading && instance!=s->before_load_instance) {
            // The game finished a load but chose another area/layer (story
            // progress, area not open in this save). Refuse after a short settle
            // instead of waiting for the 45 s load timeout.
            if (!s->mismatch_ms) s->mismatch_ms=now?now:1;
            if (now-s->mismatch_ms>=SST_TELEPORT_SETTLE_MS)
                return cancel(s,same_room(local,&s->target)?SST_TELEPORT_REASON_STORY_LAYER:
                                                           SST_TELEPORT_REASON_LOAD_ELSEWHERE);
            return decision(s,SST_TELEPORT_WAIT,SST_TELEPORT_REASON_WAIT_LOAD);
        }
        s->mismatch_ms=0;
        if (s->loading) return decision(s,SST_TELEPORT_WAIT,SST_TELEPORT_REASON_WAIT_LOAD);
        // Boss rooms are per player by design: never load into a teammate's arena.
        if (s->target_boss_arena) return cancel(s,SST_TELEPORT_REASON_BOSS_ARENA);
        // Do not start a load while the teammate is in a cutscene, menu, flight or
        // another busy action: it may move them, and the local player would be
        // left waiting in the new area. Wait instead (times out as PLAYER_BUSY).
        if (fresh && ((p->pose.equip_flags&0x40) || !travel_action(p->pose.action)))
            return decision(s,SST_TELEPORT_WAIT,SST_TELEPORT_REASON_WAIT_PLAYER);
        // Ordinary world/flag/chest snapshots are NOT needed. Native-load the known
        // peer SCENE, then receive the normal same-area pose stream after arrival.
        SstTeleportDecision d=decision(s,SST_TELEPORT_LOAD_AREA,SST_TELEPORT_REASON_NONE);
        d.scene=s->target;return d;
    }
    s->mismatch_ms=0;
    if (s->loading && !s->arrived) {
        if (instance==s->before_load_instance)
            return decision(s,SST_TELEPORT_WAIT,SST_TELEPORT_REASON_WAIT_LOAD);
        s->arrived=true;s->arrived_instance=instance;s->arrived_ms=now;
        return decision(s,SST_TELEPORT_WAIT,SST_TELEPORT_REASON_WAIT_POSE);
    }
    if (!fresh || (s->loading && p->pose_time_ms<=s->arrived_ms))
        return decision(s,SST_TELEPORT_WAIT,SST_TELEPORT_REASON_WAIT_POSE);
    if ((p->pose.equip_flags&0x40) || !travel_action(p->pose.action))
        return decision(s,SST_TELEPORT_WAIT,SST_TELEPORT_REASON_WAIT_PLAYER);
    SstTeleportDecision d=decision(s,SST_TELEPORT_PLACE,SST_TELEPORT_REASON_NONE);
    d.pose=p->pose;return d;
}
SstTeleportDecision sst_teleport_step(SstTeleport *s,const SstPlayer *p,uint32_t generation,
    const SstScene *local,bool ready,uint32_t instance,uint64_t now) {
    SstTeleportLocal l={.ready=ready,.instance=instance};
    if (local) l.scene=*local;else l.ready=false;
    return step(s,p,generation,&l,now);
}
SstTeleportDecision sst_teleport_step_local(SstTeleport *s,const SstPlayer *p,uint32_t generation,
    const SstTeleportLocal *local,uint64_t now) {
    SstTeleportLocal l={0};
    if (local) l=*local;
    return step(s,p,generation,&l,now);
}
bool sst_teleport_load_accepted(SstTeleport *s,uint32_t nonce,uint32_t instance) {
    if (!s || !s->active || s->loading || s->nonce!=nonce || !instance || s->last_action!=SST_TELEPORT_LOAD_AREA) return false;
    s->loading=true;s->before_load_instance=instance;s->load_started_ms=s->last_step_ms;
    s->last_action=SST_TELEPORT_WAIT;return true;
}
bool sst_teleport_complete(SstTeleport *s,uint32_t nonce) {
    if (!s || !s->active || s->nonce!=nonce || s->last_action!=SST_TELEPORT_PLACE) return false;
    s->active=false;s->reason=SST_TELEPORT_REASON_DONE;s->last_action=SST_TELEPORT_IDLE;return true;
}
const char *sst_teleport_reason_text(SstTeleportReason reason) {
    switch (reason) {
    case SST_TELEPORT_REASON_NONE:return "Teleport ready";
    case SST_TELEPORT_REASON_WAIT_LOCAL:return "Waiting for normal local gameplay";
    case SST_TELEPORT_REASON_WAIT_POSE:return "Waiting for a fresh player position";
    case SST_TELEPORT_REASON_WAIT_PLAYER:return "Waiting for the player to finish an action or menu";
    case SST_TELEPORT_REASON_WAIT_LOAD:return "Waiting for the destination area to load";
    case SST_TELEPORT_REASON_LEFT:return "Player left the session";
    case SST_TELEPORT_REASON_REJOINED:return "Player rejoined; select them again";
    case SST_TELEPORT_REASON_CONNECTION:return "Connection changed; select the player again";
    case SST_TELEPORT_REASON_TARGET_AREA:return "Player changed areas; select them again";
    case SST_TELEPORT_REASON_TARGET_INSTANCE:return "Player reloaded the area; select them again";
    case SST_TELEPORT_REASON_LOCAL_INSTANCE:return "Local area changed during teleport";
    case SST_TELEPORT_REASON_DEAD:return "Player is defeated";
    case SST_TELEPORT_REASON_INVALID:return "Player position is unavailable or invalid";
    case SST_TELEPORT_REASON_BOSS:return "Player is in a boss encounter";
    case SST_TELEPORT_REASON_TIMEOUT:return "Teleport timed out; try again after loading";
    case SST_TELEPORT_REASON_CANCELLED:return "Teleport cancelled";
    case SST_TELEPORT_REASON_DONE:return "Teleported to player";
    case SST_TELEPORT_REASON_LOCAL_DEAD:return "You are defeated; teleport after you recover";
    case SST_TELEPORT_REASON_LOCAL_CARRY:return "Put down what you are carrying, then teleport";
    case SST_TELEPORT_REASON_LOCAL_BOSS:return "Finish or leave your boss fight first";
    case SST_TELEPORT_REASON_BOSS_ARENA:return "Player is in a boss room; boss fights stay per player";
    case SST_TELEPORT_REASON_STORY_LAYER:return "Your story progress loads a different version of that area; teleport cancelled";
    case SST_TELEPORT_REASON_LOAD_ELSEWHERE:return "The game loaded another area (not open in your save?); teleport cancelled";
    case SST_TELEPORT_REASON_PLAYER_BUSY:return "Player stayed busy (cutscene, flight or menu); try again later";
    case SST_TELEPORT_REASON_LOCAL_BUSY:return "Teleport timed out; stand on the ground, out of menus and cutscenes";
    }
    return "Teleport unavailable";
}
