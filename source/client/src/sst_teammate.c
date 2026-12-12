// See sst_teammate.h.
#include "sst_teammate.h"
#include "sst_destinations.h"
#include "sst_world.h"

#include <math.h>
#include <string.h>

static bool scene_known(const SstScene *s) {
    return s && s->stage[0] && memchr(s->stage, 0, sizeof s->stage);
}
static bool same_area(const SstScene *a, const SstScene *b) {
    return scene_known(a) && scene_known(b) && !strcmp(a->stage, b->stage) &&
           a->room == b->room && a->layer == b->layer;
}
static bool pos_ok(const float p[3]) {
    for (int i = 0; i < 3; i++) if (!isfinite(p[i]) || fabsf(p[i]) > 1e6f) return false;
    return true;
}

SstTeammateView sst_teammate_view(const SstPlayer *p, bool online, const SstScene *local_scene,
                                  const float local_pos[3], uint64_t now) {
    SstTeammateView v = {.status = SST_TEAMMATE_NOT_IN_GAME};
    if (!online || !p || !p->active) { v.status = SST_TEAMMATE_LINK_DOWN; return v; }
    if (!scene_known(&p->scene)) return v;
    const char *stage = p->scene.stage;
    v.same_area = same_area(&p->scene, local_scene);
    if (!v.same_area) {
        // The host streams poses only within an area, so any pose held is old. Use the area:
        // catalogued boss arenas only (B-prefixed springs and crest rooms are not fights).
        const SstDestinationZone *z = sst_destination_room_zone_find(stage, p->scene.room);
        v.status = sst_world_trial_stage(stage) ? SST_TEAMMATE_TRIAL
                 : z && (z->flags & SST_DEST_BOSS_ARENA) ? SST_TEAMMATE_BOSS : SST_TEAMMATE_ELSEWHERE;
        return v;
    }
    if (!p->has_pose || now < p->pose_time_ms || now - p->pose_time_ms > SST_TEAMMATE_SILENT_MS) {
        v.status = SST_TEAMMATE_SILENT;
        return v;
    }
    const SstPose *q = &p->pose;
    if (local_pos && pos_ok(local_pos) && pos_ok(q->pos)) {
        float dx = q->pos[0] - local_pos[0], dy = q->pos[1] - local_pos[1], dz = q->pos[2] - local_pos[2];
        v.distance_m = sqrtf(dx * dx + dy * dy + dz * dz) / SST_TEAMMATE_UNITS_PER_M;
        v.has_distance = true;
    }
    if (q->max_health && !q->health) v.status = SST_TEAMMATE_DEFEATED;
    else if (q->equip_flags & 0x80) v.status = SST_TEAMMATE_BOSS;
    else if (sst_world_trial_stage(stage)) v.status = SST_TEAMMATE_TRIAL; // bit 6 is set stage-wide
    else if (q->equip_flags & 0x40) v.status = SST_TEAMMATE_EVENT;
    else if (q->equip_flags & SST_POSE_CONTEXT_MASK) v.status = SST_TEAMMATE_CARRYING;
    else v.status = SST_TEAMMATE_PLAYING;
    return v;
}

const char *sst_teammate_status_text(SstTeammateStatus s) {
    switch (s) {
    case SST_TEAMMATE_PLAYING: return "Playing";
    case SST_TEAMMATE_CARRYING: return "Carrying an object";
    case SST_TEAMMATE_EVENT: return "In a cutscene or menu";
    case SST_TEAMMATE_BOSS: return "Boss fight";
    case SST_TEAMMATE_TRIAL: return "Silent Realm trial";
    case SST_TEAMMATE_DEFEATED: return "Defeated";
    case SST_TEAMMATE_SILENT: return "No updates (reconnecting or loading)";
    case SST_TEAMMATE_ELSEWHERE: return "In another area";
    case SST_TEAMMATE_NOT_IN_GAME: return "Not in game";
    case SST_TEAMMATE_LINK_DOWN: return "Your link is reconnecting";
    }
    return "Unknown";
}
