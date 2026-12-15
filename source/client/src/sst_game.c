// See sst_game.h.
#include "sst_game.h"
#include "sst_rig.h"
#include "sst_host.h"
#include "sst_world.h"
#include "sst_enemy_motion.h"
#include "sst_animation.h"
#include "sst_avatar.h"
#include "sst_pose_probe.h"
#include "sst_dev_tools.h"
#include "sst_netdiag.h"
#include "sst_path.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <time.h>

// dPlayer = vtable(8) + dBase members(0xC0) + dAcOBase members, whose dAcBase part has rot at +0x74
// and pos at +0x7C (sshd-rando actor.rs).
const SstGameLayout SST_LAYOUT_SSHD_100 = {
    // Rando's main starts at 0x7100004000; SkyRecomp's starts at 0x7000000000.
    .player_ptr = 0x7002bf9940ull,
    .stage_name = 0x7002bf98d8ull,
    .room = 0x7002bf98faull,
    .layer = 0x7002bf98fbull,
    .entrance = 0x7002bf98fcull,
    .file_mgr_ptr = 0x7002bf9cc0ull,
    .camera_ptr = 0x7002bf9958ull,
    .guest_lo = 0x7000000000ull,
    .guest_hi = 0x7320000000ull,
    .off_pos = 0xC8 + 0x7C,
    .off_rot = 0xC8 + 0x74,
    .off_action = 0x468,
    .off_health = 0x5316,
    .off_max_health = 0x5312,
    .off_pouch = 0x7d0, .off_item_flags = 0x9f4, .off_story_flags = 0x8f4,
    .minigame_ptr = 0x700192fb58ull, .minigame_mode = 0x700166cc10ull,
    .off_view = 0xf0,
    .off_fovy = 0xd8,
    .off_anim_index = 0x1a2c, .off_anim_ids = 0x1a3a,
    .off_anim_tracks = 0xb08, .anim_track_stride = 0x58, .off_anim_frame = 0x50, .off_anim_length = 0x48,
    .off_player_instance = 8,
    // Pinned1.0.0 callback loads: timingA0xdddcd8/headB0xde13d0.
    .off_probe_waist=0x1a54,.off_probe_head=0x1a82,.off_probe_torso=0x1a88,
    .off_probe_hair=0x1a58,.off_probe_hair_yaw=0x1a76,.off_probe_hair_quat=0x1b20,
    .off_carried_actor = 0x1b90,
    .off_item_being_used = 0x6404,
    .expected_player_vtable = UINT64_C(0x7001637d28),
};

SstSettings g_sst = {.server = "127.0.0.1:7623", .auto_reconnect = true, .use_udp = true, .show_names = true, .show_avatars = true,
    .sync_progress = true, .sync_enemies = true, .sync_enemy_motion = true, .host_port = 7623, .sync_props = true, .sync_pickups = true,
    .show_notices = true, .sync_enemy_anim = true};

#define RD(T, a) (*(const T *)(uintptr_t)(a))

static bool pointer_fits(const SstGameLayout *l, uint64_t p, uint32_t offset, size_t bytes) {
    if (!p || p > UINT64_MAX - offset || p + offset > UINT64_MAX - bytes) return false;
    return !l->guest_hi || (p >= l->guest_lo && p + offset + bytes <= l->guest_hi);
}

static uint16_t read16(uint64_t a) {
    uint16_t v; memcpy(&v, (const void *)(uintptr_t)a, sizeof v); return v;
}
static unsigned health_capacity(const SstGameLayout *l, uint64_t fm, unsigned base) {
    if (!l->off_pouch || !l->off_item_flags || !l->off_story_flags ||
        !pointer_fits(l, fm, l->off_pouch, 32) ||
        !pointer_fits(l, fm, l->off_item_flags, 128) ||
        !pointer_fits(l, fm, l->off_story_flags, 256)) return base;
    // Verified 1.0.0 native healing rules: story 166 and minigame mode 9 suppress medals.
    if (read16(fm + l->off_story_flags + 10) & (1u << 5)) return base;
    if (l->minigame_ptr && l->minigame_mode) {
        uint64_t mg; uint32_t mode;
        memcpy(&mg, (const void *)(uintptr_t)l->minigame_ptr, sizeof mg);
        memcpy(&mode, (const void *)(uintptr_t)l->minigame_mode, sizeof mode);
        if (mg && mode == 9) return base;
    }
    uint64_t items = fm + l->off_item_flags;
    unsigned slots = (read16(items + 108) >> 10) & 7; // logical counter 490
    if (read16(items + 10) & (1u << 6)) slots += 4; // Adventure Pouch ownership 112
    if (slots > 8) slots = 8;
    unsigned capacity = base;
    for (unsigned i = 0; i < slots; i++)
        if (read16(fm + l->off_pouch + i * 4) == 114) capacity += 4; // Life Medal
    return capacity < 80 ? capacity : 80;
}
// Native observed steady small-vase posture: slot5 LiftS_UtoD431 at4.5/9.
// The primary gait keeps playing, so that gait alone is not a full pose identity.
static uint8_t native_pose_context(const SstGameLayout *l,uint64_t player) {
    if(!l->off_carried_actor)return 0;
    // An unreadable held field is no evidence of a carry: peers treat any nonzero context as a
    // carry (big pots/barrels are UNSUPPORTED), so never let a layout mismatch draw one.
    if(!pointer_fits(l,player,l->off_carried_actor,8))return 0;
    uint64_t carried;memcpy(&carried,(void *)(uintptr_t)(player+l->off_carried_actor),8);
    if(!carried)return 0;
    if(!l->off_anim_ids || !l->off_anim_tracks || !l->anim_track_stride || !l->off_anim_frame || !l->off_anim_length)
        return SST_POSE_CONTEXT_UNSUPPORTED;
    uint64_t id=(uint64_t)l->off_anim_ids+5*2;
    uint64_t phase=(uint64_t)l->off_anim_tracks+5*(uint64_t)l->anim_track_stride+l->off_anim_frame;
    uint64_t length=(uint64_t)l->off_anim_tracks+5*(uint64_t)l->anim_track_stride+l->off_anim_length;
    if(id>UINT32_MAX || phase>UINT32_MAX || length>UINT32_MAX ||
       !pointer_fits(l,player,(uint32_t)id,2) || !pointer_fits(l,player,(uint32_t)phase,4) ||
       !pointer_fits(l,player,(uint32_t)length,4))return SST_POSE_CONTEXT_UNSUPPORTED;
    float f,n;memcpy(&f,(void *)(uintptr_t)(player+phase),4);memcpy(&n,(void *)(uintptr_t)(player+length),4);
    if(read16(player+id)==431 && isfinite(f) && isfinite(n) && fabsf(f-4.5f)<.001f && fabsf(n-9.f)<.001f)
        return SST_POSE_CONTEXT_SMALL_CARRY;
    return SST_POSE_CONTEXT_UNSUPPORTED;
}
// Pinned1.0.0 is_using_sword getter: u16(player+0x6404)==ITEM_BEING_USED::SWORD.
// Validate the vtable before touching the optional field on this native object.
static SstSwordUse native_sword_use(const SstGameLayout *l,uint64_t player) {
    if(!l->off_item_being_used)return SST_SWORD_USE_UNKNOWN;
    if(!l->expected_player_vtable || !pointer_fits(l,player,0,8))return SST_SWORD_USE_UNAVAILABLE;
    uint64_t vtable;memcpy(&vtable,(const void *)(uintptr_t)player,8);
    if(vtable!=l->expected_player_vtable || !pointer_fits(l,player,l->off_item_being_used,2))
        return SST_SWORD_USE_UNAVAILABLE;
    return read16(player+l->off_item_being_used)==0x11?SST_SWORD_USE_IN_USE:SST_SWORD_USE_NOT_IN_USE;
}
static bool probe_controls(const SstGameLayout *l,uint64_t player,int16_t actor_yaw,SstProbeTracks *out){
    const char *enabled=getenv("SST_POSE_CONTROLS");if(!enabled||strcmp(enabled,"1"))return true;
    uint32_t offsets[]={l->off_probe_waist,l->off_probe_head,l->off_probe_torso,l->off_probe_hair,l->off_probe_hair_yaw,l->off_probe_hair_quat};
    size_t sizes[]={4,6,6,20,2,64};
    for(unsigned i=0;i<6;i++)if(!offsets[i]||!pointer_fits(l,player,offsets[i],sizes[i]))return false;
    memcpy(out->controls.waist,(const void*)(uintptr_t)(player+offsets[0]),4);
    memcpy(out->controls.head,(const void*)(uintptr_t)(player+offsets[1]),6);
    memcpy(out->controls.torso,(const void*)(uintptr_t)(player+offsets[2]),6);
    memcpy(out->controls.hair,(const void*)(uintptr_t)(player+offsets[3]),20);
    memcpy(&out->controls.hair_yaw,(const void*)(uintptr_t)(player+offsets[4]),2);
    memcpy(out->controls.hair_quat,(const void*)(uintptr_t)(player+offsets[5]),64);
    // Record bounded raw components, including a possible unused zero state.
    // Unit-quaternion/callback applicability is a separate comparison gate.
    for(unsigned i=0;i<4;i++)for(unsigned k=0;k<4;k++)if(!isfinite(out->controls.hair_quat[i][k])||fabsf(out->controls.hair_quat[i][k])>2)return false;
    out->controls.actor_yaw=actor_yaw;out->controls_valid=true;return true;
}
static bool probe_snapshot(const SstGameLayout *l,const SstLocal *published,const SstPose *p,SstProbeTracks *out) {
    if(!l->guest_lo||l->guest_hi<=l->guest_lo||!l->expected_player_vtable||!l->off_player_instance||
       !l->off_anim_index||!l->off_anim_ids||!l->off_anim_tracks||!l->anim_track_stride||!l->off_anim_frame||!l->off_anim_length||
       !l->off_action||!l->off_carried_actor||!published->player_address||p->tick!=published->pose.tick||
       !pointer_fits(l,l->player_ptr,0,8)||!pointer_fits(l,l->stage_name,0,9)||!pointer_fits(l,l->room,0,1)||
       !pointer_fits(l,l->layer,0,1)||!pointer_fits(l,l->entrance,0,1))return false;
    uint64_t player,vtable;memcpy(&player,(const void*)(uintptr_t)l->player_ptr,8);
    if(player!=published->player_address||!pointer_fits(l,player,0,8)||!pointer_fits(l,player,l->off_player_instance,4)||
       !pointer_fits(l,player,l->off_anim_index,1)||!pointer_fits(l,player,l->off_pos,12)||!pointer_fits(l,player,l->off_rot,6)||!pointer_fits(l,player,l->off_action,4))return false;
    memcpy(&vtable,(const void*)(uintptr_t)player,8);uint32_t instance,action;memcpy(&instance,(const void*)(uintptr_t)(player+l->off_player_instance),4);
    if(vtable!=l->expected_player_vtable||instance!=published->player_instance)return false;
    float position[3];int16_t rotation[3];memcpy(position,(const void*)(uintptr_t)(player+l->off_pos),12);memcpy(rotation,(const void*)(uintptr_t)(player+l->off_rot),6);
    memcpy(&action,(const void*)(uintptr_t)(player+l->off_action),4);
    if(action!=p->action||memcmp(position,p->pos,12)||memcmp(rotation,p->rot,6))return false;
    for(unsigned i=0;i<3;i++)if(!isfinite(position[i])||fabsf(position[i])>1e6f)return false;
    char stage[9];memcpy(stage,(const void*)(uintptr_t)l->stage_name,9);const char *end=memchr(stage,0,9);
    if(!end||end==stage||strncmp(stage,published->scene.stage,9))return false;
    for(const char *s=stage;s<end;s++)if(*s<32||*s>126)return false;
    uint8_t room=RD(uint8_t,l->room),layer=RD(uint8_t,l->layer),entrance=RD(uint8_t,l->entrance);
    if(room!=published->scene.room||layer!=published->scene.layer||entrance!=published->scene.entrance)return false;
    if(native_pose_context(l,player)!=(p->equip_flags&SST_POSE_CONTEXT_MASK))return false;
    out->scene.room=room;out->scene.layer=layer;out->scene.entrance=entrance;memcpy(out->scene.stage,stage,(size_t)(end-stage));
    out->primary=RD(uint8_t,player+l->off_anim_index);if(out->primary>=6)return false;
    for(unsigned i=0;i<6;i++) {
        uint64_t id=(uint64_t)l->off_anim_ids+2*i,phase=(uint64_t)l->off_anim_tracks+(uint64_t)i*l->anim_track_stride+l->off_anim_frame;
        uint64_t length=(uint64_t)l->off_anim_tracks+(uint64_t)i*l->anim_track_stride+l->off_anim_length;
        if(id>UINT32_MAX||phase>UINT32_MAX||length>UINT32_MAX||!pointer_fits(l,player,(uint32_t)id,2)||
           !pointer_fits(l,player,(uint32_t)phase,4)||!pointer_fits(l,player,(uint32_t)length,4))return false;
        out->ids[i]=read16(player+id);float f,n;memcpy(&f,(const void*)(uintptr_t)(player+phase),4);memcpy(&n,(const void*)(uintptr_t)(player+length),4);
        if(out->ids[i]<443&&isfinite(f)&&isfinite(n)&&f>=0&&n>0&&n<=65536&&f<=n){out->valid_mask|=(uint8_t)(1u<<i);out->frames[i]=f;out->lengths[i]=n;}
    }
    if(!probe_controls(l,player,rotation[1],out))return false;
    return (out->valid_mask&(1u<<out->primary))&&out->ids[out->primary]==p->anim_id&&isfinite(p->anim_frame)&&fabsf(out->frames[out->primary]-p->anim_frame)<.001f;
}
bool sst_game_probe_tracks(const SstGameLayout *l,const SstLocal *published,const SstPose *expected,SstProbeTracks *out) {
    if(!out)return false;*out=(SstProbeTracks){0};
    const char *debug=getenv("LARECOMP_DEBUG_DATA"),*enabled=getenv("SST_POSE_PROBE");
    if(!debug||strcmp(debug,"1")||!enabled||strcmp(enabled,"1")||getenv("SST_NO_PLAYER_READ")||!l||!published||!published->valid||!expected)return false;
    SstProbeTracks a={0},b={0};if(!probe_snapshot(l,published,expected,&a)||!probe_snapshot(l,published,expected,&b)||memcmp(&a,&b,sizeof a))return false;
    *out=a;return true;
}

uint8_t sst_game_equipment_flags(const SstLocal *local,uint8_t observed) {
    if(local) {
        if(local->sword_use==SST_SWORD_USE_IN_USE)return SST_EQUIP_SWORD|SST_EQUIP_SWORD_DRAWN;
        if(local->sword_use==SST_SWORD_USE_UNKNOWN)return observed&(SST_EQUIP_SWORD|SST_EQUIP_SWORD_DRAWN);
    }
    return observed&SST_EQUIP_SWORD;
}

SstLocal sst_game_read_local(const SstGameLayout *l, uint32_t tick) {
    SstLocal out = {0};
    uint64_t pl;
    memcpy(&pl, (const void *)(uintptr_t)l->player_ptr, 8);
    if (!pointer_fits(l, pl, l->off_pos, 12) || !pointer_fits(l, pl, l->off_rot, 6)) return out;
    // Same pinned dPlayer identity the sword/probe readers require: a dangling pointer whose block
    // was reused (or whose vptr was rewound by teardown) publishes nothing. Freed but untouched
    // bytes can still pass; this narrows, not closes, the reload window.
    if (l->expected_player_vtable) {
        uint64_t vtable;
        if (!pointer_fits(l, pl, 0, 8)) return out;
        memcpy(&vtable, (const void *)(uintptr_t)pl, 8);
        if (vtable != l->expected_player_vtable) return out;
    }
    memcpy(out.pose.pos, (const void *)(uintptr_t)(pl + l->off_pos), 12);
    memcpy(out.pose.rot, (const void *)(uintptr_t)(pl + l->off_rot), 6);
    for (int i = 0; i < 3; i++)
        if (!isfinite(out.pose.pos[i]) || fabsf(out.pose.pos[i]) > 1e6f) return out;  // stale or wrong pointer
    const char *stage = (const char *)(uintptr_t)l->stage_name;
    int n = 0;
    for (; n < 8 && stage[n]; n++)
        if (stage[n] < 0x20 || stage[n] > 0x7e) return out;
    if (n == 0) return out;
    memcpy(out.scene.stage, stage, n);
    out.scene.stage[n] = 0;
    out.scene.room = (uint8_t)RD(int8_t, l->room);
    if (l->layer) out.scene.layer = RD(uint8_t, l->layer);
    if (l->entrance) out.scene.entrance = RD(uint8_t, l->entrance);
    // These verified title backgrounds also create a dPlayer. FileMgr may still contain a
    // previous save's health when returning to the title.
    if (!strcmp(out.scene.stage, "F000") && out.scene.room == 0 &&
        ((out.scene.layer == 28 && out.scene.entrance == 48) ||
         (out.scene.layer == 26 && out.scene.entrance == 55))) return (SstLocal){0};
    if (l->off_action && pointer_fits(l, pl, l->off_action, 4)) {
        uint32_t action;
        memcpy(&action, (const void *)(uintptr_t)(pl + l->off_action), 4);
        if (action <= UINT16_MAX) out.pose.action = (uint16_t)action;
    }
    if (l->off_anim_index) {
        out.pose.anim_id = UINT16_MAX; // No trustworthy controller during a model change/load.
        if (l->off_anim_ids && l->off_anim_tracks && l->anim_track_stride &&
            pointer_fits(l, pl, l->off_anim_index, 1)) {
            unsigned index = RD(uint8_t, pl + l->off_anim_index);
            uint64_t id_offset = (uint64_t)l->off_anim_ids + index * 2;
            uint64_t frame_offset = (uint64_t)l->off_anim_tracks +
                                    (uint64_t)index * l->anim_track_stride + l->off_anim_frame;
            if (index < 6 && id_offset <= UINT32_MAX && frame_offset <= UINT32_MAX &&
                pointer_fits(l, pl, (uint32_t)id_offset, 2) &&
                pointer_fits(l, pl, (uint32_t)frame_offset, 4)) {
                uint16_t id = read16(pl + id_offset);
                float frame; memcpy(&frame, (const void *)(uintptr_t)(pl + frame_offset), sizeof frame);
                if (id < 443 && isfinite(frame) && frame >= 0 && frame <= 65536) {
                    out.pose.anim_id = id;
                    out.pose.anim_frame = frame;
                    uint64_t length_offset = (uint64_t)l->off_anim_tracks +
                                            (uint64_t)index * l->anim_track_stride + l->off_anim_length;
                    if (l->off_anim_length && length_offset <= UINT32_MAX &&
                        pointer_fits(l, pl, (uint32_t)length_offset, 4)) {
                        float length;
                        memcpy(&length, (const void *)(uintptr_t)(pl + length_offset), sizeof length);
                        if (isfinite(length) && length > 0 && length <= 65536 && frame <= length)
                            out.animation_length = length;
                    }
                }
            }
        }
    }
    if (l->file_mgr_ptr) {
        uint64_t fm;
        memcpy(&fm, (const void *)(uintptr_t)l->file_mgr_ptr, 8);
        if (pointer_fits(l, fm, l->off_health, 2) && pointer_fits(l, fm, l->off_max_health, 2)) {
            memcpy(&out.pose.health, (const void *)(uintptr_t)(fm + l->off_health), 2);
            memcpy(&out.pose.max_health, (const void *)(uintptr_t)(fm + l->off_max_health), 2);
            if (out.pose.max_health && out.pose.max_health <= 80)
                out.pose.max_health = health_capacity(l, fm, out.pose.max_health);
            if (out.pose.max_health > 80 || out.pose.health > out.pose.max_health)
                out.pose.health = out.pose.max_health = 0;
        }
    }
    out.pose.equip_flags = native_pose_context(l,pl);
    out.sword_use = native_sword_use(l,pl);
    if(out.sword_use==SST_SWORD_USE_IN_USE)out.pose.equip_flags |= SST_EQUIP_SWORD|SST_EQUIP_SWORD_DRAWN;
    out.pose.tick = tick;
    out.player_address = pl;
    if (l->off_player_instance && pointer_fits(l, pl, l->off_player_instance, 4))
        memcpy(&out.player_instance, (const void *)(uintptr_t)(pl + l->off_player_instance), 4);
    out.valid = true;
    return out;
}

SstLocal sst_game_read_render_local(const SstGameLayout *layout,const SstLocal *published,uint32_t tick) {
    if(!layout || !published || !published->valid || getenv("SST_NO_PLAYER_READ"))return (SstLocal){0};
    SstLocal fresh=sst_game_read_local(layout,tick);
    if(!fresh.valid || fresh.player_address!=published->player_address ||
       fresh.player_instance!=published->player_instance ||
       strncmp(fresh.scene.stage,published->scene.stage,sizeof fresh.scene.stage) ||
       fresh.scene.room!=published->scene.room || fresh.scene.layer!=published->scene.layer ||
       fresh.scene.entrance!=published->scene.entrance)return (SstLocal){0};
    return fresh;
}

bool sst_game_read_camera(const SstGameLayout *l,float w,float h,SstCamera *out) {
    if(!l->camera_ptr || !isfinite(w) || !isfinite(h) || w<=0 || h<=0)return false;
    uint64_t camera;memcpy(&camera,(void *)(uintptr_t)l->camera_ptr,8);
    if(!pointer_fits(l,camera,l->off_view,48) || !pointer_fits(l,camera,l->off_fovy,4))return false;
    float view[12],fov;
    memcpy(view,(void *)(uintptr_t)(camera+l->off_view),sizeof view);
    memcpy(&fov,(void *)(uintptr_t)(camera+l->off_fovy),4);
    if(!isfinite(fov) || fov<5 || fov>150)return false;
    // dCamera's view is a row-major affine world-to-view matrix. Reject uninitialized bases.
    for(int r=0;r<3;r++) {
        float norm=0;
        for(int c=0;c<4;c++)if(!isfinite(view[r*4+c]))return false;
        for(int c=0;c<3;c++)norm+=view[r*4+c]*view[r*4+c];
        if(norm<.95f || norm>1.05f)return false;
    }
    float fy=1.0f/tanf(fov*(3.14159265358979323846f/360.0f));
    memset(out,0,sizeof *out);out->screen_w=w;out->screen_h=h;
    for(int c=0;c<4;c++) {
        out->view_proj[c]=view[c]*fy/(w/h);
        out->view_proj[4+c]=view[4+c]*fy;
        out->view_proj[8+c]=-view[8+c];
        out->view_proj[12+c]=-view[8+c];
    }
    return true;
}

bool sst_parse_server(const char *in, char *host, int host_size, uint16_t *port) {
    char s[256];
    while (*in == ' ') in++;
    if (!strncmp(in, "tcp://", 6)) in += 6;
    snprintf(s, sizeof s, "%s", in);
    for (int n = (int)strlen(s); n > 0 && s[n - 1] == ' '; n--) s[n - 1] = 0;
    const char *h = s, *p = NULL;
    if (s[0] == '[') {  // [ipv6]:port
        char *end = strchr(s, ']');
        if (!end) return false;
        *end = 0;
        h = s + 1;
        if (end[1] == ':') p = end + 2;
        else if (end[1]) return false;
    } else {
        char *colon = strchr(s, ':');
        if (colon && colon == strrchr(s, ':')) { *colon = 0; p = colon + 1; }  // one colon: host:port; more: bare ipv6
    }
    *port = 7623;
    if (p) {
        char *end;
        long v = strtol(p, &end, 10);
        if (end == p || *end || v < 1 || v > 65535) return false;
        *port = (uint16_t)v;
    }
    int hl = (int)strlen(h);
    if (hl == 0 || hl >= host_size) return false;
    memcpy(host, h, hl + 1);
    return true;
}

static bool g_wanted;  // the player pressed Connect
static SstLocal g_local;
static bool g_initialized;
static uint64_t g_last_ms, g_last_trace;
static _Atomic uint32_t g_tick;
static uint32_t g_rig_floor; // pose tick of the last SCENE: older skeleton packets are not sent
static SstSceneAnnounce g_last_scene;
static uint64_t g_avatar_player;
static uint32_t g_avatar_instance;
static char g_session_code[7];
static bool g_session_creator;
static atomic_bool g_session_active;
static uint64_t g_session_lease_check;
const char *sst_game_team(void) { return atomic_load(&g_session_active) ? "" : g_sst.team; }
bool sst_game_session(char *code, size_t capacity, bool *creator) {
    if (code && capacity) snprintf(code, capacity, "%s", g_session_code);
    if (creator) *creator = g_session_creator;
    return g_session_code[0] != 0;
}
SstLocal sst_game_local(void) { return g_local; }
static _Atomic(SstSceneLeaveFn) g_scene_leave;
void sst_game_set_scene_leave(SstSceneLeaveFn fn) { atomic_store(&g_scene_leave, fn); }
static bool read_probe_tracks(const SstPose *expected,SstProbeTracks *out,void *user) {
    (void)user;return sst_game_probe_tracks(&SST_LAYOUT_SSHD_100,&g_local,expected,out);
}
uint32_t sst_game_pose_tick(void) { return atomic_load(&g_tick); }

static SstConfig net_config(void) {
    SstConfig c = {.auto_reconnect = g_sst.auto_reconnect, .use_udp = g_sst.use_udp};
    sst_utf8_copy(c.name, sizeof c.name, g_sst.name[0] ? g_sst.name : "Player");
    sst_utf8_copy(c.room, sizeof c.room, g_sst.room);
    sst_utf8_copy(c.team, sizeof c.team, g_sst.team);
    return c;
}

void sst_connect(void) {
    SstConfig c = net_config();
    if (!sst_parse_server(g_sst.server, c.host, sizeof c.host, &c.port)) {
        sst_net_set_offline_error(SST_FAIL_ADDRESS, "Invalid host address. Enter a host name or IP with an optional :port.");
        return;
    }
    atomic_store(&g_session_active, false);
    g_session_code[0] = 0; g_session_creator = false;
    sst_net_stop();
    sst_host_stop();
    g_wanted = true;
    sst_net_start(&c);
    sst_net_send_scene(&g_local.scene);
}

bool sst_host_game(char *why, size_t cap) {
    sst_disconnect();
    if (!sst_host_start(g_sst.host_port, g_sst.room, why, cap)) {
        char text[200];
        const char *reason = why && cap && why[0] ? why : "unknown error"; // OS text may be localized UTF-8
        snprintf(text, sizeof text, "Could not start the local host: %.*s", (int)sst_utf8_prefix(reason, 150), reason);
        sst_net_set_offline_error(SST_FAIL_SOCKET, text);
        return false;
    }
    SstConfig c = net_config();
    const char *bound = sst_host_address();
    snprintf(c.host, sizeof c.host, "%s", bound && bound[0] && strcmp(bound, "0.0.0.0") ? bound : "127.0.0.1");
    c.port = sst_host_port();
    g_wanted = true;
    sst_net_start(&c);
    sst_net_send_scene(&g_local.scene);
    return true;
}

void sst_disconnect(void) {
    atomic_store(&g_session_active, false);
    g_session_lease_check = 0;
    g_session_code[0] = 0; g_session_creator = false;
    g_wanted = false;
    sst_net_stop();
    sst_host_stop();
}

static bool connect_launcher_session(void) {
    const char *server = getenv("SST_SESSION_SERVER"), *room = getenv("SST_SESSION_ROOM");
    if (!server && !room) return false;
    SstConfig c = net_config();
    bool valid = server && room && strlen(room) == 6 &&
        sst_parse_server(server, c.host, sizeof c.host, &c.port) && !strcmp(c.host, "127.0.0.1");
    if (valid) for (unsigned i = 0; i < 6; i++)
        if (!strchr("ABCDEFGHJKLMNPQRSTUVWXYZ23456789", room[i])) valid = false;
    if (!valid) {
        sst_net_set_offline_error(SST_FAIL_ADDRESS, "The launcher's online connection is invalid. Reopen the launcher and join the room again.");
        return true; // A malformed online session must not connect to a saved unrelated server.
    }
    sst_disconnect();
    snprintf(c.room, sizeof c.room, "%s", room); c.team[0] = 0; c.use_udp = false;
    snprintf(g_session_code, sizeof g_session_code, "%s", room);
    const char *role = getenv("SST_SESSION_ROLE"); g_session_creator = role && !strcmp(role, "host");
    atomic_store(&g_session_active, true);
    g_wanted = true; sst_net_start(&c); sst_net_send_scene(&g_local.scene);
    return true;
}

bool sst_game_scene_announce(SstSceneAnnounce *last, const SstLocal *l) {
    const SstScene *a = &last->scene, *b = &l->scene;
    bool changed = strncmp(a->stage, b->stage, sizeof a->stage) || a->room != b->room ||
                   a->layer != b->layer || a->entrance != b->entrance;
    // Same area, new player instance: respawn/continue/reload without a readable gap.
    if (l->valid && last->player_instance && l->player_instance != last->player_instance) changed = true;
    last->scene = *b;
    if (l->valid) last->player_instance = l->player_instance;
    return changed;
}

bool sst_game_scene_reloaded(const SstSceneAnnounce *before, const SstLocal *l) {
    const SstScene *a = &before->scene, *b = &l->scene;
    return l->valid && b->stage[0] && before->player_instance && l->player_instance != before->player_instance &&
        !strncmp(a->stage, b->stage, sizeof a->stage) && a->room == b->room && a->layer == b->layer;
}

const SstScene *sst_game_scene_leave_next(const SstSceneAnnounce *before, const SstLocal *l) {
    static const SstScene reloaded; // empty stage: nothing of the old instance stays held
    return sst_game_scene_reloaded(before, l) ? &reloaded : &l->scene;
}

void sst_game_reset(void) {
    sst_disconnect();
    sst_world_reset();
    sst_pose_probe_reset();
    sst_animation_reset();
    sst_avatar_equipment_reset();
    g_initialized = false;
    g_last_ms = g_last_trace = g_tick = 0;
    g_rig_floor = 0;
    memset(&g_local, 0, sizeof g_local);
    memset(&g_last_scene, 0, sizeof g_last_scene);
    g_avatar_player = 0;
    g_avatar_instance = 0;
}

// A debug, test or diagnostic switch must never stay on unnoticed (docs/debug-switches.md): one
// warning line at start-up, in sst-netdiag.log, and again every ten minutes while a heavy probe runs.
static uint64_t g_debug_warned_ms;
static void debug_switch_warning(bool start) {
    uint64_t now = sst_now_ms();
    if (!start && now - g_debug_warned_ms < 600000) return;
    g_debug_warned_ms = now;
    char line[768]; unsigned risk = 0;
    unsigned count = sst_debug_switches_banner(line, sizeof line);
    if (!count) return;
    sst_debug_switches_active(NULL, 0, &risk);
    if (!start && !(risk & SST_SWITCH_HEAVY)) return;
    fprintf(stderr, "[sst-debug] %s\n", line);
    if (start) sst_netdiag_event("debug switches active: %u%s%s (names in the game log)", count,
        risk & SST_SWITCH_HEAVY ? ", heavy probe" : "", risk & SST_SWITCH_PROGRESS ? ", progress tools" : "");
}

void sst_frame(uint64_t frame) {
    sst_world_configure(g_sst.sync_progress, g_sst.sync_enemies);
    sst_motion_configure(g_sst.sync_enemy_motion && g_sst.sync_enemies);
    if (!g_initialized) {
        g_initialized = true;
        sst_pose_probe_start(read_probe_tracks,NULL);
        debug_switch_warning(true);
        const char *connect = getenv("SST_AUTOCONNECT");
        const char *hosting = getenv("SST_AUTOHOST");
        if (hosting && !strcmp(hosting, "1")) {
            char why[160];
            if (!sst_host_game(why, sizeof why)) fprintf(stderr, "[sst] %s\n", why);
        } else if (connect && !strcmp(connect, "1") && !connect_launcher_session()) sst_connect();
    }
    uint64_t now = sst_now_ms();
    debug_switch_warning(false);
    if (atomic_load(&g_session_active) && now - g_session_lease_check >= 250) {
        g_session_lease_check = now;
        // The launcher keeps the lease in its own folder, often under the user profile: read the
        // path as UTF-8 and stat it through sst_path.h, or a Windows user name outside the system
        // code page would end every online room as soon as it starts.
        char lease[1024];
        if (sst_path_getenv("SST_SESSION_LEASE_FILE", lease, sizeof lease)) {
            SstPathStat info;
            int64_t wall = (int64_t)time(NULL);
            if (sst_path_stat(lease, &info) || !info.regular ||
                (wall >= info.mtime && wall - info.mtime > 10)) {
                sst_disconnect();
                sst_net_set_offline_error(SST_FAIL_CLOSED, "The online room ended. Rejoin from the SST launcher.");
            }
        }
    }
    if (now - g_last_ms < 33) return;
    g_last_ms = now;
    SstLocal l = {0};
    if (!getenv("SST_NO_PLAYER_READ")) l = sst_game_read_local(&SST_LAYOUT_SSHD_100, ++g_tick);
    if (!g_sst.show_avatars) sst_animation_reset();
    else if (!l.valid || l.player_address != g_avatar_player ||
        l.player_instance != g_avatar_instance) sst_animation_frame(NULL, NULL, frame);
    g_avatar_player = l.player_address;
    g_avatar_instance = l.player_instance;
    l.pose.equip_flags = (uint8_t)((l.pose.equip_flags & ~(SST_EQUIP_SWORD | SST_EQUIP_SWORD_DRAWN)) |
                                 sst_game_equipment_flags(&l,sst_avatar_local_equipment()));
    g_local = l;
    l.pose.equip_flags |= sst_world_pose_flags() | (sst_motion_enabled() ? SST_MOTION_CAPABLE : 0);
    if (getenv("SST_TRACE") && now - g_last_trace >= 1000) {
        g_last_trace = now;
        fprintf(stderr, "[sst] frame=%llu local valid=%d stage=%s room=%u layer=%u entrance=%u pos=%.2f,%.2f,%.2f health=%u/%u action=%u\n",
                (unsigned long long)frame, l.valid, l.scene.stage, l.scene.room, l.scene.layer, l.scene.entrance,
                l.pose.pos[0], l.pose.pos[1], l.pose.pos[2], l.pose.health, l.pose.max_health, l.pose.action);
    }
    if (!g_wanted || sst_net_status(NULL, 0) != SST_ONLINE) return;
    SstSceneAnnounce before = g_last_scene;
    if (sst_game_scene_announce(&g_last_scene, &l)) {
        SstSceneLeaveFn leave = atomic_load(&g_scene_leave);
        // Old-area events must precede SCENE on the reliable stream, including a same-area reload.
        if (leave) leave(sst_game_scene_leave_next(&before, &l));
        sst_net_send_scene(&l.scene);
        if (l.valid) g_rig_floor = l.pose.tick; // unreadable player: no pose tick, keep the last floor
    }
    if (l.valid) {
        sst_net_send_pose(&l.pose);
        // Newest genuine local skeleton recovered by the renderer (absent until Link models load).
        static uint64_t rig_sent_ms;
        if (now - rig_sent_ms >= 66) { // ~15 Hz; receivers interpolate between skeleton ticks
            uint8_t rig[2][SST_RIG_SEGMENT_MAX];
            size_t sizes[2];
            unsigned segments = sst_rig_local_packets(rig, sizes);
            // A frame drawn before the last SCENE (old area or player instance) is never sent after it.
            if (segments && !sst_rig_packet_since(rig[0], sizes[0], g_rig_floor)) segments = 0;
            for (unsigned i = 0; i < segments; i++) sst_net_send_skeleton(rig[i], sizes[i]);
            if (segments) rig_sent_ms = now;
        }
    }
}

bool sst_game_hide_peers_in_events(void) {
    const char *on = getenv("SST_HIDE_PEERS_IN_EVENTS");
    return g_sst.hide_peers_in_events || (on && on[0] && strcmp(on, "0"));
}

const char *sst_game_env_override(const char *name) {
    const char *e = name ? getenv(name) : NULL;
    return e && e[0] ? name : NULL;
}

bool sst_game_env_switch(const char *name, bool setting) {
    const char *e = name ? getenv(name) : NULL;
    if (!e || !e[0]) return setting;
    return e[0] == '1' && !e[1];
}

bool sst_game_enemy_anim(void) { return sst_game_env_switch("SST_ENEMY_ANIM", g_sst.sync_enemy_anim); }
bool sst_game_enemy_anim_rate(void) { return sst_game_env_switch("SST_ENEMY_RATE", g_sst.sync_enemy_anim_rate); }

bool sst_settings_load(const char *key, const char *val) {
    if (strncmp(key, "sst_", 4)) return false;
    key += 4;
    if (!strcmp(key, "name")) sst_utf8_copy(g_sst.name, sizeof g_sst.name, val);
    else if (!strcmp(key, "room")) sst_utf8_copy(g_sst.room, sizeof g_sst.room, val);
    else if (!strcmp(key, "team")) sst_utf8_copy(g_sst.team, sizeof g_sst.team, val);
    else if (!strcmp(key, "server")) sst_utf8_copy(g_sst.server, sizeof g_sst.server, val);
    else if (!strcmp(key, "auto_reconnect")) g_sst.auto_reconnect = atoi(val) != 0;
    else if (!strcmp(key, "use_udp")) g_sst.use_udp = atoi(val) != 0;
    else if (!strcmp(key, "show_names")) g_sst.show_names = atoi(val) != 0;
    else if (!strcmp(key, "show_avatars")) g_sst.show_avatars = atoi(val) != 0;
    else if (!strcmp(key, "sync_progress")) g_sst.sync_progress = atoi(val) != 0;
    else if (!strcmp(key, "sync_enemies")) g_sst.sync_enemies = atoi(val) != 0;
    else if (!strcmp(key, "sync_enemy_motion")) g_sst.sync_enemy_motion = atoi(val) != 0;
    else if (!strcmp(key, "sync_props")) g_sst.sync_props = atoi(val) != 0;
    else if (!strcmp(key, "sync_pickups")) g_sst.sync_pickups = atoi(val) != 0;
    else if (!strcmp(key, "show_notices")) g_sst.show_notices = atoi(val) != 0;
    else if (!strcmp(key, "hide_peers_in_events")) g_sst.hide_peers_in_events = atoi(val) != 0;
    else if (!strcmp(key, "save_bind")) g_sst.save_bind = atoi(val) != 0;
    else if (!strcmp(key, "settings_version")) g_sst.load_saw_version = atoi(val) >= SST_SETTINGS_VERSION;
    else if (!strcmp(key, "sync_enemy_anim")) g_sst.load_anim_off = !(g_sst.sync_enemy_anim = atoi(val) != 0);
    else if (!strcmp(key, "sync_enemy_anim_rate")) g_sst.sync_enemy_anim_rate = atoi(val) != 0;
    else if (!strcmp(key, "host_port")) {
        long port = strtol(val, NULL, 10);
        if (port > 0 && port <= 65535) g_sst.host_port = (uint16_t)port;
    }
    return true;
}

void sst_settings_loaded(void) {
    // Files from before version 1 wrote sst_sync_enemy_anim = 0 as the old default whether or not the
    // player chose it: turn it on. The next save writes the version, so a later explicit 0 is kept.
    if (g_sst.load_anim_off && !g_sst.load_saw_version) g_sst.sync_enemy_anim = true;
    g_sst.load_saw_version = g_sst.load_anim_off = false;
}

void sst_settings_save(FILE *f) {
    fprintf(f, "sst_settings_version = %d\n", SST_SETTINGS_VERSION);
    fprintf(f, "sst_name = %s\nsst_room = %s\nsst_team = %s\nsst_server = %s\n", g_sst.name, g_sst.room, g_sst.team,
            g_sst.server);
    fprintf(f, "sst_auto_reconnect = %d\nsst_show_names = %d\n", g_sst.auto_reconnect, g_sst.show_names);
    fprintf(f, "sst_host_port = %u\n", g_sst.host_port);
    fprintf(f, "sst_use_udp = %d\n", g_sst.use_udp);
    fprintf(f, "sst_show_avatars = %d\n", g_sst.show_avatars);
    fprintf(f, "sst_sync_progress = %d\nsst_sync_enemies = %d\n", g_sst.sync_progress, g_sst.sync_enemies);
    fprintf(f, "sst_sync_enemy_motion = %d\n", g_sst.sync_enemy_motion);
    fprintf(f, "sst_sync_props = %d\n", g_sst.sync_props);
    fprintf(f, "sst_sync_pickups = %d\n", g_sst.sync_pickups);
    fprintf(f, "sst_show_notices = %d\n", g_sst.show_notices);
    fprintf(f, "sst_hide_peers_in_events = %d\n", g_sst.hide_peers_in_events);
    fprintf(f, "sst_save_bind = %d\n", g_sst.save_bind);
    fprintf(f, "sst_sync_enemy_anim = %d\nsst_sync_enemy_anim_rate = %d\n", g_sst.sync_enemy_anim, g_sst.sync_enemy_anim_rate);
}
