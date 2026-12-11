// SPDX-License-Identifier: MIT
// CPU replica of the engine's enemy-motion follower loop (engine runtime/hle/sst_world.c
// follow_frame_body) with guest memory replaced by plain arrays. old_follow is the previous loop
// verbatim (pairwise O(n^2) ambiguity check and a linear track search); new_follow is the current
// one (one O(n) duplicate pass, hinted sst_motion_track). Both run over the same real
// SstMotionState (sst_motion_observe_at / sst_motion_receive, as the 30 Hz tick fills it) and must
// write identical transforms. Timings are only meaningful unsanitized: ./build/follow_lookup_bench.
#include "../src/sst_enemy_motion.h"
#include "../src/sst_net.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static unsigned failures, checks;
#define CHECK(x) do { checks++; if (!(x)) { failures++; fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }
static uint64_t fnv(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001b3ull; }
    return h;
}
static uint32_t seed = 0x1f0110u;
static uint32_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }

// ---- engine state replica: discovered actors and their native transforms (guest +0x144/+0x13c/+0x1e8)
typedef struct { uint64_t address, key; uint32_t instance; uint16_t profile; } Actor;
typedef struct { bool live; float pos[3]; int16_t rot[3]; float vel[3]; } Native;
static Actor actors[SST_ENEMIES];
static Native native_mem[SST_ENEMIES];
static unsigned actor_count;
static SstMotionState motion;
static unsigned motion_applied;
static const char *team = "team";
static const SstScene area = {.stage = "F100", .room = 1, .layer = 0};
static bool motion_actor_live(const Actor *a) { return native_mem[a->address].live; }

// Verbatim engine motion_source_live (sst_game_team() is the fixed team here).
static bool motion_source_live(const SstMotionTrack *track, const SstPlayer *players,
                              int count, uint64_t now) {
    bool previous = track->from != motion.owner;
    if (previous && (track->from != motion.previous_owner || now < motion.owner_since_ms ||
        now - motion.owner_since_ms > SST_MOTION_HANDOFF_MS)) return false;
    for (int i = 0; i < count; i++) {
        const SstPlayer *p = &players[i];
        if (!p->active || p->id != track->from || !p->has_pose ||
            p->presence_generation != track->presence_generation || strcmp(p->team, team) ||
            !sst_world_same_area(&p->scene, &motion.scene) || !p->pose.health ||
            p->pose_time_ms > now || now - p->pose_time_ms > SST_MOTION_FRESH_MS) continue;
        return previous ? (p->pose.equip_flags & 0xa0) == SST_MOTION_CAPABLE :
            sst_motion_eligible(p->pose.equip_flags, p->pose.health, p->pose_time_ms, now);
    }
    return false;
}
// The part of the loop after the track is chosen, shared verbatim by both versions.
static void apply(const Actor *a, const SstMotionTrack *track, const SstPlayer *players, int count, uint64_t now) {
    float pos[3], velocity[3]; int16_t rotation[3];
    if (!track || !motion_source_live(track, players, count, now) ||
        !sst_motion_sample(&motion, a->key, a->instance, now, pos, rotation, velocity)) return;
    bool valid = true;
    for (unsigned j = 0; j < 3; j++)
        if (!isfinite(pos[j]) || fabsf(pos[j]) > 1e6f ||
            !isfinite(velocity[j]) || fabsf(velocity[j]) > 1000) valid = false;
    if (!valid) return;
    Native *n = &native_mem[a->address];
    float native[3], corrected[3];
    memcpy(native, n->pos, sizeof native);
    bool native_ok = true;
    for (unsigned j = 0; j < 3; j++) if (!isfinite(native[j]) || fabsf(native[j]) > 1e6f) native_ok = false;
    SstMotionReconcile mode = native_ok ? sst_motion_reconcile(native, pos, corrected) : SST_MOTION_SNAP;
    if (!native_ok) memcpy(corrected, pos, sizeof corrected);
    if (mode != SST_MOTION_KEEP) memcpy(n->pos, corrected, sizeof corrected);
    if (mode == SST_MOTION_SNAP) {
        memcpy(n->rot, rotation, sizeof rotation);
        memcpy(n->vel, velocity, sizeof velocity);
    }
    motion_applied++;
}

// ---- previous engine loop (verbatim selection)
static void old_follow(const SstPlayer *players, int count, uint64_t now) {
    for (unsigned i = 0; i < actor_count; i++) {
        const Actor *a = &actors[i];
        if (!motion_actor_live(a)) continue;
        bool ambiguous = false;
        for (unsigned j = 0; j < actor_count; j++)
            if (j != i && actors[j].key == a->key && actors[j].profile == a->profile) ambiguous = true;
        if (ambiguous) continue;
        const SstMotionTrack *track = NULL;
        for (unsigned j = 0; j < SST_ENEMIES; j++) {
            const SstMotionTrack *candidate = &motion.actors[j];
            if (candidate->used && candidate->has_target && candidate->key == a->key &&
                candidate->instance == a->instance && candidate->profile == a->profile) {
                track = candidate; break;
            }
        }
        apply(a, track, players, count, now);
    }
}

// ---- current engine loop (verbatim actors_ambiguous and selection)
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
static void new_follow(const SstPlayer *players, int count, uint64_t now) {
    bool ambiguous[SST_ENEMIES], marked = false;
    for (unsigned i = 0; i < actor_count; i++) {
        const Actor *a = &actors[i];
        if (!motion_actor_live(a)) continue;
        if (!marked) { actors_ambiguous(ambiguous); marked = true; }
        if (ambiguous[i]) continue;
        const SstMotionTrack *track = sst_motion_track(&motion, a->key, a->instance);
        if (track && track->profile != a->profile) track = NULL;
        apply(a, track, players, count, now);
    }
}

// ---- scenario
static const uint16_t profiles[] = {0x14f, 0x156, 0x158, 0x15a, 0x15c, 0x15f, 0x162, 0x163};
static uint64_t make_key(uint16_t profile, unsigned id, uint32_t params) { return sst_world_enemy_key(profile, (uint16_t)id, params); }
static SstPlayer players[3];
static void set_players(uint64_t now) {
    memset(players, 0, sizeof players);
    for (unsigned p = 0; p < 3; p++) {
        players[p].active = players[p].has_pose = true; players[p].id = (uint16_t)(2 + p);
        players[p].presence_generation = 1; players[p].scene = area;
        snprintf(players[p].team, sizeof players[p].team, "%s", team);
        players[p].pose.health = players[p].pose.max_health = 24;
        players[p].pose.equip_flags = SST_MOTION_CAPABLE; players[p].pose_time_ms = now;
    }
}
// Discovery: count actors, with the given share of duplicates, profile twins and non-live entries.
static void discover(unsigned count, unsigned frame, bool stress) {
    actor_count = count;
    for (unsigned i = 0; i < count; i++) {
        uint16_t profile = profiles[i % 8];
        // Churn: a few actors get new ids over time, so the track table fills with retired keys.
        unsigned id = stress ? i + 1 + 300 * ((frame / 40 + i) % 3 == 0 ? frame / 40 : 0) : i + 1;
        actors[i] = (Actor){i, make_key(profile, id, i & 0xff), 1000 + i, profile};
        native_mem[i].live = !stress || (i % 13) != 5;
        if (stress) {
            if (i % 17 == 3 && i > 0) actors[i].key = actors[i - 1].key, actors[i].profile = actors[i - 1].profile; // duplicate
            if (i % 31 == 7 && i > 1) actors[i].key = actors[i - 2].key, actors[i].profile = actors[i - 2].profile; // another copy
            if (i % 29 == 11 && i > 0) { // profile twin: same key and instance, another profile
                actors[i].key = actors[i - 1].key; actors[i].instance = actors[i - 1].instance; actors[i].profile = profiles[(i + 3) % 8];
            }
        }
    }
}
static void reset_native(unsigned frame) {
    for (unsigned i = 0; i < SST_ENEMIES; i++) {
        native_mem[i].pos[0] = 10.0f * i; native_mem[i].pos[1] = 0; native_mem[i].pos[2] = 5.0f * frame;
        if (i % 41 == 13) native_mem[i].pos[1] = NAN; // corrupt native transform: snap path
        native_mem[i].rot[0] = native_mem[i].rot[2] = 0; native_mem[i].rot[1] = (int16_t)(i * 99);
        native_mem[i].vel[0] = native_mem[i].vel[1] = native_mem[i].vel[2] = 0;
    }
}
// The 30 Hz tick: observe live actors, accept the owner's corrections (some actors fall silent).
static uint32_t sequence;
static void tick(uint64_t now, unsigned frame, uint16_t owner, uint16_t from, uint32_t generation, bool stress) {
    sst_motion_begin_at(&motion, &area, 1, owner, now);
    for (unsigned i = 0; i < actor_count; i++) {
        if (!motion_actor_live(&actors[i])) continue;
        sst_motion_observe_at(&motion, actors[i].key, actors[i].instance, actors[i].profile, native_mem[i].pos, native_mem[i].rot);
    }
    if (frame % 6) return;
    sequence++;
    for (unsigned i = 0; i < actor_count; i++) {
        if (stress && i % 11 == 4 && frame > 60) continue;     // timed out after a while
        if (stress && i % 19 == 2) continue;                   // never received: track without a target
        SstEnemyMotion m = {.scene = area, .key = actors[i].key, .profile = actors[i].profile, .sequence = sequence,
                            .from = from, .presence_generation = generation, .received_ms = now};
        m.pos[0] = 10.0f * i + (float)(rnd() % 900); m.pos[2] = 5.0f * frame + (float)(i % 7) * 40;
        m.rot[1] = (int16_t)(i * 101 + frame); m.velocity[0] = 1;
        sst_motion_receive(&motion, &m, now);
    }
}
static uint64_t snapshot(uint64_t h) {
    h = fnv(h, &motion_applied, sizeof motion_applied);
    for (unsigned i = 0; i < SST_ENEMIES; i++) h = fnv(h, &native_mem[i], sizeof native_mem[i]);
    return h;
}
// Runs one follower pass with each loop from the same native state; returns whether they agreed.
static bool compare_pass(uint64_t now, unsigned frame, uint64_t *h) {
    reset_native(frame); motion_applied = 0;
    old_follow(players, 3, now);
    uint64_t a = snapshot(0xcbf29ce484222325ull);
    unsigned applied = motion_applied;
    reset_native(frame); motion_applied = 0;
    new_follow(players, 3, now);
    uint64_t b = snapshot(0xcbf29ce484222325ull);
    *h = fnv(*h, &b, sizeof b);
    return a == b && applied == motion_applied;
}

// Which branch each live actor takes (from the reference selection), so the scenario provably reaches all.
static unsigned seen_ambiguous, seen_untracked, seen_instance, seen_profile, seen_no_target, seen_stale, seen_source;
static void cover(uint64_t now) {
    for (unsigned i = 0; i < actor_count; i++) {
        const Actor *a = &actors[i];
        if (!motion_actor_live(a)) continue;
        bool ambiguous = false;
        for (unsigned j = 0; j < actor_count; j++)
            if (j != i && actors[j].key == a->key && actors[j].profile == a->profile) ambiguous = true;
        if (ambiguous) { seen_ambiguous++; continue; }
        const SstMotionTrack *t = NULL;
        for (unsigned j = 0; j < SST_ENEMIES; j++) if (motion.actors[j].used && motion.actors[j].key == a->key) t = &motion.actors[j];
        float p[3], v[3]; int16_t r[3];
        if (!t) seen_untracked++;
        else if (!t->has_target) seen_no_target++;
        else if (t->instance != a->instance) seen_instance++;
        else if (t->profile != a->profile) seen_profile++;
        else if (!motion_source_live(t, players, 3, now)) seen_source++;
        else if (!sst_motion_sample(&motion, a->key, a->instance, now, p, r, v)) seen_stale++;
    }
}
static void equivalence(void) {
    uint64_t h = 0xcbf29ce484222325ull;
    unsigned passes = 0, agreed = 0, applied_total = 0;
    const unsigned counts[] = {0, 1, 2, 37, 255, 256};
    for (unsigned c = 0; c < sizeof counts / sizeof *counts; c++)
        for (unsigned stress = 0; stress < 2; stress++) {
            memset(&motion, 0, sizeof motion);
            sequence = 0;
            for (unsigned frame = 0; frame < 240; frame++) {
                uint64_t now = 100000 + frame * 16;
                discover(counts[c], frame, stress);
                set_players(now);
                // Source changes: dead owner, reconnect (new presence), stale pose, handoff to player 3
                // with the previous owner still finishing its tracks, then a handoff that outlives the grace.
                uint16_t owner = 2, from = 2; uint32_t generation = 1;
                if (stress && frame >= 90 && frame < 100) players[0].pose.health = 0;
                if (stress && frame >= 100 && frame < 120) { players[0].presence_generation = 2; generation = frame < 110 ? 1 : 2; }
                if (stress && frame >= 120 && frame < 130) players[0].pose_time_ms = now - SST_MOTION_FRESH_MS - 1;
                if (stress && frame >= 150) { owner = 3; from = frame < 156 ? 2 : 3; }
                if (stress && frame >= 200) { players[0].pose.equip_flags = 0x80; }
                tick(now, frame, owner, from, generation, stress);
                for (unsigned pass = 0; pass < 2; pass++) { // native input frames between ticks
                    uint64_t at = now + 8 * pass;
                    // Respawned since the tick: the follow pass rediscovers a new instance under the same key.
                    if (stress && pass == 1)
                        for (unsigned i = 9; i < actor_count; i += 23) actors[i].instance += 7;
                    passes++;
                    if (compare_pass(at, frame, &h)) agreed++;
                    cover(at);
                    applied_total += motion_applied;
                }
            }
            // Stale and colliding hints: wipe the hint table (a stale or zeroed table must change nothing).
            if (stress) {
                for (unsigned i = 0; i < SST_MOTION_HINTS; i++) motion.hint[i] = (uint16_t)(rnd() % (SST_ENEMIES + 2));
                for (unsigned pass = 0; pass < 4; pass++) {
                    uint64_t now = 100000 + 240 * 16 + pass * 8;
                    passes++;
                    if (compare_pass(now, 240, &h)) agreed++;
                }
                memset(motion.hint, 0, sizeof motion.hint);
                passes++;
                if (compare_pass(100000 + 240 * 16 + 40, 240, &h)) agreed++;
            }
        }
    CHECK(passes == agreed);
    CHECK(seen_ambiguous && seen_untracked && seen_instance && seen_profile && seen_no_target && seen_stale && seen_source);
    printf("follow_lookup: branches reached: ambiguous %u, untracked %u, no target %u, other instance %u, other profile %u, "
           "source not live %u, timed out %u\n", seen_ambiguous, seen_untracked, seen_no_target, seen_instance, seen_profile,
           seen_source, seen_stale);
    CHECK(applied_total > 10000); // the scenario really applies corrections
    printf("follow_lookup: %u/%u follower passes identical (old O(n^2) + linear scan vs O(n) + hinted lookup), "
           "%u corrections applied, hash %016llx\n", agreed, passes, applied_total, (unsigned long long)h);
}

// 256 live, unique, tracked enemies with a fresh owner: the per-pass cost of each loop.
static void timing(unsigned repeats) {
    memset(&motion, 0, sizeof motion);
    sequence = 0;
    uint64_t now = 500000;
    discover(SST_ENEMIES, 0, false);
    set_players(now);
    tick(now, 0, 2, 2, 1, false);
    double t[2] = {0, 0};
    for (unsigned r = 0; r < repeats; r++)
        for (unsigned which = 0; which < 2; which++) {
            reset_native(0); motion_applied = 0;
            double t0 = now_s();
            if (which) new_follow(players, 3, now + 8); else old_follow(players, 3, now + 8);
            t[which] += now_s() - t0;
            CHECK(motion_applied == SST_ENEMIES);
        }
    // Selection only (ambiguity + track lookup), without sampling and reconciling.
    double s[2] = {0, 0};
    volatile uintptr_t sink = 0;
    for (unsigned r = 0; r < repeats; r++) {
        double t0 = now_s();
        for (unsigned i = 0; i < actor_count; i++) {
            const Actor *a = &actors[i];
            bool ambiguous = false;
            for (unsigned j = 0; j < actor_count; j++)
                if (j != i && actors[j].key == a->key && actors[j].profile == a->profile) ambiguous = true;
            if (ambiguous) continue;
            for (unsigned j = 0; j < SST_ENEMIES; j++) {
                const SstMotionTrack *c = &motion.actors[j];
                if (c->used && c->has_target && c->key == a->key && c->instance == a->instance && c->profile == a->profile) { sink += (uintptr_t)c; break; }
            }
        }
        double t1 = now_s();
        bool amb[SST_ENEMIES];
        actors_ambiguous(amb);
        for (unsigned i = 0; i < actor_count; i++) {
            if (amb[i]) continue;
            const SstMotionTrack *c = sst_motion_track(&motion, actors[i].key, actors[i].instance);
            if (c && c->profile == actors[i].profile) sink += (uintptr_t)c;
        }
        double t2 = now_s();
        s[0] += t1 - t0; s[1] += t2 - t1;
    }
    (void)sink;
    printf("follow_lookup: per follower pass, %u actors: old %.2f us -> new %.2f us (selection only: %.2f us -> %.2f us)\n",
           SST_ENEMIES, t[0] / repeats * 1e6, t[1] / repeats * 1e6, s[0] / repeats * 1e6, s[1] / repeats * 1e6);
}

int main(int argc, char **argv) {
    unsigned repeats = argc > 1 ? (unsigned)atoi(argv[1]) : 2000;
    equivalence();
    timing(repeats ? repeats : 1);
    printf("follow_lookup_test: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
