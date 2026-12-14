// Big pots (0x1f1) and barrels (0x209) on the actual bridge, carrier side: quest-barrel exclusion,
// the THROW/roll stream a release with native velocity produces, a thrown or rolled object that
// shatters, and a barrel that keeps rolling for seconds. Observer-side carry, PLACE, DROP, BREAK,
// REVOKE, pause, binding wipe and disconnect already run for every adapter in the other
// prop_bridge_* fixtures. Synthetic arena and transport stubs only: no game, sockets or GPU.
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
// Native velocity, world units per 30 Hz frame (actor+0x1e8, the field release_velocity clears).
static void velocity(float x, float y, float z) {
    float v[3] = {x, y, z}; memcpy((void *)(uintptr_t)(actor + 0x1e8), v, sizeof v);
}
// A throw or roll: unlinked from Link's hands, moving.
static void release_moving(float x, float y, float z, float vx) {
    put64(player+0x1b90,0); put64(actor+0x2d0,0); put64(actor+0x2d8,0);
    put64(backlink+0x10,0); w32(actor+0x358,0); w32(actor+0x2e4,0);
    actual_pose(x,y,z); velocity(vx,0,0);
}
static void unlink_actor(void) { put64(player+0x18+8,0); } // the object shattered: gone from the tree
static void local_carry(const SstPropNativeDescriptor *d) {
    setup(d); props_bridge.place_at = 0; // the fixture clock restarts per run; the PLACE budget does not
    hold(); now_ms = 1010; execute();
    assert(sends == 1 && captured.phase == SST_PROP_CARRY && prop_binding(actor)->local_held);
}

// 1: quest barrels never sync. Params (>> 6) & 3 < 2 (the Academy hall chore barrels, ffffff30)
// or a nonzero native type byte at +0x1367 (bomb, Type2, Kraken) leave the barrel to each game.
static void quest_barrel_excluded(const SstPropNativeDescriptor *d) {
    if (d->profile != SST_PROP_BARREL_PROFILE) { printf("profile%u: quest exclusion is barrel-only SKIP\n", d->profile); return; }
    for (unsigned variant = 0; variant < 2; variant++) {
        setup(d);
        if (variant == 0) w32(actor+0xc, 0xffffff30); else put8(actor+0x1367, 1);
        now_ms = 1001; tick(); assert(!prop_binding(actor) && !sst_prop_discovery_stats.last_bindings);
        hold(); now_ms = 1010; execute(); now_ms = 1100; tick(); execute();
        release_moving(40,1.5f,20,10); now_ms = 1200; execute(); now_ms = 1800; tick(); execute();
        assert(!sends && !event_sends && original_calls == 4);
        unlink_actor(); now_ms = 1900; tick(); assert(!event_sends && !sst_prop_lifecycle_stats.breaks_sent);
        finish();
    }
    printf("profile%u: quest barrels (params and native type) are never bound or sent PASS\n", d->profile);
}

// 2: a throw or roll streams THROW (world velocity, per second) at the carry cadence, then one
// PLACE once the object settles.
static void throw_stream_then_place(const SstPropNativeDescriptor *d) {
    local_carry(d); uint32_t carry = captured.sequence;
    release_moving(30,1.5f,20,10); now_ms = 1050; execute();
    assert(event_sends == 1 && captured_event.phase == SST_PROP_THROW && sends == 1);
    assert(captured_event.velocity[0] == 300 && captured_event.pos[0] == 30);
    assert((int32_t)(captured_event.sequence - carry) > 0);
    actual_pose(35,1.5f,20); now_ms = 1060; execute(); assert(event_sends == 1); // 33 ms cadence
    now_ms = 1083; execute(); assert(event_sends == 2 && captured_event.pos[0] == 35);
    actual_pose(60,1.5f,20); velocity(0,0,0); now_ms = 1400; execute();
    assert(event_sends == 2 && sends == 2 && captured.phase == SST_PROP_PLACE && captured.pos[0] == 60);
    assert(!sst_prop_lifecycle_stats.breaks_sent);
    printf("profile%u: throw/roll streams THROW, then PLACE where it settles PASS\n", d->profile);
}

// 3: the thrown object shatters (gone from the tree with no settled sample): one BREAK at the
// last flight sample, so peers delete their copy and tombstone the key.
static void thrown_object_breaks(const SstPropNativeDescriptor *d) {
    local_carry(d);
    release_moving(30,1.5f,20,10); now_ms = 1050; execute(); assert(event_sends == 1);
    unlink_actor(); now_ms = 1200; tick();
    assert(event_sends == 2 && captured_event.phase == SST_PROP_BREAK && captured_event.pos[0] == 30);
    assert(sst_prop_lifecycle_stats.breaks_sent == 1);
    now_ms = 1300; tick(); assert(event_sends == 2);
    printf("profile%u: thrown object that shatters sends one BREAK PASS\n", d->profile);
}

// 4: a barrel rolled down a long hall keeps moving for seconds. Its THROW stream continues while it
// moves (up to 3.5 s, inside the receivers' 4 s flight limit) instead of turning into PLACE jumps
// at 2 s, and a break at the end of the roll is still announced.
static void long_roll(const SstPropNativeDescriptor *d) {
    local_carry(d);
    float x = 20; release_moving(x,1.5f,20,4); uint64_t released = 1050;
    unsigned throws = 0;
    for (now_ms = released; now_ms <= released + 3400; now_ms += 34) {
        x += 4; actual_pose(x,1.5f,20); execute();
        assert(sends == 1); // no mid-roll PLACE while the THROW window lasts
        if (captured_event.phase == SST_PROP_THROW) throws = event_sends;
    }
    assert(throws == event_sends && throws >= 95);
    for (; now_ms < released + 3500; now_ms += 34) { x += 4; actual_pose(x,1.5f,20); execute(); }
    throws = event_sends;
    for (; now_ms <= released + 4200; now_ms += 34) { x += 4; actual_pose(x,1.5f,20); execute(); }
    assert(event_sends == throws); // past the flight limit: PLACE samples follow the roll
    assert(sends >= 2 && captured.phase == SST_PROP_PLACE);
    velocity(0,0,0); now_ms = released + 4500; execute();
    unlink_actor(); now_ms = released + 7000; tick(); // the barrel hit a wall and broke
    assert(event_sends == throws + 1 && captured_event.phase == SST_PROP_BREAK);
    printf("profile%u: long roll streams THROW to 3.5 s and its late break is announced PASS\n", d->profile);
}

// 5: a release whose flight sample is not a valid THROW (beyond the 3000-unit reach from the
// thrower) falls back to PLACE at once instead of sending nothing until the window ends.
static void invalid_throw_places(const SstPropNativeDescriptor *d) {
    local_carry(d);
    release_moving(3200,1.5f,20,10); now_ms = 1050; execute();
    assert(!event_sends);
    now_ms = 1100; execute();
    assert(!event_sends && sends == 2 && captured.phase == SST_PROP_PLACE && captured.pos[0] == 3200);
    printf("profile%u: out-of-reach flight sample falls back to PLACE PASS\n", d->profile);
}

// 6: a released barrel that rolls out of range and is unloaded (gone from the tree far from Link)
// did not break: one resting PLACE at its last observed pose, no BREAK, so teammates keep it.
static void far_unload_places(const SstPropNativeDescriptor *d) {
    local_carry(d);
    float x = 30; release_moving(x,1.5f,20,10); now_ms = 1050; execute();
    for (now_ms = 1084; x < SST_PROP_UNLOAD_REACH + 600; now_ms += 34) { x += 40; actual_pose(x,1.5f,20); execute(); }
    unsigned places = sends, events = event_sends;
    unlink_actor(); now_ms += 100; tick();
    assert(!sst_prop_lifecycle_stats.breaks_sent && event_sends == events);
    assert(sends == places + 1 && captured.phase == SST_PROP_PLACE && fabsf(captured.pos[0] - x) < .01f);
    now_ms += 600; tick(); assert(sends == places + 1 && !sst_prop_lifecycle_stats.breaks_sent);
    printf("profile%u: released object unloaded far from Link sends PLACE, not BREAK PASS\n", d->profile);
}

// 7: a pot thrown near Link genuinely shatters while Link is suddenly far away (void-out or respawn
// inside the 4 s window). Distance is measured from where Link released it too, so it is a BREAK,
// not a resting PLACE that would leave a ghost for teammates.
static void break_after_link_jump(const SstPropNativeDescriptor *d) {
    local_carry(d);
    release_moving(30,1.5f,20,10); now_ms = 1050; execute(); assert(event_sends == 1);
    local.pose.pos[0] = SST_PROP_UNLOAD_REACH + 2000; // Link respawned far from the throw
    unsigned places = sends;
    unlink_actor(); now_ms = 1200; tick();
    assert(sends == places && event_sends == 2 && captured_event.phase == SST_PROP_BREAK);
    assert(sst_prop_lifecycle_stats.breaks_sent == 1);
    printf("profile%u: break while Link jumped far away is still a BREAK PASS\n", d->profile);
}

// 8: an out-of-range release whose resting PLACE is refused (its last native pose is outside the
// wire bounds) still sends the BREAK, so teammates never keep a copy nobody announces.
static void refused_unload_breaks(const SstPropNativeDescriptor *d) {
    local_carry(d);
    float x = 30; release_moving(x,1.5f,20,10); now_ms = 1050; execute();
    for (now_ms = 1084; x < SST_PROP_UNLOAD_REACH + 600; now_ms += 34) { x += 40; actual_pose(x,1.5f,20); execute(); }
    actual_pose(x,-2000000.0f,20); now_ms += 34; execute(); // fell out of the world: no valid PLACE
    unsigned places = sends, events = event_sends;
    unlink_actor(); now_ms += 100; tick();
    assert(sends == places && event_sends == events + 1 && captured_event.phase == SST_PROP_BREAK);
    assert(sst_prop_lifecycle_stats.breaks_sent == 1);
    printf("profile%u: refused unload PLACE falls back to BREAK PASS\n", d->profile);
}

// 9: the host revoked this acquisition just before the released object unloads out of range. The
// ledger refuses the resting PLACE, and that refusal must also refuse the fallback BREAK: the
// loser's ending must neither move nor destroy the winner's object.
static void revoked_unload_sends_nothing(const SstPropNativeDescriptor *d) {
    local_carry(d);
    release_moving(30,1.5f,20,10); now_ms = 1050; execute(); assert(event_sends == 1);
    SstPropLocal *ledger = prop_ledger(); unsigned revoked = 0;
    for (unsigned i = 0; i < SST_PROP_LOCAL; i++)
        if (ledger->tracks[i].used) { ledger->tracks[i].revoked = true; revoked++; }
    assert(revoked == 1);
    actual_pose(SST_PROP_UNLOAD_REACH + 700,1.5f,20); now_ms = 1084; execute(); // out of THROW reach: no sample
    unsigned places = sends, events = event_sends;
    unlink_actor(); now_ms = 1150; tick();
    assert(sends == places && event_sends == events && !sst_prop_lifecycle_stats.breaks_sent);
    printf("profile%u: revoked acquisition that unloads sends neither PLACE nor BREAK PASS\n", d->profile);
}

int main(int argc, char **argv) {
    unsigned mode = argc > 1 ? (unsigned)atoi(argv[1]) : 0;
    void (*cases[])(const SstPropNativeDescriptor *) = {quest_barrel_excluded, throw_stream_then_place,
        thrown_object_breaks, long_roll, invalid_throw_places, far_unload_places,
        break_after_link_jump, refused_unload_breaks,
        revoked_unload_sends_nothing};
    const unsigned count = sizeof cases / sizeof cases[0];
    for (unsigned c = 1; c <= count; c++) {
        if (mode && mode != c) continue;
        for (unsigned i = 0; i < SST_PROP_NATIVE_ADAPTERS; i++) {
            memset(&sst_prop_lifecycle_stats, 0, sizeof sst_prop_lifecycle_stats);
            cases[c-1](&sst_prop_native_descriptors[i]); finish();
        }
    }
    puts("Actual bridge big-object CPU checks PASS; synthetic arena/transport only, no game/GPU acceptance.");
    return 0;
}
