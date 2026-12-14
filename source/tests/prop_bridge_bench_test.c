// Per-tick CPU cost of the actual prop bridge (engine 0120/0123/0128 per-tick checks included) in a
// 4-player busy room: 32 bound barrels, Link carrying and throwing them in turn (CARRY, THROW while
// rolling, the every-tick observed pose for unloaded rests, the release origin), teammate 2 carrying
// one barrel, teammate 3 re-placing four, teammate 4 present. Per 30 Hz tick: one prop_tick (bounded
// actor-tree walk, reclaim, roster) and one prop_execute per bound actor (each refreshes the roster
// twice through prop_callback_context). Synthetic arena and transport stubs: no game, sockets or GPU.
// ./prop-bench [repeats]: prints best-of-N microseconds per tick and a result hash; two runs of the
// same timeline must hash equal (twin check). Time only an unsanitized -O2 build.
#define SST_PROP_FIXTURE_ARENA_SIZE 0x100000
#define SST_PROP_FIXTURE_CUSTOM_ROSTER
#include <time.h>
#define main presentation_fixture_main
#include "prop_bridge_presentation_test.c"
#undef main

// Teammates 2, 3 and 4 in this area (the fixture's carry body is teammate 2's).
static unsigned roster_calls;
int sst_net_players(SstPlayer *out, int capacity) {
    roster_calls++;
    int n = 0;
    for (uint16_t id = 2; id <= 4 && n < capacity; id++)
        out[n++] = (SstPlayer){.active = true, .id = id, .presence_generation = remote_presence, .scene = remote_scene};
    return n;
}

enum { ACTORS = 32, TICKS = 600, LOCAL_SET = 6, CARRIED = 20, PLACED = 21 };
static uint64_t actors[ACTORS];
static unsigned bench_originals;
static void bench_original(Cpu *c) { bench_originals++; c->x[0] = 1; }
static void pose_at(uint64_t a, float x, float y, float z) {
    SstPropNativePose p = {.pos = {x, y, z}, .matrix = {1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, z}};
    memcpy((void *)(uintptr_t)(a + 0x144), p.pos, sizeof p.pos);
    memcpy((void *)(uintptr_t)(a + 0x1f4), p.matrix, sizeof p.matrix);
}
static void velocity_at(uint64_t a, float vx) { float v[3] = {vx, 0, 0}; memcpy((void *)(uintptr_t)(a + 0x1e8), v, sizeof v); }
static uint64_t backlink_of(unsigned i) { return arena_lo + 0x9000 + (uint64_t)i * 0x40; }
static void hold_actor(unsigned i) {
    uint64_t a = actors[i];
    put64(player + 0x1b90, a); w32(a + 0x358, 1); w32(a + 0x2e4, 1);
    put64(a + 0x2d0, player); put64(a + 0x2d8, backlink_of(i)); put64(backlink_of(i) + 0x10, a);
}
static void release_actor(unsigned i) {
    uint64_t a = actors[i];
    put64(player + 0x1b90, 0); put64(a + 0x2d0, 0); put64(a + 0x2d8, 0);
    put64(backlink_of(i) + 0x10, 0); w32(a + 0x358, 0); w32(a + 0x2e4, 0);
}
static SstProp remote_packet(unsigned i, uint16_t from, uint32_t sequence, SstPropPhase phase, float x) {
    PropBinding *b = prop_binding(actors[i]); assert(b);
    float y = phase == SST_PROP_CARRY ? 101.5f : 1.5f, z = 600.0f + (float)i * 40;
    SstProp p = {.scene = area, .key = b->key, .from = from, .presence_generation = remote_presence, .sequence = sequence,
                 .pose_tick = 100 + sequence, .phase = phase, .received_ms = now_ms, .origin = {x, 1.5f, z - 50},
                 .pos = {x, y, z}, .matrix = {1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, z}};
    assert(sst_prop_valid(&p)); return p;
}
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }
static uint64_t fnv(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = p; for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001b3ull; } return h;
}

typedef struct { double tick_us, execute_us; uint64_t hash; unsigned sends, events, rosters, presented; } BenchRun;
static BenchRun timeline(void) {
    const SstPropNativeDescriptor *d = &sst_prop_native_descriptors[2]; // barrel: rolls after a throw
    // The bridge's own counters outlive sst_prop_bridge_reset (one process, one session): restart them
    // so a twin run starts from the same state.
    props_bridge.sequence = 0; props_bridge.place_at = 0; props_bridge.place_cursor = 0;
    props_bridge.scene = (SstScene){0}; captured = captured_event = (SstProp){0};
    setup(d);
    actors[0] = actor;
    for (unsigned i = 1; i < ACTORS; i++) {
        uint64_t a = arena_lo + 0x10000 + (uint64_t)(i - 1) * 0x2000;
        memcpy((void *)(uintptr_t)a, (void *)(uintptr_t)actor, d->allocation);
        w32(a + 8, 100 + i); put16(a + 0x136, (uint16_t)(10 + i));
        put64(a + 0x18, player + 0x18); put64(a + 0x20, 0); put64(a + 0x30, 0); put64(a + 0x38, a);
        put64(actors[i - 1] + 0x30, a + 0x18);
        pose_at(a, 200.0f + (float)i * 60, 1.5f, 300);
        actors[i] = a;
    }
    BenchRun r = {0}; uint64_t h = 0xcbf29ce484222325ull;
    unsigned sends0 = sends, events0 = event_sends, presented0 = 0; roster_calls = 0; bench_originals = 0;
    uint32_t carry_seq = 0, place_seq = 0; double tick_total = 0, exec_total = 0;
    for (unsigned t = 0; t < TICKS; t++) {
        now_ms = 2000 + (uint64_t)t * 33;
        local.pose.tick = 100 + t; local.pose.pos[0] = 10.0f + (float)t * 2;
        // Link: carry one of six barrels for 25 ticks, throw it, it rolls (decaying) for 30 ticks.
        unsigned phase = t % 60, mine = 1 + (t / 60) % LOCAL_SET;
        if (phase == 0) hold_actor(mine);
        if (phase < 25) pose_at(actors[mine], local.pose.pos[0], 101.5f, 20);
        if (phase == 25) release_actor(mine);
        if (phase >= 25) {
            float vx = phase < 55 ? 8.0f * (float)(55 - phase) / 30.0f : 0;
            velocity_at(actors[mine], vx);
            float x; memcpy(&x, (void *)(uintptr_t)(actors[mine] + 0x144), sizeof x);
            pose_at(actors[mine], x + vx, 1.5f, 20);
        }
        // Teammate 2 carries barrel 20 at 30 Hz, putting it down for 30 ticks every 150.
        bool down = t % 150 >= 120;
        displayed.pos[0] = 1000.0f + (float)t; body_visible = true;
        if (t > 5) { SstProp p = remote_packet(CARRIED, 2, ++carry_seq, down ? SST_PROP_PLACE : SST_PROP_CARRY, displayed.pos[0]); prop_incoming(&p, NULL); }
        // Teammate 3 re-places one of four barrels every 15 ticks (its 500 ms PLACE cadence).
        if (t > 5 && t % 15 == 0) {
            unsigned k = PLACED + (t / 15) % 4;
            SstProp p = remote_packet(k, 3, ++place_seq, SST_PROP_PLACE, 500.0f + (float)(t % 90)); prop_incoming(&p, NULL);
        }
        double t0 = now_s();
        prop_tick(local, 1, true, false);
        double t1 = now_s();
        for (unsigned i = 0; i < ACTORS; i++) { cpu.x[0] = actors[i]; cpu.x[1] = 0x1234; prop_execute(&cpu, bench_original); }
        double t2 = now_s();
        tick_total += t2 - t0; exec_total += t2 - t1;
        // Result: every own send and event, the bindings' flags and every actor's native position.
        h = fnv(h, &sends, sizeof sends); h = fnv(h, &event_sends, sizeof event_sends);
        h = fnv(h, &captured.sequence, 4); h = fnv(h, &captured.phase, sizeof captured.phase); h = fnv(h, captured.pos, sizeof captured.pos);
        h = fnv(h, &captured_event.sequence, 4); h = fnv(h, &captured_event.phase, sizeof captured_event.phase);
        h = fnv(h, captured_event.pos, sizeof captured_event.pos);
        for (unsigned i = 0; i < ACTORS; i++) {
            PropBinding *b = prop_binding(actors[i]);
            uint8_t flags = b ? (uint8_t)(1 | b->local_held << 1 | b->local_placed << 2 | b->remote_held << 3 | b->has_observed << 4 |
                                          b->has_release_origin << 5 | b->rest.ready << 6) : 0;
            h = fnv(h, &flags, 1); h = fnv(h, (void *)(uintptr_t)(actors[i] + 0x144), 12);
        }
    }
    presented0 = (unsigned)(sst_prop_presentation_stats.carried_presented + sst_prop_presentation_stats.placed_presented);
    r.tick_us = tick_total / TICKS * 1e6; r.execute_us = exec_total / TICKS * 1e6; r.hash = h;
    r.sends = sends - sends0; r.events = event_sends - events0; r.rosters = roster_calls; r.presented = presented0;
    assert(props_bridge.enabled && sst_prop_discovery_stats.last_bindings == ACTORS);
    finish();
    return r;
}

int main(int argc, char **argv) {
    unsigned repeat = argc > 1 ? (unsigned)atoi(argv[1]) : 1;
    if (!repeat) repeat = 1;
    BenchRun best = {.tick_us = 1e30, .execute_us = 1e30}, first = {0};
    for (unsigned r = 0; r < repeat + 1; r++) { // run 0 is the twin reference
        BenchRun run = timeline();
        if (!r) { first = run; continue; }
        if (run.hash != first.hash || run.sends != first.sends || run.events != first.events) {
            fprintf(stderr, "FAIL prop bench run %u differs from its twin\n", r); return 1;
        }
        if (run.tick_us < best.tick_us) best.tick_us = run.tick_us;
        if (run.execute_us < best.execute_us) best.execute_us = run.execute_us;
    }
    // The timeline must exercise the paths it claims: CARRY/THROW/PLACE sends, events, presentation.
    if (first.sends < 200 || first.events < 20 || first.presented < 100) {
        fprintf(stderr, "FAIL prop bench coverage: %u sends, %u events, %u presented\n", first.sends, first.events, first.presented);
        return 1;
    }
    printf("prop_bridge_bench: %u bound barrels, 3 teammates, %u ticks (best of %u):\n", ACTORS, TICKS, repeat);
    printf("prop_bridge_bench:   world tick: prop_tick + %u prop_execute       %8.2f us  hash %016llx\n", ACTORS, best.tick_us,
           (unsigned long long)first.hash);
    printf("prop_bridge_bench:   of which %u prop_execute callbacks           %8.2f us\n", ACTORS, best.execute_us);
    printf("prop_bridge_bench:   per tick: %.1f roster snapshots (sst_net_players), %u sends + %u events in %u ticks, %u presented\n",
           (double)first.rosters / TICKS, first.sends, first.events, TICKS, first.presented);
    puts("prop_bridge_bench_test: twin runs identical PASS");
    return 0;
}
