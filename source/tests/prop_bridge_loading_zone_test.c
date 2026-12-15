// COOP-REMAINING item 5: walking through an ordinary loading zone (door or exit trigger) while
// carrying, on the actual bridge. A loading zone and a dev warp both end in the game's own
// entrance load; the zone adds an exit event first (Link walks out, the screen fades), which
// pauses the bridge. The carrier must send one DROP for the old area before its SCENE whatever
// order the game uses: load gap first (player unreadable), scene globals first (old actor still
// held), or a seamless room boundary where the game keeps the object in Link's hands.
// Synthetic arena and transport stubs only: no game, sockets or GPU.
#include <stdint.h>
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
static void putdown_at(float x, float y, float z) {
    put64(player+0x1b90,0); put64(actor+0x2d0,0); put64(actor+0x2d8,0);
    put64(backlink+0x10,0); w32(actor+0x358,0); w32(actor+0x2e4,0);
    actual_pose(x,y,z);
}
static void exit_event_tick(void) { prop_tick(local, local.player_instance, false, true); } // exit walk-out/fade
static void local_carry(const SstPropNativeDescriptor *d) {
    setup(d); hold(); now_ms = 1010; execute();
    assert(sends == 1 && captured.phase == SST_PROP_CARRY && prop_binding(actor)->local_held);
}
static void expect_drop(const SstProp *carry, uint32_t tick) {
    assert(event_sends == 1 && captured_event.phase == SST_PROP_DROP && captured_event.pose_tick == tick);
    assert(sst_world_same_area(&captured_event.scene, &area) && sst_prop_key_equal(&captured_event.key, &carry->key));
    assert(captured_event.sequence == carry->sequence + 1 && sst_prop_lifecycle_stats.drops_sent == 1);
    // Old-area coordinates of the last in-hand sample, never the new area's spawn pose.
    assert(!memcmp(captured_event.origin, carry->origin, sizeof carry->origin));
    assert(!memcmp(captured_event.matrix, carry->matrix, sizeof carry->matrix));
}
static const SstScene other_stage = {.stage="D100", .room=1, .layer=1, .entrance=0};

// 1: exit event, then the load gap (player unreadable, render thread leaves with an empty stage),
// then the new stage with a new player instance: one DROP, sent from the render thread's leave,
// i.e. before its SCENE; nothing more from the paused ticks, the gap or the new area.
static void zone_load_gap(const SstPropNativeDescriptor *d) {
    local_carry(d); SstProp carry = captured;
    now_ms = 1100; exit_event_tick(); now_ms = 1500; exit_event_tick(); execute();
    assert(sends == 1 && !event_sends); // peers park on the CARRY expiry meanwhile
    local.pose.tick = 140; static const SstScene gap; prop_scene_leaving(&gap);
    expect_drop(&carry, 140);
    SstLocal loaded = local; local = (SstLocal){0}; local.pose.tick = 140;
    now_ms = 1600; prop_tick(local, 0, false, true); prop_tick(local, 0, true, false);
    put64(player+0x18+8,0); // the old room's actors are gone
    local = loaded; local.scene = other_stage; local.player_instance = 2; local.pose.tick = 150;
    now_ms = 2000; prop_scene_leaving(&local.scene); prop_tick(local, 2, true, false);
    now_ms = 2100; prop_tick(local, 2, true, false);
    assert(event_sends == 1 && sends == 1 && !sst_prop_lifecycle_stats.breaks_sent);
    printf("profile%u: loading zone through a load gap sends one DROP before SCENE PASS\n", d->profile);
}
// 2: the scene globals switch while the old actor is still in Link's hands (same player instance;
// the new stage even reuses room 1). One DROP, and the old held actor is never streamed again
// under the new area: no CARRY, PLACE or BREAK for it before or after teardown.
static void zone_globals_first(const SstPropNativeDescriptor *d) {
    local_carry(d); SstProp carry = captured;
    now_ms = 1100; exit_event_tick();
    local.scene = other_stage; local.pose.tick = 120; prop_scene_leaving(&local.scene);
    expect_drop(&carry, 120);
    for (unsigned i = 0; i < 6; i++) { now_ms = 1200 + 40*i; exit_event_tick(); execute(); }
    for (unsigned i = 0; i < 6; i++) { now_ms = 1500 + 40*i; tick(); execute(); }
    assert(sends == 1 && event_sends == 1);
    putdown_at(12,1.5f,22); now_ms = 1800; tick(); execute(); now_ms = 2400; tick(); execute();
    put64(player+0x18+8,0); local.player_instance = 2; now_ms = 2500; prop_tick(local, 2, true, false);
    assert(sends == 1 && event_sends == 1 && !sst_prop_lifecycle_stats.breaks_sent);
    printf("profile%u: loading zone with the old actor still held sends one DROP, no stream PASS\n", d->profile);
}
// 3: the game thread sees the new area first (paused exit tick), then the render thread's leave:
// still exactly one DROP, and it is the game thread's.
static void zone_game_thread_first(const SstPropNativeDescriptor *d) {
    local_carry(d); SstProp carry = captured;
    now_ms = 1100; exit_event_tick();
    local.scene = other_stage; local.pose.tick = 130; now_ms = 1200; exit_event_tick();
    expect_drop(&carry, 130);
    prop_scene_leaving(&local.scene); static const SstScene gap; prop_scene_leaving(&gap);
    now_ms = 1300; tick(); execute();
    assert(event_sends == 1 && sends == 1);
    printf("profile%u: loading zone seen first by the game thread sends one DROP PASS\n", d->profile);
}
// 4: a seamless room boundary inside one stage (no load, same player instance): the game keeps the
// pot in Link's hands. The SCENE room changes, so the old-room key is dropped once; the object's
// native room stays the old one, so it is not streamed under the new room's key. Back in the old
// room still holding, it is announced again as an ordinary new CARRY.
static void room_boundary(const SstPropNativeDescriptor *d, int native_room) {
    local_carry(d); SstProp carry = captured;
    SstScene next = area; next.room = 2; local.scene = next; local.pose.tick = 110;
    if (native_room >= 0) put8(actor+0x17c, (uint8_t)native_room); // the held actor's room follows Link
    prop_scene_leaving(&next); expect_drop(&carry, 110);
    for (unsigned i = 0; i < 8; i++) { now_ms = 1100 + 40*i; tick(); execute(); }
    assert(sends == 1 && event_sends == 1);
    putdown_at(300,1.5f,300); now_ms = 1440; tick(); execute(); now_ms = 1460; tick(); execute(); hold();
    assert(sends == 1 && event_sends == 1); // the put-down in the other room is not announced either
    if (native_room >= 0) put8(actor+0x17c, area.room);
    local.scene = area; local.pose.tick = 125; prop_scene_leaving(&area);
    assert(event_sends == 1);
    now_ms = 1500; tick(); now_ms = 1540; execute();
    assert(sends == 2 && captured.phase == SST_PROP_CARRY && prop_binding(actor)->local_held);
    assert((int32_t)(captured.sequence - captured_event.sequence) > 0);
    printf("profile%u native room %d: seamless room boundary drops the old-room key once, carry resumes on return PASS\n", d->profile, native_room);
}
static void room_boundary_keeps_hold(const SstPropNativeDescriptor *d) { room_boundary(d, -1); }
// 6: the held actor's native room byte follows Link into room 2. 7: it reads "any room" (0xff).
static void room_boundary_follows(const SstPropNativeDescriptor *d) { room_boundary(d, 2); }
static void room_boundary_any_room(const SstPropNativeDescriptor *d) { room_boundary(d, 0xff); }
// 5: observer: the carrier's DROP arrives (last in-hand sample), then its SCENE for the other
// stage. The copy returns to its pre-lift floor once and stays there.
static void observer_drop_then_scene(const SstPropNativeDescriptor *d) {
    setup(d); execute(); now_ms = 1101; execute(); assert(prop_binding(actor)->rest.ready);
    now_ms = 1102; send_remote(1, SST_PROP_CARRY); execute();
    expect_position(1000,101.5f,-1000); assert(prop_binding(actor)->remote_held);
    now_ms = 1150;
    pending_event = (SstProp){.scene=area, .key=prop_binding(actor)->key, .from=2,
        .presence_generation=remote_presence, .sequence=2, .pose_tick=100, .phase=SST_PROP_DROP,
        .received_ms=now_ms, .origin={100,1.5f,-100}, .pos={100,101.5f,-100},
        .matrix={1,0,0,100,0,1,0,101.5f,0,0,1,-100}};
    assert(sst_prop_event_valid(&pending_event)); have_pending_event = true; tick(); execute();
    expect_position(10,1.5f,20); expect_unheld();
    assert(!prop_binding(actor)->remote_held && sst_prop_lifecycle_stats.drop_presented == 1);
    remote_scene = other_stage; remote_presence = 8; now_ms = 1200; tick(); execute();
    now_ms = 3000; tick(); execute();
    expect_position(10,1.5f,20); expect_unheld();
    assert(!sends && !event_sends && sst_prop_presentation_stats.parked_presented <= 1);
    printf("profile%u: observer re-rests the pot on DROP and keeps it after SCENE PASS\n", d->profile);
}

// 8: observer: a loading zone's exit fade pauses the carrier's stream longer than the carry
// expiry, so the copy is parked first; the late DROP then changes nothing.
static void observer_park_then_late_drop(const SstPropNativeDescriptor *d) {
    setup(d); execute(); now_ms = 1101; execute(); assert(prop_binding(actor)->rest.ready);
    now_ms = 1102; send_remote(1, SST_PROP_CARRY); execute();
    expect_position(1000,101.5f,-1000); assert(prop_binding(actor)->remote_held);
    now_ms = 1103 + SST_PROP_FRESH_MS; tick(); execute();
    expect_position(10,1.5f,20); expect_unheld(); assert(sst_prop_presentation_stats.parked_presented == 1);
    unsigned before = original_calls; now_ms += 50;
    pending_event = (SstProp){.scene=area, .key=prop_binding(actor)->key, .from=2,
        .presence_generation=remote_presence, .sequence=2, .pose_tick=100, .phase=SST_PROP_DROP,
        .received_ms=now_ms, .origin={100,1.5f,-100}, .pos={100,101.5f,-100},
        .matrix={1,0,0,100,0,1,0,101.5f,0,0,1,-100}};
    assert(sst_prop_event_valid(&pending_event)); have_pending_event = true; tick(); execute();
    expect_position(10,1.5f,20); expect_unheld();
    assert(original_calls == before + 1 && sst_prop_presentation_stats.parked_presented == 1);
    assert(!prop_binding(actor)->remote_held && !sends && !event_sends);
    printf("profile%u: observer parked on expiry ignores the late DROP PASS\n", d->profile);
}

// 9: carried into room 2 (native room byte follows), put down there, Link walks home empty-handed
// and back: the pot still stays local in room 2; lifting it again sends nothing under room 2's key.
static void room_boundary_putdown_return(const SstPropNativeDescriptor *d) {
    local_carry(d); SstProp carry = captured;
    SstScene next = area; next.room = 2; local.scene = next; local.pose.tick = 110;
    put8(actor+0x17c, 2); prop_scene_leaving(&next); expect_drop(&carry, 110);
    now_ms = 1100; tick(); execute();
    putdown_at(300,1.5f,300); now_ms = 1200; tick(); execute(); now_ms = 1300; tick(); execute();
    local.scene = area; prop_scene_leaving(&area); now_ms = 1400; tick(); execute();
    local.scene = next; prop_scene_leaving(&next); now_ms = 1500; tick(); execute();
    hold(); now_ms = 1600; tick(); execute(); now_ms = 1700; tick(); execute();
    assert(sends == 1 && event_sends == 1 && !sst_prop_lifecycle_stats.breaks_sent);
    printf("profile%u: pot left in the other room stays local after a trip home PASS\n", d->profile);
}

// 10: pot carried into room 2 and left there; Link then carries a second object out of room 2 into
// room 3 and comes back empty-handed. The first pot must still stay local in room 2: a newer
// carried-in object may not evict the older record (only one slot would re-expose it).
static void second_carry_keeps_first(const SstPropNativeDescriptor *d) {
    local_carry(d);
    SstScene room2 = area, room3 = area; room2.room = 2; room3.room = 3;
    local.scene = room2; put8(actor+0x17c, 2); prop_scene_leaving(&room2);
    now_ms = 1100; tick(); execute();
    putdown_at(300,1.5f,300); now_ms = 1200; tick(); execute(); now_ms = 1300; tick(); execute();
    // Room 2's own pot (a second walked actor, bound there) lifted and carried into room 3.
    uint64_t other = arena_lo + 0xa000, link = arena_lo + 0x7100;
    memcpy((void *)(uintptr_t)other, (void *)(uintptr_t)actor, 0x1400); w32(other+8, 77); put16(other+0x136, 10);
    put8(other+0x17c, 2); put64(other+0x18+8, 0); put64(other+0x18+0x18, 0); put64(other+0x18, player+0x18);
    put64(other+0x18+0x20, other); put64(actor+0x18+0x18, other+0x18);
    now_ms = 1340; tick(); assert(prop_binding(other));
    put64(player+0x1b90,other); w32(other+0x358,1); w32(other+0x2e4,1);
    put64(other+0x2d0,player); put64(other+0x2d8,link); put64(link+0x10,other);
    assert(sst_prop_native_carried(player) == other);
    now_ms = 1350; tick();
    local.scene = room3; prop_scene_leaving(&room3); now_ms = 1400; tick(); execute();
    put64(player+0x1b90,0); w32(other+0x358,0); w32(other+0x2e4,0); put64(other+0x2d0,0);
    local.scene = room2; prop_scene_leaving(&room2); now_ms = 1500; tick(); execute();
    unsigned before = sends;
    hold(); now_ms = 1600; tick(); execute(); now_ms = 1700; tick(); execute();
    assert(sends == before && !sst_prop_lifecycle_stats.breaks_sent); // no CARRY for the first pot
    printf("profile%u: a later carried-in object does not re-expose the first PASS\n", d->profile);
}

// 11/12: Link walks into room 2 while the bridge is offline (11) or not allowed (12), so it still
// remembers room 1, then lifts room 2's own pot and the bridge resumes with it in hand. That pot
// was never carried across an area change: it is an ordinary carry in its own room.
static void lift_after_unobserved_change(const SstPropNativeDescriptor *d, bool offline) {
    setup(d);
    SstScene room2 = area; room2.room = 2;
    if (offline) { network_online = false; now_ms = 1010; tick(); }
    else { now_ms = 1010; prop_tick(local, 1, false, false); }
    put8(actor+0x17c, 2); local.scene = room2; prop_scene_leaving(&room2);
    now_ms = 1050; if (offline) tick(); else prop_tick(local, 1, false, false);
    hold(); network_online = true; remote_scene = room2;
    for (unsigned i = 0; i < 4; i++) { now_ms = 1100 + 40*i; tick(); execute(); }
    assert(prop_binding(actor) && sends >= 1 && captured.phase == SST_PROP_CARRY);
    assert(sst_world_same_area(&captured.scene, &room2) && !event_sends);
    printf("profile%u: pot lifted after an unobserved area change (%s) carries in its own room PASS\n",
        d->profile, offline ? "offline" : "not allowed");
}
static void lift_after_offline_change(const SstPropNativeDescriptor *d) { lift_after_unobserved_change(d, true); }
static void lift_after_disallowed_change(const SstPropNativeDescriptor *d) { lift_after_unobserved_change(d, false); }

int main(int argc, char **argv) {
    unsigned mode = argc > 1 ? (unsigned)atoi(argv[1]) : 0;
    void (*cases[])(const SstPropNativeDescriptor *) = {zone_load_gap, zone_globals_first,
        zone_game_thread_first, room_boundary_keeps_hold, observer_drop_then_scene, room_boundary_follows,
        room_boundary_any_room, observer_park_then_late_drop, room_boundary_putdown_return, second_carry_keeps_first,
        lift_after_offline_change, lift_after_disallowed_change};
    const unsigned count = sizeof cases / sizeof cases[0];
    for (unsigned c = 1; c <= count; c++) {
        if (mode && mode != c) continue;
        for (unsigned i = 0; i < SST_PROP_NATIVE_ADAPTERS; i++) {
            memset(&sst_prop_lifecycle_stats, 0, sizeof sst_prop_lifecycle_stats);
            cases[c-1](&sst_prop_native_descriptors[i]); finish();
        }
    }
    puts("Actual bridge loading-zone carry CPU checks PASS; synthetic arena/transport only, no game/GPU acceptance.");
    return 0;
}
