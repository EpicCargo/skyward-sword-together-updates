// SPDX-License-Identifier: MIT
// CPU replica of the engine's enemy animation pass (engine runtime/hle/sst_world.c enemy_anim) with
// guest memory replaced by plain arrays. old_anim is the previous actor selection verbatim (a
// pairwise O(n^2) anim_actor_unique per actor, in both the owner/sender and follower loops);
// new_anim is the current one (anim_actor_unique backed by one lazy actors_ambiguous O(n) pass).
// Both record which actors each loop would read/steer, in order, and must agree exactly. Unlike the
// follower's check, the uniqueness check here runs only after sst_anim_layout (the real client
// table) and liveness pass, but still compares against every discovered actor, live or not.
// Timings are only meaningful unsanitized: ./build/anim_lookup_bench [repeats].
#include "../src/sst_enemy_anim.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static unsigned failures, checks;
#define CHECK(x) do { checks++; if (!(x)) { failures++; fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }
static uint32_t seed = 0xa417e5u;
static uint32_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }

// ---- engine state replica: discovered actors (find_actors) and their liveness
typedef struct { uint64_t address, key; uint32_t instance; uint16_t profile; } Actor;
static Actor actors[SST_ENEMIES];
static bool live_mem[SST_ENEMIES];
static unsigned actor_count;
static bool motion_actor_live(const Actor *a, uint8_t room) { (void)room; return live_mem[a->address]; }

// What each loop did, in order: (branch << 16) | actor index.
static uint32_t trace[2][2 * SST_ENEMIES];
static unsigned traced[2];
static void visit(unsigned which, unsigned branch, unsigned i) { trace[which][traced[which]++] = branch << 16 | i; }

// ---- previous engine selection (verbatim)
static bool old_anim_actor_unique(unsigned i) {
    for (unsigned j = 0; j < actor_count; j++)
        if (j != i && actors[j].key == actors[i].key && actors[j].profile == actors[i].profile) return false;
    return true;
}
static void old_anim(bool sender, uint8_t room) {
    if (sender) {
        for (unsigned i = 0; i < actor_count; i++) {
            const Actor *a = &actors[i];
            if (!sst_anim_layout(a->profile) || !motion_actor_live(a, room) || !old_anim_actor_unique(i)) continue;
            visit(0, 1, i);
        }
    } else {
        for (unsigned i = 0; i < actor_count; i++) {
            const Actor *a = &actors[i];
            if (!sst_anim_layout(a->profile) || !motion_actor_live(a, room) || !old_anim_actor_unique(i)) continue;
            visit(0, 2, i);
        }
    }
}

// ---- current engine selection (verbatim actors_ambiguous and anim_actor_unique)
static void actors_ambiguous(bool out[SST_ENEMIES]) {
    enum { SLOTS = 4 * SST_ENEMIES }; // power of two, load <= 1/4
    uint16_t first[SLOTS]; // actors[] index + 1 of the first actor seen with a key/profile pair
    memset(first, 0, sizeof first);
    for (unsigned i = 0; i < actor_count; i++) {
        out[i] = false;
        uint64_t h = (actors[i].key ^ (uint64_t)actors[i].profile << 48) * 0x9e3779b97f4a7c15ull;
        for (unsigned at = (unsigned)(h >> 54) & (SLOTS - 1);; at = (at + 1) & (SLOTS - 1)) {
            unsigned f = first[at];
            if (!f) { first[at] = (uint16_t)(i + 1); break; }
            if (actors[f - 1].key == actors[i].key && actors[f - 1].profile == actors[i].profile) {
                out[i] = out[f - 1] = true; break;
            }
        }
    }
}
static bool anim_actor_unique(unsigned i, bool ambiguous[SST_ENEMIES], bool *marked) {
    if (!*marked) { actors_ambiguous(ambiguous); *marked = true; }
    return !ambiguous[i];
}
static void new_anim(bool sender, uint8_t room) {
    bool ambiguous[SST_ENEMIES], marked = false;
    if (sender) {
        for (unsigned i = 0; i < actor_count; i++) {
            const Actor *a = &actors[i];
            if (!sst_anim_layout(a->profile) || !motion_actor_live(a, room) || !anim_actor_unique(i, ambiguous, &marked)) continue;
            visit(1, 1, i);
        }
    } else {
        for (unsigned i = 0; i < actor_count; i++) {
            const Actor *a = &actors[i];
            if (!sst_anim_layout(a->profile) || !motion_actor_live(a, room) || !anim_actor_unique(i, ambiguous, &marked)) continue;
            visit(1, 2, i);
        }
    }
}

// Both branches of one pass over the current table; true when old and new selected the same actors.
static unsigned passes, agreed, selected_total;
static bool compare(void) {
    bool same = true;
    for (unsigned sender = 0; sender < 2; sender++) {
        traced[0] = traced[1] = 0;
        old_anim(sender, 1);
        new_anim(sender, 1);
        passes++;
        bool ok = traced[0] == traced[1] && !memcmp(trace[0], trace[1], traced[0] * sizeof trace[0][0]);
        if (ok) agreed++; else same = false;
        selected_total += traced[0];
    }
    return same;
}

// ---- tables
enum { BC = 0x17e }; // the one profile with an animation layout (Bokoblin)
static const uint16_t other_profiles[] = {0x14f, 0x156, 0x158, 0x17d, 0x17f, 0x27e};
static uint16_t pick_profile(unsigned layout_share) { // layout_share in 1/8ths
    return rnd() % 8 < layout_share ? BC : other_profiles[rnd() % (sizeof other_profiles / sizeof *other_profiles)];
}
static void put(unsigned i, uint64_t key, uint16_t profile, bool live) {
    actors[i] = (Actor){i, key, 1000 + i, profile};
    live_mem[i] = live;
}
// Random table: keys drawn from a pool (small pools force duplicates), random profiles and liveness.
static void random_table(unsigned count, unsigned key_pool, unsigned layout_share, unsigned live_share) {
    actor_count = count;
    for (unsigned i = 0; i < count; i++) {
        unsigned k = rnd() % key_pool;
        put(i, sst_world_enemy_key(BC, (uint16_t)k, k * 7u), pick_profile(layout_share), rnd() % 8 < live_share);
    }
}

// Branch coverage from the reference: supported+live actors that were unique / shadowed by a live
// duplicate / shadowed only by non-live duplicates, and duplicates only across profiles.
static unsigned seen_unique, seen_dup_live, seen_dup_dead_only, seen_profile_twin, seen_no_layout, seen_not_live;
static void cover(void) {
    for (unsigned i = 0; i < actor_count; i++) {
        if (!sst_anim_layout(actors[i].profile)) { seen_no_layout++; continue; }
        if (!live_mem[i]) { seen_not_live++; continue; }
        bool dup_live = false, dup_dead = false, twin = false;
        for (unsigned j = 0; j < actor_count; j++) {
            if (j == i || actors[j].key != actors[i].key) continue;
            if (actors[j].profile != actors[i].profile) twin = true;
            else if (live_mem[j]) dup_live = true;
            else dup_dead = true;
        }
        if (dup_live) seen_dup_live++;
        else if (dup_dead) seen_dup_dead_only++;
        else { seen_unique++; if (twin) seen_profile_twin++; }
    }
}
static void check_table(const char *name) {
    cover();
    if (!compare()) fprintf(stderr, "anim_lookup: mismatch on %s (%u actors)\n", name, actor_count);
}

static void edge_cases(void) {
    actor_count = 0; check_table("empty");
    actor_count = 1; put(0, 42, BC, true); check_table("one");
    actor_count = 1; put(0, 42, BC, false); check_table("one dead");
    actor_count = 2; put(0, 42, BC, true); put(1, 42, BC, true); check_table("two live twins");
    actor_count = 2; put(0, 42, BC, true); put(1, 42, BC, false); check_table("live + dead duplicate");
    actor_count = 2; put(0, 42, BC, false); put(1, 42, BC, true); check_table("dead duplicate first");
    actor_count = 2; put(0, 42, BC, true); put(1, 42, 0x14f, true); check_table("same key, other profile");
    actor_count = 2; put(0, 42, BC, true); put(1, 42, 0x14f, false); check_table("same key, other unsupported profile");
    actor_count = 3; put(0, 42, BC, true); put(1, 43, BC, true); put(2, 42, BC, true); check_table("split triple");
    actor_count = 3; put(0, 0, BC, true); put(1, 0, BC, true); put(2, 1, BC, true); check_table("zero key");
    // Same hash input for different key/profile pairs: key ^ profile << 48 collides, the pairs differ.
    actor_count = 2;
    put(0, 0x1234, BC, true); put(1, 0x1234 ^ ((uint64_t)(BC ^ 0x14f) << 48), 0x14f, true);
    check_table("hash-input collision across profiles");
    actor_count = 3;
    put(0, 0x1234, BC, true); put(1, 0x1234 ^ ((uint64_t)(BC ^ 0x14f) << 48), 0x14f, true); put(2, 0x1234, BC, true);
    check_table("hash-input collision plus real duplicate");
    // Same key, other profile, landing in the same open-addressing slot: only the profile compare
    // keeps them apart (searched over keys and profiles).
    unsigned found = 0;
    for (unsigned tries = 0; found < 8 && tries < (1u << 24); tries++) {
        uint64_t key = (uint64_t)rnd() << 32 | rnd(), m = 0x9e3779b97f4a7c15ull;
        uint16_t other = (uint16_t)rnd(); // any other profile (unsupported ones are still compared)
        if (other == BC) continue;
        if ((((key ^ (uint64_t)BC << 48) * m) >> 54 & (4 * SST_ENEMIES - 1)) != (((key ^ (uint64_t)other << 48) * m) >> 54 & (4 * SST_ENEMIES - 1))) continue;
        actor_count = 2; put(0, key, found & 1 ? other : BC, true); put(1, key, found & 1 ? BC : other, true);
        check_table("same key and slot, other profile");
        actor_count = 3; put(2, key, BC, found & 2); check_table("same key and slot, other profile, plus a twin");
        found++;
    }
    CHECK(found == 8);
    // Full tables: all unique, all identical, all identical but one, pairs, every other one dead.
    actor_count = SST_ENEMIES;
    for (unsigned i = 0; i < SST_ENEMIES; i++) put(i, sst_world_enemy_key(BC, (uint16_t)i, i), BC, true);
    check_table("256 unique");
    for (unsigned i = 0; i < SST_ENEMIES; i++) put(i, 7, BC, true);
    check_table("256 identical");
    put(SST_ENEMIES - 1, 8, BC, true); check_table("255 identical + 1");
    put(0, 9, BC, true); put(SST_ENEMIES - 1, 9, BC, false); check_table("first/last pair, last dead");
    for (unsigned i = 0; i < SST_ENEMIES; i++) put(i, i / 2, BC, true);
    check_table("256 in pairs");
    for (unsigned i = 0; i < SST_ENEMIES; i++) put(i, i / 2, BC, i % 2);
    check_table("pairs, first of each dead");
    for (unsigned i = 0; i < SST_ENEMIES; i++) put(i, sst_world_enemy_key(BC, (uint16_t)i, i), i % 2 ? BC : 0x14f, true);
    check_table("alternating supported");
    for (unsigned i = 0; i < SST_ENEMIES; i++) put(i, i % 2, i % 2 ? BC : 0x14f, true);
    check_table("two keys over two profiles");
    // Keys that differ only in their top bits, half of them dead.
    for (unsigned i = 0; i < SST_ENEMIES; i++) put(i, (uint64_t)i << 54, BC, rnd() % 2);
    check_table("high-bit keys");
}

static void equivalence(void) {
    edge_cases();
    const unsigned counts[] = {0, 1, 2, 3, 5, 17, 64, 128, 255, 256};
    const unsigned pools[] = {1, 2, 4, 16, 64, 256, 1u << 20};
    unsigned rounds = 0;
    for (unsigned c = 0; c < sizeof counts / sizeof *counts; c++)
        for (unsigned p = 0; p < sizeof pools / sizeof *pools; p++)
            for (unsigned layout = 0; layout <= 8; layout += 2)
                for (unsigned live = 0; live <= 8; live += 4)
                    for (unsigned r = 0; r < 6; r++) {
                        random_table(counts[c], pools[p], layout, live);
                        check_table("random");
                        rounds++;
                    }
    // Fully random sizes and mixes.
    for (unsigned r = 0; r < 4000; r++) {
        random_table(rnd() % (SST_ENEMIES + 1), 1 + rnd() % 300, rnd() % 9, rnd() % 9);
        check_table("random mix");
        rounds++;
    }
    CHECK(passes == agreed);
    CHECK(seen_unique && seen_dup_live && seen_dup_dead_only && seen_profile_twin && seen_no_layout && seen_not_live);
    CHECK(selected_total > 100000);
    printf("anim_lookup: branches reached: unique %u (with a profile twin %u), live duplicate %u, dead-only duplicate %u, "
           "no layout %u, not live %u\n", seen_unique, seen_profile_twin, seen_dup_live, seen_dup_dead_only, seen_no_layout,
           seen_not_live);
    printf("anim_lookup: %u/%u passes identical over %u tables (old O(n^2) per actor vs one O(n) pass), %u actors selected\n",
           agreed, passes, rounds, selected_total);
}

// One animation pass's selection over 256 actors, each loop.
static void time_table(const char *name, unsigned repeats) {
    double t[2] = {0, 0};
    for (unsigned r = 0; r < repeats; r++)
        for (unsigned which = 0; which < 2; which++) {
            traced[0] = traced[1] = 0;
            double t0 = now_s();
            if (which) new_anim(true, 1); else old_anim(true, 1);
            t[which] += now_s() - t0;
        }
    CHECK(compare());
    printf("anim_lookup: per sender pass, %u actors (%s): old %.2f us -> new %.2f us\n",
           actor_count, name, t[0] / repeats * 1e6, t[1] / repeats * 1e6);
}
static void timing(unsigned repeats) {
    actor_count = SST_ENEMIES;
    for (unsigned i = 0; i < SST_ENEMIES; i++) put(i, sst_world_enemy_key(BC, (uint16_t)i, i), BC, true);
    time_table("all supported, live, unique", repeats);
    for (unsigned i = 0; i < SST_ENEMIES; i++)
        put(i, sst_world_enemy_key(BC, (uint16_t)i, i), i % 4 ? other_profiles[i % 6] : BC, true);
    time_table("1/4 supported", repeats);
}

int main(int argc, char **argv) {
    unsigned repeats = argc > 1 ? (unsigned)atoi(argv[1]) : 2000;
    equivalence();
    timing(repeats ? repeats : 1);
    printf("anim_lookup_test: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
