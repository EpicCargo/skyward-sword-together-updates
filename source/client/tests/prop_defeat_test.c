// Local defeat while carrying: DROP once at health 0, no re-acquire while defeated, and the
// Continue reload (same-area leave with an empty next scene) must not send a second DROP.
#include "../src/sst_game.h"
#include "../src/sst_props.h"
#include <stdio.h>
#include <string.h>

static unsigned checks, failures;
#define CHECK(label, condition) do { checks++; if (!(condition)) { failures++; fprintf(stderr, "FAIL %s\n", label); } } while (0)

static SstProp event(unsigned id, SstPropPhase phase, uint32_t sequence) {
    SstProp p = {.scene = {.stage = "F001r", .room = 1, .layer = 1, .entrance = 5},
        .key = {.placed_id = (uint16_t)id, .profile = SST_PROP_PROFILE, .params = 0xffffff8fu, .room = 1, .layer = 1},
        .sequence = sequence, .pose_tick = 10, .phase = phase,
        .matrix = {1, 0, 0, 5, 0, 1, 0, 100, 0, 0, 1, 5}, .pos = {5, 100, 5}};
    return p;
}

static void edge(void) {
    SstPropDefeat d = {0};
    CHECK("alive does not fire", !sst_prop_defeat_step(&d, true, 12, 24));
    CHECK("unreadable 0/0 is not a defeat", !sst_prop_defeat_step(&d, true, 0, 0));
    CHECK("invalid frame is not a defeat", !sst_prop_defeat_step(&d, false, 0, 24));
    CHECK("health 0 fires", sst_prop_defeat_step(&d, true, 0, 24) && d.defeated);
    CHECK("fires once", !sst_prop_defeat_step(&d, true, 0, 24));
    CHECK("unreadable frame keeps the latch", !sst_prop_defeat_step(&d, false, 0, 0) && d.defeated);
    CHECK("still once after a gap", !sst_prop_defeat_step(&d, true, 0, 24));
    CHECK("health back re-arms", !sst_prop_defeat_step(&d, true, 24, 24) && !d.defeated);
    CHECK("a second defeat fires again", sst_prop_defeat_step(&d, true, 0, 24));
    CHECK("null is safe", !sst_prop_defeat_step(NULL, true, 0, 24) && sst_prop_defeat_allows(NULL, SST_PROP_CARRY));
}

static void release(void) {
    SstPropLocal ledger = {0}; SstPropDefeat d = {0}; SstProp drops[SST_PROP_LOCAL];
    CHECK("nothing held: no DROP", sst_prop_local_release(&ledger, drops, SST_PROP_LOCAL) == 0);
    SstProp lift = event(12, SST_PROP_CARRY, 5), held = event(12, SST_PROP_CARRY, 9);
    CHECK("carry recorded", sst_prop_local_outgoing(&ledger, &lift) && sst_prop_local_outgoing(&ledger, &held));
    // A second pot this client lost to a host REVOKE: its native put-down is pending; no DROP.
    SstProp other = event(30, SST_PROP_CARRY, 40), revoke = event(30, SST_PROP_REVOKE, 40);
    revoke.holder = 1;
    CHECK("contested carry recorded", sst_prop_local_outgoing(&ledger, &other));
    CHECK("revoke accepted", sst_prop_local_revoke(&ledger, &revoke, 3));

    CHECK("alive: CARRY allowed", sst_prop_defeat_allows(&d, SST_PROP_CARRY));
    CHECK("defeat fires", sst_prop_defeat_step(&d, true, 0, 24));
    size_t n = sst_prop_local_release(&ledger, drops, SST_PROP_LOCAL);
    CHECK("defeat drops only the held pot", n == 1 && drops[0].phase == SST_PROP_DROP &&
          drops[0].key.placed_id == 12 && drops[0].sequence == 10 && drops[0].holder == 0 &&
          drops[0].pos[1] == 100 && !strcmp(drops[0].scene.stage, "F001r") && sst_prop_event_valid(&drops[0]));
    CHECK("second release sends nothing", sst_prop_local_release(&ledger, drops, SST_PROP_LOCAL) == 0);
    CHECK("zero capacity sends nothing", sst_prop_local_release(&ledger, drops, 0) == 0);
    CHECK("ledger keeps its area", ledger.initialized && !strcmp(ledger.scene.stage, "F001r"));

    CHECK("defeated: CARRY refused", !sst_prop_defeat_allows(&d, SST_PROP_CARRY));
    CHECK("defeated: THROW refused", !sst_prop_defeat_allows(&d, SST_PROP_THROW));
    CHECK("defeated: PLACE of the released pot allowed", sst_prop_defeat_allows(&d, SST_PROP_PLACE));
    CHECK("defeated: BREAK allowed", sst_prop_defeat_allows(&d, SST_PROP_BREAK));
    SstProp place = event(12, SST_PROP_PLACE, 11);
    CHECK("untracked PLACE passes the ledger", sst_prop_local_outgoing(&ledger, &place));

    // Continue: same-area reload leave (empty next) must not send a second DROP.
    SstSceneAnnounce before = {0};
    SstLocal a = {.valid = true, .player_instance = 17, .scene = {.stage = "F001r", .room = 1, .layer = 1, .entrance = 5}};
    SstLocal respawn = a; respawn.player_instance = 18;
    sst_game_scene_announce(&before, &a);
    const SstScene *next = sst_game_scene_leave_next(&before, &respawn);
    CHECK("continue reload leaves no DROP", sst_prop_local_leave(&ledger, next, drops, SST_PROP_LOCAL) == 0);

    // Respawned with health: the latch re-arms and a re-lift is sent and tracked again.
    CHECK("respawn re-arms", !sst_prop_defeat_step(&d, true, 24, 24) && sst_prop_defeat_allows(&d, SST_PROP_CARRY));
    SstProp relift = event(12, SST_PROP_CARRY, 20);
    CHECK("re-lift sent", sst_prop_local_outgoing(&ledger, &relift));
    CHECK("re-lift drops on the next room change",
          sst_prop_local_leave(&ledger, &(SstScene){.stage = "F002", .room = 4, .layer = 1}, drops, SST_PROP_LOCAL) == 1 &&
          drops[0].sequence == 21);
}

// Without the defeat release the reload path is still the fallback (unchanged behavior).
static void reload_fallback(void) {
    SstPropLocal ledger = {0}; SstProp drops[SST_PROP_LOCAL];
    SstProp lift = event(7, SST_PROP_CARRY, 3);
    CHECK("carry recorded", sst_prop_local_outgoing(&ledger, &lift));
    CHECK("reload still drops when no defeat was seen",
          sst_prop_local_leave(&ledger, &(SstScene){0}, drops, SST_PROP_LOCAL) == 1 && drops[0].sequence == 4);
}

int main(void) {
    edge(); release(); reload_fallback();
    printf("prop defeat: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
