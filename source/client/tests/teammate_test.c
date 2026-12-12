// Teammate status/distance derivation for the Multiplayer tab (sst_teammate.c).
#include "../src/sst_teammate.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static SstScene area(const char *name, uint8_t room, uint8_t layer) {
    SstScene s = {.room = room, .layer = layer};
    snprintf(s.stage, sizeof s.stage, "%s", name);
    return s;
}
static SstPlayer mate(void) {
    SstPlayer p = {.active = true, .id = 2, .has_pose = true, .pose_time_ms = 10000};
    p.scene = area("F000", 0, 0);
    p.pose = (SstPose){.pos = {300, 0, 400}, .health = 24, .max_health = 24};
    return p;
}

static void same_area_status(void) {
    SstScene here = area("F000", 0, 0);
    float at[3] = {0, 0, 0};
    SstPlayer p = mate();
    SstTeammateView v = sst_teammate_view(&p, true, &here, at, 10100);
    assert(v.status == SST_TEAMMATE_PLAYING && v.same_area && v.has_distance);
    assert(fabsf(v.distance_m - 5.0f) < 1e-4f); // 500 units
    // Entrance differences are the same area; layer differences are not.
    here.entrance = 7;
    assert(sst_teammate_view(&p, true, &here, at, 10100).same_area);
    // Carry context bits (small pot or an unsupported big carry).
    p.pose.equip_flags = SST_POSE_CONTEXT_SMALL_CARRY | 0x20 | 0x01;
    assert(sst_teammate_view(&p, true, &here, at, 10100).status == SST_TEAMMATE_CARRYING);
    p.pose.equip_flags = SST_POSE_CONTEXT_UNSUPPORTED;
    assert(sst_teammate_view(&p, true, &here, at, 10100).status == SST_TEAMMATE_CARRYING);
    // Bit 6 (cutscene, dialogue, map/inventory) wins over carrying; bit 7 (boss) over both.
    p.pose.equip_flags = SST_POSE_CONTEXT_SMALL_CARRY | 0x40;
    assert(sst_teammate_view(&p, true, &here, at, 10100).status == SST_TEAMMATE_EVENT);
    p.pose.equip_flags = 0xc0;
    assert(sst_teammate_view(&p, true, &here, at, 10100).status == SST_TEAMMATE_BOSS);
    // Health 0 is shown as defeated whatever the flags say.
    p.pose.health = 0;
    assert(sst_teammate_view(&p, true, &here, at, 10100).status == SST_TEAMMATE_DEFEATED);
    // A Silent Realm sets bit 6 for the whole stage: report the trial, not a cutscene.
    p = mate(); p.scene = area("S100", 0, 0); here = p.scene; p.pose.equip_flags = 0x40;
    assert(sst_teammate_view(&p, true, &here, at, 10100).status == SST_TEAMMATE_TRIAL);
    // Distance needs your own position; status still works without it.
    p = mate(); here = p.scene;
    SstTeammateView nopos = sst_teammate_view(&p, true, &here, NULL, 10100);
    assert(nopos.status == SST_TEAMMATE_PLAYING && !nopos.has_distance);
    p.pose.pos[0] = NAN;
    assert(!sst_teammate_view(&p, true, &here, at, 10100).has_distance);
    puts("  same-area status and distance: ok");
}

static void silence_and_link(void) {
    SstScene here = area("F000", 0, 0);
    SstPlayer p = mate();
    // Poses stop (dropped link not yet timed out, reconnect, long load): flagged after 3 s.
    assert(sst_teammate_view(&p, true, &here, NULL, 10000 + SST_TEAMMATE_SILENT_MS).status == SST_TEAMMATE_PLAYING);
    SstTeammateView v = sst_teammate_view(&p, true, &here, NULL, 10001 + SST_TEAMMATE_SILENT_MS);
    assert(v.status == SST_TEAMMATE_SILENT && !v.has_distance);
    p.has_pose = false;
    assert(sst_teammate_view(&p, true, &here, NULL, 10100).status == SST_TEAMMATE_SILENT);
    p = mate(); // receive time in the future (clock step): treat as silent, never as fresh
    assert(sst_teammate_view(&p, true, &here, NULL, 9000).status == SST_TEAMMATE_SILENT);
    // Your own link down: every row says so, whatever the cached state.
    assert(sst_teammate_view(&p, false, &here, NULL, 10100).status == SST_TEAMMATE_LINK_DOWN);
    p.active = false;
    assert(sst_teammate_view(&p, true, &here, NULL, 10100).status == SST_TEAMMATE_LINK_DOWN);
    assert(sst_teammate_view(NULL, true, &here, NULL, 10100).status == SST_TEAMMATE_LINK_DOWN);
    puts("  silent teammate and link down: ok");
}

static void other_areas(void) {
    SstScene here = area("F000", 0, 0);
    SstPlayer p = mate();
    // Another room or layer: poses are area scoped, so an old pose's flags are ignored.
    p.scene = area("F000", 0, 1); p.pose.equip_flags = 0x40;
    SstTeammateView v = sst_teammate_view(&p, true, &here, (float[]){0, 0, 0}, 10100);
    assert(v.status == SST_TEAMMATE_ELSEWHERE && !v.same_area && !v.has_distance);
    p.scene = area("F001r", 3, 0);
    assert(sst_teammate_view(&p, true, &here, NULL, 10100).status == SST_TEAMMATE_ELSEWHERE);
    p.scene = area("S200", 0, 2);
    assert(sst_teammate_view(&p, true, &here, NULL, 10100).status == SST_TEAMMATE_TRIAL);
    p.scene = area("B201", 0, 0);
    assert(sst_teammate_view(&p, true, &here, NULL, 10100).status == SST_TEAMMATE_BOSS);
    // B-prefixed rooms that are not arenas (Skyview Spring, crest rooms) are not "Boss fight".
    p.scene = area("B100_1", 0, 0);
    assert(sst_teammate_view(&p, true, &here, NULL, 10100).status == SST_TEAMMATE_ELSEWHERE);
    p.scene = area("B201_1", 0, 0);
    assert(sst_teammate_view(&p, true, &here, NULL, 10100).status == SST_TEAMMATE_ELSEWHERE);
    // You are not in gameplay (title, loading): nobody is "same area".
    p.scene = here;
    assert(sst_teammate_view(&p, true, NULL, NULL, 10100).status == SST_TEAMMATE_ELSEWHERE);
    // Teammate has no area yet, or a stage field with no terminator.
    p.scene = (SstScene){0};
    assert(sst_teammate_view(&p, true, &here, NULL, 10100).status == SST_TEAMMATE_NOT_IN_GAME);
    memset(p.scene.stage, 'F', sizeof p.scene.stage);
    assert(sst_teammate_view(&p, true, &here, NULL, 10100).status == SST_TEAMMATE_NOT_IN_GAME);
    puts("  other areas: ok");
}

static void texts(void) {
    for (int s = SST_TEAMMATE_PLAYING; s <= SST_TEAMMATE_LINK_DOWN; s++) {
        const char *t = sst_teammate_status_text((SstTeammateStatus)s);
        assert(t && *t && strcmp(t, "Unknown"));
        for (int o = SST_TEAMMATE_PLAYING; o < s; o++)
            assert(strcmp(t, sst_teammate_status_text((SstTeammateStatus)o)));
    }
    assert(!strcmp(sst_teammate_status_text((SstTeammateStatus)99), "Unknown"));
    assert(!strcmp(sst_teammate_status_text(SST_TEAMMATE_EVENT), "In a cutscene or menu"));
}

int main(void) {
    printf("teammate tests:\n");
    same_area_status();
    silence_and_link();
    other_areas();
    texts();
    puts("teammate: status, distance and area-scope rules passed");
    return 0;
}
