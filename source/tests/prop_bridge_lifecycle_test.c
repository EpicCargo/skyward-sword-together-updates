// Actual bridge wiring of the optional 0x36 object lifecycle (docs/object-sync-next.md):
// sender ledger/REVOKE, room-change DROP ordering, and DROP/BREAK/host-snapshot presentation.
// Synthetic arena and transport stubs only: no game, sockets or GPU. Throw detection, flight,
// native break is a counted deleteRequest stand-in, the revoked loser's native put-down a counted call.
#include <stdint.h>
static uint64_t deleted_actor; static unsigned delete_requests;  // native deleteRequest stand-in
#define SST_PROP_BRIDGE_DELETE(c, a) ((void)(c), deleted_actor = (a), delete_requests++)
static uint64_t putdown_player; static unsigned putdown_requests;  // native event put-down stand-in
#define SST_PROP_BRIDGE_PUTDOWN(c, p) ((void)(c), putdown_player = (p), putdown_requests++)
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
static void putdown(void) {
    put64(player+0x1b90,0); put64(actor+0x2d0,0); put64(actor+0x2d8,0);
    put64(backlink+0x10,0); w32(actor+0x358,0); w32(actor+0x2e4,0);
    actual_pose(12,1.5f,22);
}
static void event_at(uint16_t from, uint32_t sequence, SstPropPhase phase, float x, float y, float z) {
    pending_event = (SstProp){.scene=area, .key=prop_binding(actor)->key, .from=from,
        .presence_generation=from ? remote_presence : 0, .sequence=sequence, .pose_tick=100,
        .phase=phase, .received_ms=now_ms, .origin={100,1.5f,-100}, .pos={x,y,z},
        .matrix={1,0,0,x,0,1,0,y,0,0,1,z}};
    assert(sst_prop_event_valid(&pending_event)); have_pending_event = true; tick();
}
static void revoke_captured(uint16_t holder, uint32_t sequence) {
    pending_event = captured; pending_event.phase = SST_PROP_REVOKE; pending_event.holder = holder;
    pending_event.sequence = sequence; pending_event.from = 0; pending_event.presence_generation = 0;
    pending_event.received_ms = now_ms;
    assert(sst_prop_event_valid(&pending_event)); have_pending_event = true; tick();
}
static void local_carry(const SstPropNativeDescriptor *d) {
    setup(d); hold(); now_ms = 1010; execute();
    assert(sends == 1 && captured.phase == SST_PROP_CARRY && prop_binding(actor)->local_held);
}
static void remote_carry_presented(const SstPropNativeDescriptor *d) {
    setup(d); execute(); now_ms = 1101; execute(); assert(prop_binding(actor)->rest.ready);
    now_ms = 1102; send_remote(1, SST_PROP_CARRY); execute();
    expect_position(1000,101.5f,-1000); expect_unheld(); assert(prop_binding(actor)->remote_held);
}

// 1: a host REVOKE stops the loser's CARRY stream and its putdown PLACE; a fresh lift is new.
static void revoke_stops_stream(const SstPropNativeDescriptor *d) {
    setenv("SST_PROP_REVOKE_PUTDOWN", "0", 1); putdown_requests = 0;
    local_carry(d); uint32_t acquired = captured.sequence;
    revoke_captured(2, acquired); assert(sst_prop_lifecycle_stats.revoked == 1);
    now_ms = 1050; execute(); assert(sends == 1 && sst_prop_lifecycle_stats.denied == 1);
    expect_position(10,101.5f,20); // SST_PROP_REVOKE_PUTDOWN=0: local hands keep it
    assert(putdown_requests == 0);
    putdown(); now_ms = 1090; execute();
    assert(sends == 1 && sst_prop_lifecycle_stats.denied == 2 && !prop_binding(actor)->local_placed);
    now_ms = 1700; execute(); now_ms = 2400; execute(); assert(sends == 1); // never re-announced
    hold(); now_ms = 2500; execute(); assert(sends == 2 && captured.phase == SST_PROP_CARRY);
    unsetenv("SST_PROP_REVOKE_PUTDOWN");
    printf("profile%u: REVOKE stops CARRY and putdown PLACE; next lift streams PASS\n", d->profile);
}
// 2: REVOKE naming this client as winner, or an older acquisition, changes nothing.
static void stale_revoke_ignored(const SstPropNativeDescriptor *d) {
    local_carry(d); uint32_t acquired = captured.sequence;
    revoke_captured(local_player_id, acquired);
    revoke_captured(2, acquired - 1);
    assert(sst_prop_lifecycle_stats.revoked == 0);
    now_ms = 1050; execute(); assert(sends == 2 && captured.phase == SST_PROP_CARRY);
    printf("profile%u: own-winner and stale REVOKE ignored PASS\n", d->profile);
}
// 3: the game thread sees the new area first: DROP for the old area, once.
static void room_change_drop_game_thread(const SstPropNativeDescriptor *d) {
    local_carry(d); SstProp carry = captured;
    local.scene.room = 2; local.pose.tick = 104; now_ms = 1050; tick();
    assert(event_sends == 1 && captured_event.phase == SST_PROP_DROP);
    assert(sst_world_same_area(&captured_event.scene, &area) && captured_event.pose_tick == 104);
    assert(captured_event.sequence == carry.sequence + 1 && sst_prop_key_equal(&captured_event.key, &carry.key));
    assert(!memcmp(captured_event.matrix, carry.matrix, sizeof carry.matrix));
    now_ms = 1100; tick(); assert(event_sends == 1 && sst_prop_lifecycle_stats.drops_sent == 1);
    printf("profile%u: room change from the game thread sends one old-area DROP PASS\n", d->profile);
}
// 4: the render thread announces SCENE first: DROP precedes it; the game thread adds nothing.
static void room_change_drop_render_thread(const SstPropNativeDescriptor *d) {
    local_carry(d);
    SstScene next = area; next.room = 2; local.pose.tick = 103;
    prop_scene_leaving(&next);
    assert(event_sends == 1 && captured_event.phase == SST_PROP_DROP && captured_event.pose_tick == 103);
    local.scene = next; now_ms = 1050; tick(); assert(event_sends == 1);
    // Same-area entrance changes are not departures.
    SstScene same = next; same.entrance = 9; prop_scene_leaving(&same); assert(event_sends == 1);
    printf("profile%u: room change before SCENE sends one DROP; same area sends none PASS\n", d->profile);
}
// 5: setting off or transport already elsewhere: nothing is sent and nothing retried.
static void room_change_without_transport(const SstPropNativeDescriptor *d) {
    local_carry(d);
    event_transport_open = false; SstScene next = area; next.room = 2;
    prop_scene_leaving(&next); assert(!event_sends && sst_prop_lifecycle_stats.drops_refused == 1);
    event_transport_open = true; local.scene = next; tick(); assert(!event_sends);
    finish(); local_carry(d);
    g_sst.sync_props = false; local.scene.room = 2; tick(); prop_scene_leaving(&local.scene);
    g_sst.sync_props = true; assert(!event_sends && !sst_prop_lifecycle_stats.drops_refused);
    printf("profile%u: refused DROP is not retried; props setting off sends nothing PASS\n", d->profile);
}
// 6: a peer DROP restores the presented remote carry to its native floor, once.
static void remote_drop_restores_floor(const SstPropNativeDescriptor *d) {
    remote_carry_presented(d);
    now_ms = 1150; event_at(2, 2, SST_PROP_DROP, 100, 101.5f, -100); execute();
    expect_position(10,1.5f,20); expect_unheld();
    assert(!prop_binding(actor)->remote_held && sst_prop_presentation_stats.parked_presented == 1);
    assert(sst_prop_lifecycle_stats.drop_presented == 1);
    unsigned before = original_calls; now_ms = 1200; execute();
    assert(original_calls == before + 1 && sst_prop_presentation_stats.parked_presented == 1);
    now_ms = 1201; send_remote(1, SST_PROP_CARRY); execute(); expect_position(10,1.5f,20); // replay
    printf("profile%u: peer DROP restores the native floor once PASS\n", d->profile);
}
// 7: a host PLACE snapshot (sender 0) presents like a PLACE for a late arrival, once.
static void host_place_snapshot(const SstPropNativeDescriptor *d) {
    setup(d); execute(); now_ms = 1101; execute();
    now_ms = 1102; event_at(0, 9, SST_PROP_PLACE, 500, 1.5f, 600); execute();
    expect_position(500,1.5f,600); expect_unheld();
    assert(sst_prop_lifecycle_stats.snapshots == 1 && sst_prop_presentation_stats.placed_presented == 1);
    unsigned before = original_calls; now_ms = 1150; execute();
    assert(original_calls == before + 1 && sst_prop_presentation_stats.placed_presented == 1);
    printf("profile%u: host PLACE snapshot presented once PASS\n", d->profile);
}
// 8: a peer BREAK deletes the local copy once (native deleteRequest) and tombstones the key.
static void remote_break_tombstone(const SstPropNativeDescriptor *d) {
    remote_carry_presented(d);
    unsigned before = delete_requests;
    now_ms = 1150; event_at(2, 2, SST_PROP_BREAK, 100, 101.5f, -100); execute();
    assert(delete_requests == before + 1 && deleted_actor == actor);
    assert(sst_prop_lifecycle_stats.break_seen == 1);
    now_ms = 1200; send_remote(3, SST_PROP_CARRY); execute();
    assert(delete_requests == before + 1);  // once: the tombstone blocks later lifts and repeats
    printf("profile%u: peer BREAK deletes the local copy once and blocks later lifts PASS\n", d->profile);
}

// 9: a BREAK queued just before its sender's SCENE/LEAVE still tombstones the key: events
// drain before the roster refresh retires that sender.
static void break_before_departure(const SstPropNativeDescriptor *d) {
    remote_carry_presented(d);
    now_ms = 1150; remote_connected = false;
    event_at(2, 2, SST_PROP_BREAK, 100, 101.5f, -100);
    SstProp target;
    assert(sst_props_get_any(&props_bridge.state, &prop_binding(actor)->key, now_ms, &target));
    assert(target.phase == SST_PROP_BREAK && target.from == 2);
    unsigned before = delete_requests;
    execute(); assert(delete_requests == before + 1 && deleted_actor == actor);
    printf("profile%u: BREAK queued before its sender departs is kept PASS\n", d->profile);
}

// 10: by default (SST_PROP_REVOKE_PUTDOWN unset or 1) the loser's next callback (after its native execute) asks
// Link to put the object down exactly once; the put-down PLACE is still refused.
static void revoke_puts_down(const SstPropNativeDescriptor *d) {
    unsetenv("SST_PROP_REVOKE_PUTDOWN"); putdown_requests = 0;
    local_carry(d); uint32_t acquired = captured.sequence;
    revoke_captured(2, acquired); assert(sst_prop_lifecycle_stats.revoked == 1 && putdown_requests == 0);
    now_ms = 1050; execute();
    assert(putdown_requests == 1 && putdown_player == player && sst_prop_lifecycle_stats.revoke_putdowns == 1);
    now_ms = 1060; execute(); assert(putdown_requests == 1); // one attempt only
    putdown(); now_ms = 1090; execute(); assert(sends == 1 && putdown_requests == 1);
    // A stale or own-winner REVOKE queues nothing.
    hold(); now_ms = 2500; execute(); assert(sends == 2);
    revoke_captured(local_player_id, captured.sequence); now_ms = 2510; execute(); assert(putdown_requests == 1);
    unsetenv("SST_PROP_REVOKE_PUTDOWN");
    printf("profile%u: REVOKE put-down requested once, PLACE still refused PASS\n", d->profile);
}

// 11: the lower-ID winner's CARRY lands in local state before the host's REVOKE (the usual order
// through a relay). The loser's ledger claim must survive until the REVOKE, or no put-down runs.
static void revoke_after_winner_carry(const SstPropNativeDescriptor *d) {
    unsetenv("SST_PROP_REVOKE_PUTDOWN"); putdown_requests = 0;
    uint16_t saved = local_player_id; local_player_id = 3;
    local_carry(d); uint32_t acquired = captured.sequence;
    now_ms = 1020; send_remote(1, SST_PROP_CARRY); now_ms = 1040; tick(); execute(); now_ms = 1073; tick();
    assert(sends == 1); // local state already refuses the loser's CARRY
    revoke_captured(2, acquired); assert(sst_prop_lifecycle_stats.revoked == 1);
    now_ms = 1100; execute();
    assert(putdown_requests == 1 && putdown_player == player && sends == 1);
    local_player_id = saved;
    printf("profile%u: REVOKE after the winner's CARRY still puts the object down PASS\n", d->profile);
}

int main(int argc, char **argv) {
    unsigned mode = argc > 1 ? (unsigned)atoi(argv[1]) : 0;
    void (*cases[])(const SstPropNativeDescriptor *) = {revoke_stops_stream, stale_revoke_ignored,
        room_change_drop_game_thread, room_change_drop_render_thread, room_change_without_transport,
        remote_drop_restores_floor, host_place_snapshot, remote_break_tombstone, break_before_departure,
        revoke_puts_down, revoke_after_winner_carry};
    const unsigned count = sizeof cases / sizeof cases[0];
    for (unsigned c = 1; c <= count; c++) {
        if (mode && mode != c) continue;
        for (unsigned i = 0; i < SST_PROP_NATIVE_ADAPTERS; i++) {
            memset(&sst_prop_lifecycle_stats, 0, sizeof sst_prop_lifecycle_stats);
            cases[c-1](&sst_prop_native_descriptors[i]); finish();
        }
    }
    puts("Actual bridge lifecycle CPU checks PASS; synthetic arena/transport only, no game/GPU acceptance.");
    return 0;
}
