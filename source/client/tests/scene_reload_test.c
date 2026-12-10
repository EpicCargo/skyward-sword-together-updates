// SCENE must be re-announced on a same-area reload (death/continue, recovery reload):
// the host releases held props and peers reset the avatar only on SCENE.
#include "../src/sst_game.h"
#include "../src/sst_props.h"
#include <stdio.h>
#include <string.h>

static unsigned checks, failures;
#define CHECK(label, condition) do { checks++; if (!(condition)) { failures++; fprintf(stderr, "FAIL %s\n", label); } } while (0)

static SstLocal local(const char *stage, uint8_t room, uint8_t entrance, uint32_t instance, bool valid) {
    SstLocal l = {.valid = valid, .player_instance = valid ? instance : 0};
    if (valid) { snprintf(l.scene.stage, sizeof l.scene.stage, "%s", stage); l.scene.room = room; l.scene.layer = 1; l.scene.entrance = entrance; }
    return l;
}

static SstProp carry(unsigned id, SstPropPhase phase, uint32_t sequence) {
    SstProp p = {.scene = {.stage = "F001r", .room = 1, .layer = 1, .entrance = 5},
        .key = {.placed_id = (uint16_t)id, .profile = SST_PROP_PROFILE, .params = 0xffffff8fu, .room = 1, .layer = 1},
        .sequence = sequence, .pose_tick = 10, .phase = phase,
        .matrix = {1, 0, 0, 5, 0, 1, 0, 100, 0, 0, 1, 5}, .pos = {5, 100, 5}};
    return p;
}

// A death/continue reload in the same area restarts every native object: the carrier must
// DROP before SCENE (as for a room change) and must not keep the old acquisition, or a
// delayed pre-reload REVOKE could make Link put down a pot it lifted again after respawn.
static void reload_drops_carry(void) {
    SstSceneAnnounce last = {0};
    SstLocal a = local("F001r", 1, 5, 17, true), respawn = local("F001r", 1, 5, 18, true);
    SstLocal moved = local("F002", 4, 1, 18, true), gap = local("", 0, 0, 0, false);
    SstSceneAnnounce before = last;
    CHECK("first area is not a reload", sst_game_scene_announce(&last, &a) && !sst_game_scene_reloaded(&before, &a));
    before = last;
    CHECK("steady frame is not a reload", !sst_game_scene_reloaded(&before, &a));
    CHECK("same-area new instance is a reload", sst_game_scene_reloaded(&before, &respawn));
    SstLocal other_entrance = local("F001r", 1, 9, 18, true);
    CHECK("same area at another arrival is a reload", sst_game_scene_reloaded(&before, &other_entrance));
    CHECK("another area is a normal leave", !sst_game_scene_reloaded(&before, &moved));
    CHECK("an unreadable gap is not a reload", !sst_game_scene_reloaded(&before, &gap));

    SstPropLocal ledger = {0}; SstProp drops[SST_PROP_LOCAL];
    SstProp lift = carry(12, SST_PROP_CARRY, 5);
    CHECK("carry recorded", sst_prop_local_outgoing(&ledger, &lift));
    const SstScene *next = sst_game_scene_leave_next(&before, &respawn);
    size_t n = sst_prop_local_leave(&ledger, next, drops, SST_PROP_LOCAL);
    CHECK("reload drops the held pot before SCENE", n == 1 && drops[0].phase == SST_PROP_DROP &&
          drops[0].sequence == 6 && !strcmp(drops[0].scene.stage, "F001r") && sst_prop_event_valid(&drops[0]));
    SstProp relift = carry(12, SST_PROP_CARRY, 20);
    CHECK("re-lift after respawn recorded", sst_prop_local_outgoing(&ledger, &relift));
    SstProp stale = carry(12, SST_PROP_REVOKE, 5); stale.holder = 1;
    CHECK("pre-reload revoke cannot cancel the new lift", !sst_prop_local_revoke(&ledger, &stale, 3));
    // Revoked (lost a contested lift) and reloaded before the native put-down: without the
    // reset the surviving revoked track refuses the respawned player's next CARRY of that pot.
    SstPropLocal lost = {0}; SstProp mine = carry(30, SST_PROP_CARRY, 40);
    CHECK("contested carry recorded", sst_prop_local_outgoing(&lost, &mine));
    SstProp revoke = carry(30, SST_PROP_REVOKE, 40); revoke.holder = 1;
    CHECK("host revoke accepted", sst_prop_local_revoke(&lost, &revoke, 3));
    SstPropLocal kept = lost;
    CHECK("same-area leave keeps the revoked track", sst_prop_local_leave(&kept, &respawn.scene, drops, SST_PROP_LOCAL) == 0);
    SstProp again = carry(30, SST_PROP_CARRY, 50);
    CHECK("stale revoked track refuses the re-lift (the bug)", !sst_prop_local_outgoing(&kept, &again));
    CHECK("reload leave sends no DROP for a revoked hold",
          sst_prop_local_leave(&lost, sst_game_scene_leave_next(&before, &respawn), drops, SST_PROP_LOCAL) == 0);
    CHECK("respawned player's re-lift is sent", sst_prop_local_outgoing(&lost, &again));
    next = sst_game_scene_leave_next(&before, &moved);
    CHECK("room change passes the new area", next && !strcmp(next->stage, "F002"));
}

int main(void) {
    SstSceneAnnounce last = {0};
    SstLocal a = local("F001r", 1, 5, 17, true);
    CHECK("first valid area announces", sst_game_scene_announce(&last, &a));
    CHECK("steady frame is quiet", !sst_game_scene_announce(&last, &a));
    SstLocal respawn = local("F001r", 1, 5, 18, true);
    CHECK("same-area respawn with a new instance announces", sst_game_scene_announce(&last, &respawn));
    CHECK("respawned steady frame is quiet", !sst_game_scene_announce(&last, &respawn));
    SstLocal gap = local("", 0, 0, 0, false);
    CHECK("unreadable load gap announces once", sst_game_scene_announce(&last, &gap));
    CHECK("gap stays quiet", !sst_game_scene_announce(&last, &gap));
    SstLocal back = local("F001r", 1, 5, 19, true);
    CHECK("return after gap announces once", sst_game_scene_announce(&last, &back));
    CHECK("no duplicate after gap", !sst_game_scene_announce(&last, &back));
    SstLocal moved = local("F002", 4, 1, 19, true);
    CHECK("area change announces", sst_game_scene_announce(&last, &moved));
    SstLocal both = local("F001r", 1, 5, 20, true);
    CHECK("area and instance change announce once", sst_game_scene_announce(&last, &both) &&
          !sst_game_scene_announce(&last, &both));
    reload_drops_carry();
    printf("scene_reload_test: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
