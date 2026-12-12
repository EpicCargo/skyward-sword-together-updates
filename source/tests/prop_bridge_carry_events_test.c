// COOP-REMAINING item 5: every way a carry can end other than an ordinary put-down, on the actual
// bridge. Carrier side: the bridge paused by an event/menu, the bindings wiped while the ledger
// still holds (boss/trial latch), a same-area reload. Observer side: a THROW stream that ends
// with no PLACE or BREAK (the thrower disconnected, left or paused mid-flight).
// Synthetic arena and transport stubs only: no game, sockets or GPU.
#include <stdint.h>
static uint64_t deleted_actor; static unsigned delete_requests;
#define SST_PROP_BRIDGE_DELETE(c, a) ((void)(c), deleted_actor = (a), delete_requests++)
#define main presentation_fixture_main
#include "prop_bridge_presentation_test.c"
#undef main

static uint64_t backlink;
static void hold(void) {
    backlink = arena_lo + 0x7000;
    put64(player+0x1b90,actor); w32(actor+0x358,1); w32(actor+0x2e4,1);
    put64(actor+0x2d0,player); put64(actor+0x2d8,backlink); put64(backlink+0x10,actor);
    actual_pose(10,101.5f,20);
}
// Any native release that leaves the object at rest: put-down, damage knockback, a bomb blast,
// a ledge grab or entering water all end in the same unlinked Wait state.
static void release_at(float x, float y, float z) {
    put64(player+0x1b90,0); put64(actor+0x2d0,0); put64(actor+0x2d8,0);
    put64(backlink+0x10,0); w32(actor+0x358,0); w32(actor+0x2e4,0);
    actual_pose(x,y,z);
}
static void unlink_actor(void) { put64(player+0x18+8,0); } // the actor left the native tree
static void pause_tick(void) { prop_tick(local, local.player_instance, false, true); }  // event, menu or pause
static void latch_tick(void) { prop_tick(local, local.player_instance, false, false); } // boss/trial latch
static void local_carry(const SstPropNativeDescriptor *d) {
    setup(d); hold(); now_ms = 1010; execute();
    assert(sends == 1 && captured.phase == SST_PROP_CARRY && prop_binding(actor)->local_held);
}
static void event_at(uint16_t from, uint32_t sequence, SstPropPhase phase, float x, float y, float z) {
    pending_event = (SstProp){.scene=area, .key=prop_binding(actor)->key, .from=from,
        .presence_generation=from ? remote_presence : 0, .sequence=sequence, .pose_tick=100,
        .phase=phase, .received_ms=now_ms, .origin={100,1.5f,-100}, .pos={x,y,z},
        .matrix={1,0,0,x,0,1,0,y,0,0,1,z}};
    assert(sst_prop_event_valid(&pending_event)); have_pending_event = true; tick();
}
static void remote_carry_presented(const SstPropNativeDescriptor *d) {
    setup(d); execute(); now_ms = 1101; execute(); assert(prop_binding(actor)->rest.ready);
    now_ms = 1102; send_remote(1, SST_PROP_CARRY); execute();
    expect_position(1000,101.5f,-1000); assert(prop_binding(actor)->remote_held);
}
static void remote_throw_presented(const SstPropNativeDescriptor *d) {
    remote_carry_presented(d);
    now_ms = 1150; event_at(2, 2, SST_PROP_THROW, 300, 50, -300); execute();
    expect_position(300,50,-300); expect_unheld();
    now_ms = 1183; event_at(2, 3, SST_PROP_THROW, 320, 40, -320); execute();
    expect_position(320,40,-320);
}

// ---- carrier: bridge paused (cutscene/event start, item pouch, map, pause menu) ----
// 1: nothing is sent while paused; an object released during the pause is announced on resume.
static void pause_release_announced(const SstPropNativeDescriptor *d) {
    local_carry(d); uint32_t carry = captured.sequence;
    pause_tick(); now_ms = 1050; execute(); now_ms = 1500; pause_tick(); execute();
    release_at(12,1.5f,22); now_ms = 2000; pause_tick(); execute();
    assert(sends == 1 && !event_sends); // peers park on the 1.5 s CARRY expiry meanwhile
    now_ms = 3000; tick(); execute(); now_ms = 3100; execute(); // the PLACE budget is shared across runs
    assert(sends == 2 && captured.phase == SST_PROP_PLACE && (int32_t)(captured.sequence - carry) > 0);
    assert(captured.pos[0] == 12 && captured.pos[2] == 22 && !event_sends);
    printf("profile%u: release during a pause is announced as PLACE on resume PASS\n", d->profile);
}
// 2: still in hand after the pause: the CARRY stream simply resumes.
static void pause_keeps_carry(const SstPropNativeDescriptor *d) {
    local_carry(d); uint32_t carry = captured.sequence;
    pause_tick(); now_ms = 2500; pause_tick(); execute(); assert(sends == 1 && !event_sends);
    now_ms = 3000; tick(); execute();
    assert(sends == 2 && captured.phase == SST_PROP_CARRY && (int32_t)(captured.sequence - carry) > 0);
    assert(!event_sends && !sst_prop_lifecycle_stats.reclaimed);
    printf("profile%u: carry held through a pause resumes its CARRY stream PASS\n", d->profile);
}
// 3: the held actor is gone when the pause ends (the event consumed it): one BREAK.
static void pause_actor_gone(const SstPropNativeDescriptor *d) {
    local_carry(d); uint32_t carry = captured.sequence;
    pause_tick(); unlink_actor(); now_ms = 2500; pause_tick(); assert(!event_sends);
    now_ms = 3000; tick();
    assert(event_sends == 1 && captured_event.phase == SST_PROP_BREAK && sst_prop_lifecycle_stats.breaks_sent == 1);
    assert((int32_t)(captured_event.sequence - carry) > 0);
    now_ms = 3100; tick(); assert(event_sends == 1 && sends == 1);
    printf("profile%u: held actor gone after a pause sends one BREAK PASS\n", d->profile);
}
// 4: the event ends in another area (cutscene warp, save-statue or sky transition): exactly one
// DROP for the old area, sent from the paused tick or from the render thread, whichever is first.
static void pause_leave_drops_once(const SstPropNativeDescriptor *d) {
    local_carry(d); SstProp carry = captured;
    pause_tick(); now_ms = 2500; local.scene.room = 2; local.pose.tick = 104; pause_tick();
    assert(event_sends == 1 && captured_event.phase == SST_PROP_DROP && captured_event.pose_tick == 104);
    assert(sst_world_same_area(&captured_event.scene, &area) && captured_event.sequence == carry.sequence + 1);
    prop_scene_leaving(&local.scene); pause_tick(); now_ms = 2600; tick();
    assert(event_sends == 1 && sends == 1);
    finish(); local_carry(d);
    pause_tick(); SstScene next = area; next.room = 2; prop_scene_leaving(&next);
    local.scene = next; pause_tick(); tick();
    assert(event_sends == 1 && captured_event.phase == SST_PROP_DROP && sends == 1);
    printf("profile%u: leaving the area out of a pause sends exactly one DROP PASS\n", d->profile);
}

// ---- carrier: bindings wiped while the ledger still holds (boss/trial latch) ----
// 5: released inside the window: the release is still announced.
static void wipe_release_announced(const SstPropNativeDescriptor *d) {
    local_carry(d); uint32_t carry = captured.sequence;
    now_ms = 1050; latch_tick(); assert(!prop_binding(actor));
    release_at(12,1.5f,22); now_ms = 1100; latch_tick(); execute(); assert(sends == 1);
    now_ms = 1200; tick(); assert(sst_prop_lifecycle_stats.reclaimed == 1);
    execute(); now_ms = 1300; execute();
    assert(sends == 2 && captured.phase == SST_PROP_PLACE && (int32_t)(captured.sequence - carry) > 0);
    assert(captured.pos[0] == 12 && captured.pos[2] == 22 && !event_sends);
    // The ledger is settled: a later departure sends no DROP for it.
    SstScene next = area; next.room = 2; prop_scene_leaving(&next); assert(!event_sends);
    printf("profile%u: release while the bindings were wiped is announced as PLACE PASS\n", d->profile);
}
// 6: still in hand after the window: one reclaim, then the CARRY stream continues.
static void wipe_keeps_carry(const SstPropNativeDescriptor *d) {
    local_carry(d); uint32_t carry = captured.sequence;
    now_ms = 1050; latch_tick(); now_ms = 1200; tick(); execute();
    assert(sends == 2 && captured.phase == SST_PROP_CARRY && (int32_t)(captured.sequence - carry) > 0);
    now_ms = 1250; tick(); execute();
    assert(sends == 3 && sst_prop_lifecycle_stats.reclaimed == 1 && !event_sends);
    printf("profile%u: carry held across a binding wipe continues PASS\n", d->profile);
}
// 7: the actor is gone after the window and nobody saw why: one DROP (re-rest), never a BREAK.
static void wipe_actor_gone_drops(const SstPropNativeDescriptor *d) {
    local_carry(d); SstProp carry = captured;
    now_ms = 1050; latch_tick(); unlink_actor(); local.pose.tick = 103;
    now_ms = 1200; tick();
    assert(event_sends == 1 && captured_event.phase == SST_PROP_DROP && captured_event.pose_tick == 103);
    assert((int32_t)(captured_event.sequence - carry.sequence) > 0 && sst_prop_key_equal(&captured_event.key, &carry.key));
    assert(!sst_prop_lifecycle_stats.breaks_sent && sst_prop_lifecycle_stats.drops_sent == 1);
    now_ms = 1300; tick(); SstScene next = area; next.room = 2; prop_scene_leaving(&next);
    assert(event_sends == 1 && sends == 1);
    printf("profile%u: held actor gone after a binding wipe sends one DROP PASS\n", d->profile);
}
// 8: same area, new player instance (void-out respawn, save reload) seen by the game thread
// before the render thread's SCENE: one DROP, and the respawned pot is not taken for the old one.
static void reload_releases_once(const SstPropNativeDescriptor *d) {
    local_carry(d); SstProp carry = captured;
    release_at(10,1.5f,20); w32(actor+8,43); // the respawned pot: a new actor instance at home
    local.player_instance = 2; local.pose.tick = 105; now_ms = 1200; prop_tick(local, 2, true, false);
    assert(event_sends == 1 && captured_event.phase == SST_PROP_DROP && captured_event.sequence == carry.sequence + 1);
    execute(); now_ms = 1800; prop_tick(local, 2, true, false); execute();
    assert(sends == 1 && !sst_prop_lifecycle_stats.reclaimed);
    static const SstScene reloaded; prop_scene_leaving(&reloaded); assert(event_sends == 1);
    printf("profile%u: same-area reload sends one DROP and reclaims nothing PASS\n", d->profile);
}

// 9: a teammate lifted the parked object during the window: the old claim ends silently. No
// PLACE or DROP of ours may move the teammate's object, and their carry is presented here.
static void wipe_superseded(const SstPropNativeDescriptor *d) {
    local_carry(d);
    now_ms = 1050; latch_tick(); release_at(10,1.5f,20); now_ms = 1100; latch_tick();
    now_ms = 1200; tick(); assert(sst_prop_lifecycle_stats.reclaimed == 1);
    send_remote(1, SST_PROP_CARRY); execute();            // teammate's CARRY is in state: our PLACE is refused
    now_ms = 1233; send_remote(2, SST_PROP_CARRY);        // next tick: the claim ends
    assert(sends == 1 && sst_prop_lifecycle_stats.reclaimed == 1);
    execute(); now_ms = 1340; send_remote(3, SST_PROP_CARRY); execute();
    now_ms = 1341; send_remote(4, SST_PROP_CARRY); execute();
    expect_position(1000,101.5f,-1000); assert(prop_binding(actor)->remote_held);
    SstScene next = area; next.room = 2; prop_scene_leaving(&next);
    assert(sends == 1 && !event_sends);
    printf("profile%u: claim superseded by a teammate ends silently PASS\n", d->profile);
}

// ---- observer: a THROW stream that ends without PLACE or BREAK ----
// 10: the thrower disconnects (or leaves the roster) mid-flight: the object returns to its
// pre-lift floor, once, instead of staying at the last flight sample.
static void throw_orphan_disconnect(const SstPropNativeDescriptor *d) {
    remote_throw_presented(d);
    now_ms = 1200; remote_connected = false; tick(); execute();
    expect_position(10,1.5f,20); expect_unheld();
    assert(!prop_binding(actor)->remote_held && sst_prop_presentation_stats.parked_presented == 1);
    unsigned before = original_calls; now_ms = 1250; execute();
    assert(original_calls == before + 1 && sst_prop_presentation_stats.parked_presented == 1);
    printf("profile%u: thrower disconnect mid-flight re-rests the object once PASS\n", d->profile);
}
// 11: the thrower leaves the area mid-flight: its DROP re-rests the object.
static void throw_orphan_drop(const SstPropNativeDescriptor *d) {
    remote_throw_presented(d);
    now_ms = 1200; event_at(2, 4, SST_PROP_DROP, 320, 40, -320); execute();
    expect_position(10,1.5f,20); expect_unheld();
    assert(!prop_binding(actor)->remote_held && sst_prop_lifecycle_stats.drop_presented == 1);
    unsigned before = original_calls; now_ms = 1250; execute(); assert(original_calls == before + 1);
    printf("profile%u: DROP after a THROW re-rests the object PASS\n", d->profile);
}
// 12: the stream just stops (the thrower paused or stalled): parked when the last sample expires.
static void throw_orphan_expiry(const SstPropNativeDescriptor *d) {
    remote_throw_presented(d);
    now_ms = 1183 + SST_PROP_FRESH_MS; tick(); execute(); expect_position(320,40,-320);
    now_ms = 1184 + SST_PROP_FRESH_MS; tick(); execute();
    expect_position(10,1.5f,20); assert(sst_prop_presentation_stats.parked_presented == 1);
    printf("profile%u: THROW stream expiry re-rests the object PASS\n", d->profile);
}
// 13: the ordinary endings are unchanged: PLACE lands the object and forgets the old floor;
// BREAK deletes the copy.
static void throw_normal_endings(const SstPropNativeDescriptor *d) {
    remote_throw_presented(d);
    now_ms = 1200; send_remote(4, SST_PROP_PLACE); execute();
    expect_position(500,1.5f,600);
    assert(!prop_binding(actor)->remote_held && !prop_binding(actor)->rest.ready);
    now_ms = 1250; remote_connected = false; tick(); execute(); expect_position(500,1.5f,600);
    assert(!sst_prop_presentation_stats.parked_presented);
    finish(); remote_throw_presented(d);
    unsigned before = delete_requests;
    now_ms = 1200; event_at(2, 4, SST_PROP_BREAK, 320, 40, -320); execute();
    assert(delete_requests == before + 1 && deleted_actor == actor);
    printf("profile%u: THROW ending in PLACE or BREAK is unchanged PASS\n", d->profile);
}
// 14: a flight this observer joined without a stationary floor sample has nothing to return to.
static void throw_without_floor(const SstPropNativeDescriptor *d) {
    setup(d); now_ms = 1001; event_at(2, 1, SST_PROP_THROW, 300, 50, -300); execute();
    expect_position(300,50,-300); assert(!prop_binding(actor)->remote_held);
    now_ms = 1050; remote_connected = false; tick(); execute();
    expect_position(300,50,-300); assert(!sst_prop_presentation_stats.parked_presented);
    printf("profile%u: THROW with no floor sample is left to native simulation PASS\n", d->profile);
}

int main(int argc, char **argv) {
    unsigned mode = argc > 1 ? (unsigned)atoi(argv[1]) : 0;
    void (*cases[])(const SstPropNativeDescriptor *) = {pause_release_announced, pause_keeps_carry,
        pause_actor_gone, pause_leave_drops_once, wipe_release_announced, wipe_keeps_carry,
        wipe_actor_gone_drops, reload_releases_once, wipe_superseded, throw_orphan_disconnect, throw_orphan_drop,
        throw_orphan_expiry, throw_normal_endings, throw_without_floor};
    const unsigned count = sizeof cases / sizeof cases[0];
    for (unsigned c = 1; c <= count; c++) {
        if (mode && mode != c) continue;
        for (unsigned i = 0; i < SST_PROP_NATIVE_ADAPTERS; i++) {
            memset(&sst_prop_lifecycle_stats, 0, sizeof sst_prop_lifecycle_stats);
            cases[c-1](&sst_prop_native_descriptors[i]); finish();
        }
    }
    puts("Actual bridge carry-event CPU checks PASS; synthetic arena/transport only, no game/GPU acceptance.");
    return 0;
}
