// Seeded session-lifecycle soak: the real embedded host, the real network client (through a
// fault-injecting loopback proxy) and three raw protocol peers, driven through disconnects,
// same/new-ID reconnects, scene changes, death/reload, idle, host restarts, tick wraparound
// and malformed frames in both directions, cutscenes, consumer stalls with queue overflow,
// slow readers and carried props. A deterministic pure-logic fuzz of the remote playout path
// runs first. Loopback only (POSIX sockets; not in the Windows network test list); no game,
// assets or saves.
//
// The event schedule is seeded, but real sockets, threads and clocks make the interleaving
// vary between runs; invariants only judge outcomes outside short settling windows.
// Invariants: no cross-area or cross-presence pose/display/prop carry-over, departed peers
// vanish, presence generations advance, own-client and same-session IDs survive reconnects,
// reconnects succeed once the host is reachable, the client never stops as FAILED, motion
// ownership matches ground truth, cached progress converges, queues and heap stay bounded.
// Streamed skeletons (SKEL 0x12): raw peers and the real client send tagged segment pairs
// (reordered, duplicated, segment 1 first or lost, stale ticks, restarted counters, wrapping
// ticks, malformed and over/undersized segments, skeletons before the first pose in an area).
// The host forwards a SKEL only within the receiver's area (PING/PONG scene barrier); the
// skeleton the renderer would use always carries the displayed pose's presence/epoch; players
// absent from the roster have no skeleton at all; a pure fuzz checks the remote table against
// a reference model, including ID churn past the table size without LEAVE.
// Skeleton coverage is per display window (see SKEL_WINDOW_TICKS), not wall clock; the
// event-free tail keeps a live peer in the client's area so every run length has one.
//
//   lifecycle_soak_test [--seed N] [--seconds N] [--udp] [--quiet]
// --udp connects the client directly with UDP movement enabled (no proxy faults); raw peers
// then announce scene epochs so the host forwards their poses to the client by datagram.
#include "../src/sst_host.h"
#include "../src/sst_net.h"
#include "../src/sst_pose_buffer.h"
#include "../src/sst_remote.h"
#include "../src/sst_enemy_motion.h"
#include "../src/sst_props.h"
#include "../src/sst_rig.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

size_t __sanitizer_get_current_allocated_bytes(void) __attribute__((weak));

// ---------------------------------------------------------------- determinism and reporting
static uint64_t rng;
static uint32_t rnd32(void) {
    rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
    return (uint32_t)(rng >> 11);
}
static unsigned rnd(unsigned n) { return n ? rnd32() % n : 0; }
static bool quiet, udp_mode;
static unsigned violations;
static uint64_t t_start;
#define LOG_RING 64
static char log_ring[LOG_RING][160];
static unsigned log_n;
static void note(const char *fmt, ...) {
    char line[160]; va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof line, fmt, ap); va_end(ap);
    snprintf(log_ring[log_n++ % LOG_RING], sizeof log_ring[0], "%6llu ms %s",
             (unsigned long long)(sst_now_ms() - t_start), line);
    if (!quiet) fprintf(stderr, "  %s\n", log_ring[(log_n - 1) % LOG_RING]);
}
static void violation(const char *fmt, ...) {
    char line[200]; va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof line, fmt, ap); va_end(ap);
    if (violations++ < 20) fprintf(stderr, "VIOLATION @%llu ms: %s\n",
                                   (unsigned long long)(sst_now_ms() - t_start), line);
}
#define EXPECT(cond, ...) do { if (!(cond)) violation(__VA_ARGS__); } while (0)

// ---------------------------------------------------------------- areas and pose encoding
static const SstScene areas[] = {
    {"F001r", 1, 1, 5}, {"F001r", 2, 1, 0}, {"D100", 0, 0, 1}, {"F001r", 1, 2, 5}, {"F000", 0, 0, 0},
};
enum { AREAS = sizeof areas / sizeof *areas, PEERS = 3, LOCAL_SLOT = 9 };
// Mostly two shared areas, so peers meet often; the others exercise stage/room/layer boundaries.
static int pick_area(void) { return rnd(4) ? (int)rnd(2) : (int)rnd(AREAS); }
static int area_index(const SstScene *s) {
    for (int i = 0; i < AREAS; i++)
        if (!strcmp(s->stage, areas[i].stage) && s->room == areas[i].room && s->layer == areas[i].layer) return i;
    return -1;
}
// A constant position per (area, source, epoch). Any interpolation across a scene, reconnect or
// presence boundary leaves this nonlinear curve, and any cross-area display decodes the old area.
static float epoch_mark(uint32_t epoch) { return -(float)((epoch * epoch) % 9973u) - 1.0f; }
static SstPose encode(int area, int slot, uint32_t epoch, uint32_t tick, uint16_t health) {
    SstPose p = {.tick = tick, .pos = {(float)(area * 1000 + slot * 10), (float)epoch, epoch_mark(epoch)},
                 .anim_id = 65535, .health = health, .max_health = 24, .equip_flags = SST_MOTION_CAPABLE};
    return p;
}
static bool decode(const SstPose *p, int *area, int *slot, uint32_t *epoch) {
    float x = p->pos[0], y = p->pos[1];
    if (!isfinite(x) || !isfinite(y) || x != floorf(x) || y != floorf(y) || x < 0 || y < 0 || y > 1e6f) return false;
    int ix = (int)x; *area = ix / 1000; *slot = (ix % 1000) / 10; *epoch = (uint32_t)y;
    return ix % 10 == 0 && *area < AREAS && p->pos[2] == epoch_mark(*epoch);
}

// ---------------------------------------------------------------- streamed skeletons (SKEL 0x12)
// Skeletons are self-describing: identity rotations and a three-number tag (+ a nonlinear check)
// in the translations of joints 0/1 of every class and in every model-only part. Values below
// 1000 survive the int16 1/32 quantization exactly; a blend of two different tags fails the check.
// SKEL faults use their own random stream so the existing event schedule stays seed-comparable.
static uint64_t skel_rng = 0x51e1e7a1ULL;
static unsigned srnd(unsigned n) {
    skel_rng ^= skel_rng << 13; skel_rng ^= skel_rng >> 7; skel_rng ^= skel_rng << 17;
    return n ? (unsigned)((skel_rng >> 11) % n) : 0;
}
static unsigned skel_mark(const unsigned tag[3]) { return (tag[0] * 7u + tag[1] * 13u + tag[2] * 31u + tag[1] * tag[2]) % 997u; }
static void skel_joint(float m[12], float x, float y, float z) {
    float r[12] = {1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, z};
    memcpy(m, r, sizeof r);
}
static void skel_fill(SstRigFrame *f, uint32_t tick, const unsigned tag[3]) {
    static const uint8_t joints[SST_RIG_CLASSES] = {35, 10, 5, 3};
    memset(f, 0, sizeof *f);
    f->tick = tick; f->classes = 0xf;
    for (unsigned c = 0; c < SST_RIG_CLASSES; c++) {
        f->joint_count[c] = joints[c];
        for (unsigned i = 0; i < joints[c]; i++) skel_joint(f->joints[c][i], 0, 0, 0);
        skel_joint(f->joints[c][0], (float)tag[0], (float)tag[1], (float)tag[2]);
        skel_joint(f->joints[c][1], (float)skel_mark(tag), (float)c, 0);
    }
    f->part_count = 2;
    for (unsigned i = 0; i < 2; i++) {
        f->part_mesh[i] = (uint16_t)(46 + i);
        skel_joint(f->part[i], (float)tag[0], (float)tag[1], (float)tag[2]);
    }
}
static bool near_exact(float a, float b) { return fabsf(a - b) < 1e-3f; }
static bool skel_identity(const float m[12]) {
    static const float id[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    for (unsigned r = 0; r < 3; r++) for (unsigned c = 0; c < 3; c++) if (!near_exact(m[4 * r + c], id[3 * r + c])) return false;
    return true;
}
// Reads the tag shared by every class and part present; false if absent, inconsistent or blended.
static bool skel_tag(const SstRigFrame *f, unsigned tag[3]) {
    bool have = false;
    for (unsigned c = 0; c < SST_RIG_CLASSES; c++) {
        if (!(f->classes & (1u << c))) continue;
        if (f->joint_count[c] < 2) return false;
        const float *j0 = f->joints[c][0], *j1 = f->joints[c][1];
        unsigned t[3];
        for (unsigned k = 0; k < 3; k++) {
            float v = j0[4 * k + 3];
            if (!isfinite(v) || v < 0 || v > 999.5f || !near_exact(v, roundf(v))) return false;
            t[k] = (unsigned)lroundf(v);
        }
        if (!skel_identity(j0) || !skel_identity(j1) || !near_exact(j1[3], (float)skel_mark(t)) || !near_exact(j1[7], (float)c))
            return false;
        for (unsigned i = 2; i < f->joint_count[c]; i++)
            if (!skel_identity(f->joints[c][i]) || !near_exact(f->joints[c][i][3], 0)) return false;
        if (have && (t[0] != tag[0] || t[1] != tag[1] || t[2] != tag[2])) return false;
        memcpy(tag, t, sizeof t); have = true;
    }
    for (unsigned i = 0; have && i < f->part_count && i < SST_RIG_MAX_PARTS; i++)
        if (!skel_identity(f->part[i]) || !near_exact(f->part[i][3], (float)tag[0]) ||
            !near_exact(f->part[i][7], (float)tag[1]) || !near_exact(f->part[i][11], (float)tag[2])) return false;
    return have;
}
static bool skel_same(const unsigned a[3], const unsigned b[3]) { return a[0] == b[0] && a[1] == b[1] && a[2] == b[2]; }
enum { SKEL_BUF = SST_RIG_SEGMENT_MAX + 16 };
// Encodes both segments; false if the codec refused the frame.
static bool skel_segments(uint32_t tick, const unsigned tag[3], uint8_t seg[2][SKEL_BUF], size_t n[2]) {
    static SstRigFrame f;
    skel_fill(&f, tick, tag);
    n[0] = sst_rig_encode(&f, 0, seg[0], SKEL_BUF);
    n[1] = sst_rig_encode(&f, 1, seg[1], SKEL_BUF);
    return n[0] && n[1];
}
// Structural corruption every receiver must reject. Returns the corrupted length (in out).
static size_t skel_corrupt(const uint8_t *seg, size_t n, unsigned segment, uint8_t out[SKEL_BUF], unsigned kind) {
    memcpy(out, seg, n);
    switch (kind % 8) {
    case 0: return 1 + srnd((unsigned)n - 1);                                       // truncated
    case 1: { size_t extra = 1 + srnd(15); memset(out + n, 0x5a, extra); return n + extra; } // trailing bytes
    case 2: out[0] = (uint8_t)(3 + srnd(250)); return n;                           // unknown version
    case 3: out[5] = (uint8_t)(2 + srnd(250)); return n;                           // unknown segment
    case 4: out[6] = segment ? (uint8_t)(out[6] | 1) : (uint8_t)(1 + 2 * (1 + srnd(7))); return n; // class mask
    case 5: memset(out + 7, 0, 8); return n;                                       // zero quaternion
    case 6: if (segment) { out[7 + 18 * 14] = (uint8_t)(17 + srnd(200)); return n; } // part count overrun
            out[6] = 0; return n;                                                  // body segment without body
    default: memset(out + n, 0, SST_RIG_SEGMENT_MAX + 1 - n); return SST_RIG_SEGMENT_MAX + 1; // oversized
    }
}
// Newest stored frame tick of (id, presence), ignoring freshness (now = 0 is never stale).
static bool skel_head(uint16_t id, uint32_t presence, uint32_t near, uint32_t *head) {
    (void)near;
    return sst_rig_remote_newest(id, presence, head);
}

// ---------------------------------------------------------------- pure-logic fuzz
static void fuzz_pose_buffer(unsigned rounds) {
    static SstPoseBuffer b;
    for (unsigned round = 0; round < rounds; round++) {
        sst_pose_buffer_reset(&b);
        uint32_t tick = UINT32_MAX - rnd(400);
        double now = rnd(1000000);
        for (unsigned step = 0; step < 400; step++) {
            uint32_t sent = tick;
            switch (rnd(10)) {
            case 0: sent = tick - 1 - rnd(70); break;             // late/reordered
            case 1: sent = tick; break;                           // duplicate
            case 2: tick += 1 + rnd(1500); sent = tick; break;    // gap / reset
            case 3: if (!rnd(20)) now -= rnd(50); break;          // non-monotonic clock
            default: sent = ++tick; break;
            }
            SstPose p = encode(1, 1, 7, sent, 24);
            if (!rnd(50)) p.pos[0] = NAN;
            if (!rnd(50)) p.anim_frame = INFINITY;
            sst_pose_buffer_push(&b, &p, now);
            sst_pose_buffer_animation(&b, (uint16_t)rnd(3), rnd(2) ? 30.0f : -1, rnd(2));
            now += rnd(60);
            SstPose out;
            if (sst_pose_buffer_sample(&b, now, &out)) {
                EXPECT(isfinite(out.pos[1]) && isfinite(out.pos[2]), "pose buffer produced non-finite output");
            }
            EXPECT(b.count >= 0 && b.count <= SST_POSE_RING && b.head >= 0 && b.head < SST_POSE_RING,
                   "pose buffer ring index out of range (count %d head %d)", b.count, b.head);
            for (int age = 1; age < b.count; age++) {
                int64_t newer = b.timeline[(b.head - age + 1 + SST_POSE_RING) % SST_POSE_RING];
                int64_t older = b.timeline[(b.head - age + SST_POSE_RING) % SST_POSE_RING];
                if (newer <= older) { violation("pose buffer timeline not strictly ordered"); break; }
            }
        }
    }
}

// Remote sampling: no blend across presence/scene boundaries, no cross-area or stale output.
static void fuzz_remote_sample(unsigned rounds) {
    for (unsigned round = 0; round < rounds; round++) {
        sst_remote_reset();
        SstPlayer ps[6] = {0};
        uint32_t serial = 1;
        uint32_t ticks[6];
        for (int i = 0; i < 6; i++) ticks[i] = UINT32_MAX - rnd(300);
        int local = (int)rnd(AREAS);
        double now = 1000 + rnd(1000);
        for (unsigned step = 0; step < 300; step++) {
            int i = (int)rnd(6);
            SstPlayer *p = &ps[i];
            switch (rnd(12)) {
            case 0: p->active = false; break;                                         // LEAVE
            case 1: memset(p, 0, sizeof *p); p->active = true; p->id = (uint16_t)(1 + rnd(4));
                    p->presence_generation = ++serial; break;                           // JOIN (ID reuse)
            case 2: if (p->active) { p->scene = areas[rnd(AREAS)]; p->has_pose = false;  // SCENE
                    p->presence_generation = ++serial; } break;
            case 3: local = (int)rnd(AREAS); break;                                   // local transition
            case 4: now += 1100; break;                                               // idle
            default:
                if (p->active && area_index(&p->scene) >= 0) {
                    p->pose = encode(area_index(&p->scene), i, p->presence_generation,
                                     ++ticks[i], (uint16_t)(rnd(5) ? 24 : 0));
                    p->has_pose = true; p->pose_time_ms = (uint64_t)now;
                }
            }
            // Duplicate IDs are not produced by the client roster; keep the first.
            SstPlayer view[6]; int n = 0;
            for (int k = 0; k < 6; k++) {
                bool dup = false;
                for (int j = 0; j < n; j++) if (view[j].id == ps[k].id) dup = true;
                if (ps[k].active && !dup) view[n++] = ps[k];
            }
            SstRemote out[SST_MAX_PLAYERS];
            now += 5 + rnd(40);
            int count = sst_remote_sample(&areas[local], view, n, now, out, SST_MAX_PLAYERS);
            for (int k = 0; k < count; k++) {
                const SstPlayer *src = NULL;
                for (int j = 0; j < n; j++) if (view[j].id == out[k].id) src = &view[j];
                int area, slot; uint32_t e;
                EXPECT(src, "remote sample emitted an absent player %u", out[k].id);
                if (!src) continue;
                EXPECT(decode(&out[k].pose, &area, &slot, &e), "remote sample blended across a boundary");
                EXPECT(area == local, "remote sample shows area %d in local area %d", area, local);
                EXPECT(out[k].presence_generation == src->presence_generation, "stale presence generation");
                EXPECT(e == src->pose.pos[1], "remote sample shows a previous incarnation");
                EXPECT(now - src->pose_time_ms <= 1000, "stale remote displayed");
            }
        }
    }
    sst_remote_reset();
}

// Remote skeleton table against a reference model: valid pairs, reordered, duplicated, segment 1
// first, stale ticks, restarted counters, ticks around UINT32_MAX, malformed segments, late
// segments of a previous presence, LEAVE, departures without LEAVE, ID churn past the table
// size, and resets. The table's head tick is observed (skel_head) so acceptance is exact.
static unsigned long skel_fuzz_queries, skel_fuzz_frames, skel_fuzz_accepts;
static void fuzz_rig_remote(unsigned rounds) {
    enum { IDS = 3 * SST_MAX_PLAYERS };
    typedef struct { uint16_t id; uint32_t presence, tick; bool live, gone; uint64_t entry_at; } Model;
    for (unsigned round = 0; round < rounds; round++) {
        sst_rig_remote_reset();
        Model m[IDS]; memset(m, 0, sizeof m);
        uint32_t serial = 1 + srnd(1000);
        for (int i = 0; i < IDS; i++) { m[i].id = (uint16_t)(1 + i + IDS * (round % 20)); m[i].gone = true; }
        uint64_t now = 100000 + srnd(100000);
        int live = 0;
        bool leaves = round % 3 == 0; // other rounds: every departure is silent (lost session, host restart)
        for (unsigned step = 0; step < 500; step++) {
            now += srnd(45);
            int i = (int)srnd(IDS);
            Model *M = &m[i];
            unsigned op = srnd(24);
            if (op == 0 && !leaves) op = 1;
            unsigned tag[3] = {M->id % 1000, M->presence % 1000, M->presence / 1000 % 1000};
            uint8_t seg[2][SKEL_BUF]; size_t n[2];
            if (op == 0 && M->live) {                                   // LEAVE
                sst_rig_remote_forget(M->id); M->live = false; M->gone = true; M->entry_at = 0; live--;
            } else if (op == 1 && M->live) {                            // vanished without LEAVE (entry ages out)
                M->live = false; live--;
            } else if (op <= 3 && !M->live && live < SST_MAX_PLAYERS) { // JOIN: new presence, restart or continue
                M->live = true; live++; M->presence = ++serial;
                M->tick = srnd(2) ? UINT32_MAX - srnd(400) : srnd(3) ? M->tick : srnd(100);
            } else if (op == 4 && M->live) {                            // SCENE: new presence, counter continues
                M->presence = ++serial;
            } else if (op == 5) {                                       // idle past freshness
                now += SST_RIG_FRESH_MS + srnd(400);
            } else if (op == 6 && leaves && !srnd(8)) {                 // own reconnect: table reset
                sst_rig_remote_reset();
                for (int k = 0; k < IDS; k++) { m[k].entry_at = 0; m[k].gone = true; }
            } else if (op == 7 && M->live) {                            // malformed: rejected, state unchanged
                uint8_t bad[SKEL_BUF];
                if (!skel_segments(M->tick, tag, seg, n)) { violation("skeleton codec refused a valid frame"); continue; }
                unsigned s = srnd(2);
                size_t bn = skel_corrupt(seg[s], n[s], s, bad, srnd(8));
                SstRigFrame probe; unsigned ps;
                EXPECT(!sst_rig_decode(bad, bn, &probe, &ps), "corrupted segment %u (%zu bytes) decoded", s, bn);
                uint32_t h0 = 0, h1 = 0;
                bool had = skel_head(M->id, M->presence, M->tick, &h0);
                uint64_t before = sst_rig_stats().rejected;
                // Tagged with a newer presence it still must not wipe the current one.
                sst_rig_remote_receive(srnd(8) ? M->id : 0, M->presence + srnd(2), bad, bn, now);
                EXPECT(sst_rig_stats().rejected == before + 1, "malformed skeleton segment not rejected");
                bool has = skel_head(M->id, M->presence, M->tick, &h1);
                EXPECT(had == has && h0 == h1, "malformed skeleton segment changed the table");
            } else if (op == 8 && M->live && M->presence > 1) {         // late segment of the previous presence
                uint32_t old = M->presence - 1, head;
                unsigned old_tag[3] = {M->id % 1000, old % 1000, old / 1000 % 1000};
                if (!skel_segments(M->tick, old_tag, seg, n)) { violation("skeleton codec refused a valid frame"); continue; }
                sst_rig_remote_receive(M->id, old, seg[0], n[0], now);
                M->gone = false;
                if (skel_head(M->id, old, M->tick, &head) && head == M->tick) M->entry_at = now;
            } else if (M->live) {                                       // a skeleton update
                uint32_t tick = M->tick;
                switch (srnd(10)) {
                case 0: break;                                          // duplicate tick
                case 1: tick -= 1 + srnd(60); break;                    // late / reordered
                case 2: tick -= 301 + srnd(100000); break;              // restarted counter
                case 3: tick += 1 + srnd(5000); break;                  // gap
                default: tick += 1 + srnd(3); break;
                }
                if (!skel_segments(tick, tag, seg, n)) { violation("skeleton codec refused a valid frame"); continue; }
                unsigned order = srnd(8);
                int fresh_others = 0;
                for (int k = 0; k < IDS; k++)
                    if (k != i && m[k].entry_at && now - m[k].entry_at <= SST_RIG_FRESH_MS) fresh_others++;
                uint32_t head = 0, after = 0;
                bool had = skel_head(M->id, M->presence, tick, &head);
                int32_t ahead = (int32_t)(tick - head);
                bool expect = order != 3 && (had ? ahead > 0 || ahead < -300 : fresh_others < SST_MAX_PLAYERS);
                if (order == 1 || order == 2) sst_rig_remote_receive(M->id, M->presence, seg[1], n[1], now); // segment 1 first
                if (order != 3) sst_rig_remote_receive(M->id, M->presence, seg[0], n[0], now);
                if (order == 0 || order >= 3) sst_rig_remote_receive(M->id, M->presence, seg[1], n[1], now);
                if (order == 4) {                                       // duplicated pair
                    sst_rig_remote_receive(M->id, M->presence, seg[0], n[0], now);
                    sst_rig_remote_receive(M->id, M->presence, seg[1], n[1], now);
                }
                M->gone = false;
                if (order != 3) M->tick = tick;
                bool has = skel_head(M->id, M->presence, tick, &after);
                bool accepted = order != 3 && has && after == tick && !(had && head == tick);
                if (accepted) { M->entry_at = now; skel_fuzz_accepts++; }
                if (expect) EXPECT(accepted, "valid skeleton for %u (tick %u) refused (had %d head %u, %d other fresh entries)",
                                   M->id, tick, had, head, fresh_others);
                else if (had) EXPECT(!accepted, "stale/duplicate skeleton tick %u replaced head %u", tick, head);
                SstRigFrame out; unsigned got[3];
                if (accepted && sst_rig_remote_frame(M->id, M->presence, tick, tick, 0, now, &out)) {
                    EXPECT(skel_tag(&out, got) && skel_same(got, tag), "skeleton at its own tick shows another presence");
                    if (order != 1 && order != 2)
                        EXPECT(out.classes == 0xf && out.part_count == 2, "segment 1 not merged into tick %u (classes %#x)",
                               tick, out.classes);
                } else if (accepted) violation("accepted skeleton for %u not presented at its own tick", M->id);
            }
            // Random queries: never another presence's or a departed player's skeleton.
            for (unsigned q = 0; q < 3; q++) {
                Model *Q = srnd(2) ? M : &m[srnd(IDS)];
                uint32_t pres = Q->presence + (uint32_t)srnd(3) - 1;
                uint32_t ta = Q->tick - 20 + srnd(40), tc = ta + srnd(6) - 2;
                float t = srnd(10) ? (float)srnd(1001) / 1000.0f : srnd(2) ? NAN : -3.0f;
                SstRigFrame out; unsigned got[3];
                skel_fuzz_queries++;
                if (!sst_rig_remote_frame(Q->id, pres, ta, tc, t, now, &out)) continue;
                skel_fuzz_frames++;
                unsigned want[3] = {Q->id % 1000, pres % 1000, pres / 1000 % 1000};
                EXPECT(!Q->gone, "skeleton for departed player %u presented", Q->id);
                EXPECT(skel_tag(&out, got), "remote skeleton blends two presences or is corrupt (id %u)", Q->id);
                EXPECT(skel_same(got, want), "skeleton of %u presence %u shows presence tag %u/%u", Q->id, pres, got[1], got[2]);
            }
        }
    }
    sst_rig_remote_reset();
}

// ---------------------------------------------------------------- fault-injecting proxy
static uint16_t host_port, proxy_port;
static pthread_mutex_t proxy_mu = PTHREAD_MUTEX_INITIALIZER;
static int proxy_listener = -1;
static bool proxy_running;
static pthread_t proxy_thread;
enum { CUT_NONE, CUT_CLEAN, CUT_MID_FRAME };
static int proxy_cut;           // pending command
static unsigned proxy_cuts_done;
static uint8_t proxy_inject[4096];
static size_t proxy_inject_n;
static unsigned proxy_host_frame_errors;
typedef struct { int c, h; uint8_t h2c[70000]; size_t hn; } Pair;
static Pair pairs[4];

static void send_all(int fd, const void *data, size_t n) {
    const uint8_t *p = data;
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w < 0 && (errno == EAGAIN || errno == EINTR)) { usleep(200); continue; }
        if (w <= 0) return;
        p += w; n -= (size_t)w;
    }
}
static void pair_close(Pair *p) {
    if (p->c >= 0) close(p->c);
    if (p->h >= 0) close(p->h);
    p->c = p->h = -1; p->hn = 0;
}
static int connect_host(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(host_port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    if (connect(fd, (void *)&a, sizeof a)) { close(fd); return -1; }
    int one = 1; setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return fd;
}
static void *proxy_main(void *arg) {
    (void)arg;
    while (__atomic_load_n(&proxy_running, __ATOMIC_ACQUIRE)) {
        pthread_mutex_lock(&proxy_mu);
        int cut = proxy_cut; proxy_cut = CUT_NONE;
        uint8_t inject[sizeof proxy_inject]; size_t inject_n = proxy_inject_n; proxy_inject_n = 0;
        memcpy(inject, proxy_inject, inject_n);
        pthread_mutex_unlock(&proxy_mu);
        for (int i = 0; i < 4; i++) {
            Pair *p = &pairs[i];
            if (p->c < 0) continue;
            if (inject_n) send_all(p->c, inject, inject_n); // always at a frame boundary
            if (cut == CUT_MID_FRAME) {
                // A frame header and part of its body, then loss of the connection.
                uint8_t partial[16] = {37, 0, 0, 0, 0x11, 1, 0, 9, 9, 9, 9, 9, 9, 9, 9, 9};
                send_all(p->c, partial, sizeof partial);
            }
            if (cut) pair_close(p);
        }
        if (cut) { pthread_mutex_lock(&proxy_mu); proxy_cuts_done++; pthread_mutex_unlock(&proxy_mu); }
        struct pollfd f[9]; int n = 0;
        f[n++] = (struct pollfd){proxy_listener, POLLIN, 0};
        for (int i = 0; i < 4; i++) {
            f[n++] = (struct pollfd){pairs[i].c, POLLIN, 0};
            f[n++] = (struct pollfd){pairs[i].h, POLLIN, 0};
        }
        if (poll(f, (nfds_t)n, 5) < 0) continue;
        for (int i = 0; i < 4; i++) {
            Pair *p = &pairs[i];
            if (p->c < 0) continue;
            uint8_t buf[8192];
            if (f[1 + i * 2].revents & (POLLIN | POLLHUP | POLLERR)) {
                ssize_t r = recv(p->c, buf, sizeof buf, 0);
                if (r <= 0) { pair_close(p); continue; }
                send_all(p->h, buf, (size_t)r);
            }
            if (f[2 + i * 2].revents & (POLLIN | POLLHUP | POLLERR)) {
                ssize_t r = recv(p->h, p->h2c + p->hn, sizeof p->h2c - p->hn, 0);
                if (r <= 0) {
                    // Forward everything complete, then the host's closure.
                    pair_close(p); continue;
                }
                p->hn += (size_t)r;
                size_t off = 0;
                while (p->hn - off >= 4) {
                    uint32_t len; memcpy(&len, p->h2c + off, 4);
                    if (len < 1 || len > 65536) {
                        pthread_mutex_lock(&proxy_mu); proxy_host_frame_errors++; pthread_mutex_unlock(&proxy_mu);
                        pair_close(p); break;
                    }
                    if (p->hn - off < 4 + len) break;
                    send_all(p->c, p->h2c + off, 4 + len);
                    off += 4 + len;
                }
                if (p->c >= 0) { memmove(p->h2c, p->h2c + off, p->hn - off); p->hn -= off; }
            }
        }
        if (f[0].revents & POLLIN) {
            int c = accept(proxy_listener, NULL, NULL);
            if (c < 0) continue;
            int h = connect_host();
            int i;
            for (i = 0; i < 4 && pairs[i].c >= 0; i++) {}
            if (h < 0 || i == 4) { close(c); if (h >= 0) close(h); continue; }
            int one = 1; setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
            pairs[i].c = c; pairs[i].h = h; pairs[i].hn = 0;
        }
    }
    for (int i = 0; i < 4; i++) pair_close(&pairs[i]);
    return NULL;
}
static void proxy_start(void) {
    proxy_listener = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    if (bind(proxy_listener, (void *)&a, sizeof a) || listen(proxy_listener, 8)) { perror("proxy"); exit(2); }
    socklen_t len = sizeof a; getsockname(proxy_listener, (void *)&a, &len);
    proxy_port = ntohs(a.sin_port);
    for (int i = 0; i < 4; i++) pairs[i].c = pairs[i].h = -1;
    __atomic_store_n(&proxy_running, true, __ATOMIC_RELEASE);
    pthread_create(&proxy_thread, NULL, proxy_main, NULL);
}
static void proxy_stop(void) {
    __atomic_store_n(&proxy_running, false, __ATOMIC_RELEASE);
    pthread_join(proxy_thread, NULL);
    close(proxy_listener);
}
static void proxy_command_cut(int mode) {
    pthread_mutex_lock(&proxy_mu); unsigned before = proxy_cuts_done; proxy_cut = mode; pthread_mutex_unlock(&proxy_mu);
    for (int i = 0; i < 400; i++) {
        pthread_mutex_lock(&proxy_mu); bool done = proxy_cuts_done != before; pthread_mutex_unlock(&proxy_mu);
        if (done) return;
        usleep(1000);
    }
}
static void proxy_frame(uint8_t type, const uint8_t *body, uint32_t n, uint32_t declared) {
    pthread_mutex_lock(&proxy_mu);
    if (proxy_inject_n + 5 + n <= sizeof proxy_inject) {
        memcpy(proxy_inject + proxy_inject_n, &declared, 4); proxy_inject[proxy_inject_n + 4] = type;
        memcpy(proxy_inject + proxy_inject_n + 5, body, n); proxy_inject_n += 5 + n;
    }
    pthread_mutex_unlock(&proxy_mu);
}

// ---------------------------------------------------------------- raw protocol peers
enum { SKEL_OLD_TICKS = 16 };
typedef struct {
    int fd, slot, area;
    bool online;
    uint8_t session[16];
    uint16_t id;
    uint32_t epoch, tick;
    bool dead, cutscene, tainted; // tainted: the host may discard this connection's later frames
    uint32_t motion_seq, prop_seq, enemy_seq;
    uint64_t rejoin_at, idle_until, boundary_at, offline_at, dead_until, slow_until;
    unsigned host_gen;
    uint16_t last_id;
    unsigned area_possible;    // areas the host may still consider ours (bit set), until the PONG barrier
    uint32_t scene_token;      // PING token sent right after the latest SCENE
    uint64_t skel_hold_until;  // skeletons resume a little after poses at a boundary
    bool skel_force_valid;     // the previous send stored no body: the next one is a clean pair
    // Restarted-counter faults sent in this presence (far behind the pose tick) and the stale-tick
    // faults sent after one. Any of them can be the client's newest stored frame: the latest may
    // still be in flight or dropped by host backpressure, so a single remembered tick is not enough.
    unsigned skel_restarted;
    uint32_t skel_old_ticks[SKEL_OLD_TICKS];
    uint8_t rx[1 << 18];
    size_t rn;
    int others_area[65536 / 64]; // tiny map: id -> area (ids stay small in this test)
} Peer;
static Peer peers[PEERS];
static uint32_t next_epoch = 1;
static uint32_t ping_serial;
static unsigned long skel_forwarded, skel_tag_checked, skel_sent_bad, skel_checked, skel_absent_checked;
enum { STORY_FLAGS = 1202, SCENE_FLAGS = 2800, FLAG_UNIVERSE = STORY_FLAGS + SCENE_FLAGS };
static uint8_t flag_cached[FLAG_UNIVERSE], flag_delivered[FLAG_UNIVERSE]; // current host session
static int flag_slot(unsigned kind, unsigned index) {
    if (kind == 0 && index < STORY_FLAGS) return (int)index;
    if (kind == 2 && index < SCENE_FLAGS) return STORY_FLAGS + (int)index;
    return -1;
}
static unsigned long recoveries_seen, props_checked, props_live;

static void frame_out(int fd, uint8_t type, const uint8_t *body, size_t n) {
    uint8_t b[700]; uint32_t len = (uint32_t)n + 1;
    memcpy(b, &len, 4); b[4] = type; memcpy(b + 5, body, n);
    send_all(fd, b, n + 5);
}
static size_t put_s(uint8_t *b, const char *s) { size_t n = strlen(s); b[0] = (uint8_t)n; memcpy(b + 1, s, n); return n + 1; }
static void peer_scene(Peer *p) {
    uint8_t b[32]; size_t n = put_s(b, areas[p->area].stage);
    b[n++] = areas[p->area].room; b[n++] = areas[p->area].layer; b[n++] = areas[p->area].entrance;
    frame_out(p->fd, 0x10, b, n);
    uint32_t cookie = next_epoch; uint8_t c[4]; memcpy(c, &cookie, 4);
    frame_out(p->fd, 0x0a, c, 4); // reliable UDP scene barrier; enables datagram forwarding
    // Barrier: once the PONG arrives, every later frame was forwarded under the new scene.
    p->scene_token = ++ping_serial; uint8_t t[4]; memcpy(t, &p->scene_token, 4);
    frame_out(p->fd, 0x06, t, 4);
    p->area_possible |= 1u << p->area;
    p->skel_hold_until = sst_now_ms() + 150 + srnd(500); // the new presence is displayed before its first skeleton
    p->skel_restarted = 0; // new presence: no stored skeleton yet
    p->epoch = next_epoch++;
    p->boundary_at = sst_now_ms();
}
// Streamed skeleton pair tagged with (area, slot, epoch) at the current pose tick, with faults.
// Only frames that the client must reject are corrupted; valid ones always carry the sender's truth.
static void skel_tag_of(int area, int slot, uint32_t epoch, unsigned tag[3]) {
    tag[0] = (unsigned)(area * 100 + slot); tag[1] = epoch % 1000; tag[2] = epoch / 1000 % 1000;
}
static void peer_skel(Peer *p) {
    unsigned tag[3]; skel_tag_of(p->area, p->slot, p->epoch, tag);
    uint8_t seg[2][SKEL_BUF], bad[SKEL_BUF]; size_t n[2];
    unsigned kind = srnd(100);
    if (p->skel_force_valid) kind = 0; // faults never starve a live peer past the freshness window
    p->skel_force_valid = kind >= 83 && !(kind >= 90 && kind < 92);
    uint32_t tick = p->tick;
    if (kind >= 86 && kind < 90) tick -= 1 + srnd(40);                 // stale / reordered tick
    if (kind >= 90 && kind < 92) {                                     // restarted counter
        tick -= 400 + srnd(5000);
        // Its frame is far behind the displayed pose tick (SST_RIG_FRESH_TICKS): while it stays the
        // newest stored frame (later pairs can be dropped by host backpressure) it is not shown.
        p->skel_old_ticks[p->skel_restarted++ % SKEL_OLD_TICKS] = tick;
    } else if (kind >= 86 && kind < 90 && p->skel_restarted)           // appended after the restart
        p->skel_old_ticks[p->skel_restarted++ % SKEL_OLD_TICKS] = tick;
    if (!skel_segments(tick, tag, seg, n)) { violation("skeleton codec refused a valid frame"); return; }
    if (kind < 70) { frame_out(p->fd, 0x12, seg[0], n[0]); frame_out(p->fd, 0x12, seg[1], n[1]); }
    else if (kind < 76) { frame_out(p->fd, 0x12, seg[1], n[1]); frame_out(p->fd, 0x12, seg[0], n[0]); } // segment 1 first
    else if (kind < 80) { for (int k = 0; k < 2; k++) { frame_out(p->fd, 0x12, seg[0], n[0]); frame_out(p->fd, 0x12, seg[1], n[1]); } }
    else if (kind < 83) frame_out(p->fd, 0x12, seg[0], n[0]);           // segment 1 lost
    else if (kind < 86) frame_out(p->fd, 0x12, seg[1], n[1]);           // segment 0 lost
    else if (kind < 92) { frame_out(p->fd, 0x12, seg[0], n[0]); frame_out(p->fd, 0x12, seg[1], n[1]); }
    else if (kind < 98) {                                               // malformed; the host forwards sizes 7..510
        unsigned s = srnd(2); size_t bn = skel_corrupt(seg[s], n[s], s, bad, srnd(8));
        frame_out(p->fd, 0x12, bad, bn); skel_sent_bad++;
    } else {                                                            // too short / too long for the host: dropped
        uint8_t junk[SST_RIG_SEGMENT_MAX + 1] = {2};
        frame_out(p->fd, 0x12, junk, srnd(2) ? 1 + srnd(6) : sizeof junk);
    }
}
static void peer_pose(Peer *p) {
    SstPose pose = encode(p->area, p->slot, p->epoch, ++p->tick, p->dead ? 0 : 24);
    uint8_t b[36] = {0};
    memcpy(b, &pose.tick, 4); memcpy(b + 4, pose.pos, 12);
    memcpy(b + 22, &pose.anim_id, 2);
    b[30] = (uint8_t)pose.health; b[32] = 24; b[34] = (uint8_t)(pose.equip_flags | (p->cutscene ? 0x40 : 0));
    frame_out(p->fd, 0x11, b, sizeof b);
}
// Every peer offers regular-enemy movement; the host forwards only the elected owner's.
static void peer_motion(Peer *p) {
    uint8_t b[64]; size_t n = put_s(b, areas[p->area].stage);
    b[n++] = areas[p->area].room; b[n++] = areas[p->area].layer;
    uint64_t key = sst_world_enemy_key(0x16d, 3, 123); memcpy(b + n, &key, 8); n += 8;
    uint32_t seq = ++p->motion_seq; memcpy(b + n, &seq, 4); n += 4;
    uint16_t profile = 0x16d; memcpy(b + n, &profile, 2); n += 2;
    float pos[3] = {(float)p->slot, 0, 0}, vel[3] = {0}; int16_t rot[3] = {0};
    memcpy(b + n, pos, 12); n += 12; memcpy(b + n, rot, 6); n += 6; memcpy(b + n, vel, 12); n += 12;
    frame_out(p->fd, 0x31, b, n);
}
static SstPropKey peer_key(int slot, int area) {
    return (SstPropKey){.placed_id = (uint16_t)(20 + slot), .profile = SST_PROP_PROFILE, .params = 0xfffffff0,
                        .room = areas[area].room, .layer = areas[area].layer};
}
// A carried vase; origin encodes (slot, epoch) so carry-over across presences is visible.
static void peer_prop(Peer *p) {
    float x = (float)p->slot, y = (float)p->epoch;
    SstProp pr = {.scene = areas[p->area], .key = peer_key(p->slot, p->area), .sequence = ++p->prop_seq,
                  .pose_tick = p->tick, .phase = SST_PROP_CARRY, .origin = {x, y, 0}, .pos = {x, y + 100, 0},
                  .matrix = {1, 0, 0, x, 0, 1, 0, y + 100, 0, 0, 1, 0}};
    uint8_t b[SST_PROP_WIRE_MAX]; size_t n = sst_prop_encode(&pr, b, sizeof b);
    if (n) frame_out(p->fd, 0x34, b, n);
}
static void peer_enemies(Peer *p, unsigned count) {
    for (unsigned i = 0; i < count; i++) {
        uint8_t b[64]; size_t n = put_s(b, areas[p->area].stage);
        b[n++] = areas[p->area].room; b[n++] = areas[p->area].layer;
        uint64_t key = sst_world_enemy_key(0x17e, (uint16_t)(1 + rnd(64)), 0); memcpy(b + n, &key, 8); n += 8;
        uint32_t seq = ++p->enemy_seq; memcpy(b + n, &seq, 4); n += 4;
        uint16_t profile = 0x17e, damage = 1, health = (uint16_t)(1 + rnd(20));
        memcpy(b + n, &profile, 2); n += 2; memcpy(b + n, &damage, 2); n += 2; memcpy(b + n, &health, 2); n += 2;
        b[n++] = 0;
        frame_out(p->fd, 0x30, b, n);
    }
}
static void peer_flags(Peer *p, unsigned count) {
    for (unsigned i = 0; i < count; i++) {
        uint8_t kind = rnd(3) ? 2 : 0;
        uint16_t index = (uint16_t)rnd(kind ? SCENE_FLAGS : STORY_FLAGS);
        uint8_t b[4] = {kind, (uint8_t)index, (uint8_t)(index >> 8), 1};
        frame_out(p->fd, 0x20, b, 4);
    }
}
static void peer_drop(Peer *p, const char *why) {
    if (p->fd >= 0) close(p->fd);
    p->fd = -1; p->online = false; p->rn = 0; p->offline_at = sst_now_ms();
    p->rejoin_at = sst_now_ms() + 100 + rnd(1500);
    note("peer %d (id %u) offline: %s", p->slot, p->id, why);
}
static void peer_read(Peer *p) {
    if (p->fd < 0) return;
    for (;;) {
        ssize_t r = recv(p->fd, p->rx + p->rn, sizeof p->rx - p->rn, MSG_DONTWAIT);
        if (r == 0) { peer_drop(p, "host closed"); return; }
        if (r < 0) break;
        p->rn += (size_t)r;
    }
    size_t off = 0;
    while (p->rn - off >= 4) {
        uint32_t len; memcpy(&len, p->rx + off, 4);
        if (len < 1 || len > 1024) { violation("host sent malformed frame length %u", len); peer_drop(p, "bad host frame"); return; }
        if (p->rn - off < 4 + len) break;
        uint8_t type = p->rx[off + 4]; const uint8_t *b = p->rx + off + 5; size_t n = len - 1;
        if (type == 0x02 && n >= 3) { p->id = (uint16_t)(b[0] | b[1] << 8); p->online = true; }
        if (type == 0x10 && n >= 3) {
            uint16_t from = (uint16_t)(b[0] | b[1] << 8); SstScene s = {0};
            unsigned k = b[2];
            if (k < SST_STR && n == 2 + 1 + k + 3) {
                memcpy(s.stage, b + 3, k); s.room = b[3 + k]; s.layer = b[4 + k];
                if (from < sizeof p->others_area / sizeof *p->others_area) p->others_area[from] = area_index(&s) + 1;
            } else violation("host forwarded a malformed SCENE");
        }
        if (type == 0x11) {
            EXPECT(n == 38, "host forwarded POSE of size %zu", n);
            uint16_t from = (uint16_t)(b[0] | b[1] << 8);
            SstPose pose = {0}; memcpy(&pose.tick, b + 2, 4); memcpy(pose.pos, b + 6, 12);
            int area, slot; uint32_t epoch;
            if (n == 38 && decode(&pose, &area, &slot, &epoch) &&
                from < sizeof p->others_area / sizeof *p->others_area && p->others_area[from])
                EXPECT(p->others_area[from] - 1 == area,
                       "host forwarded player %u pose from area %d after its SCENE to area %d",
                       from, area, p->others_area[from] - 1);
        }
        if (type == 0x07 && n == 4) {
            uint32_t token; memcpy(&token, b, 4);
            if (token == p->scene_token) p->area_possible = 1u << p->area;
        }
        if (type == 0x12) {
            skel_forwarded++;
            uint16_t from = n >= 2 ? (uint16_t)(b[0] | b[1] << 8) : 0;
            EXPECT(n >= 2 + 7 && n <= 2 + SST_RIG_SEGMENT_MAX, "host forwarded SKEL of size %zu", n);
            static SstRigFrame f; unsigned seg, tag[3];
            if (n >= 9 && n <= 2 + SST_RIG_SEGMENT_MAX && sst_rig_decode(b + 2, n - 2, &f, &seg) && skel_tag(&f, tag)) {
                int area = (int)tag[0] / 100;
                skel_tag_checked++;
                EXPECT(area < AREAS && (p->area_possible >> area & 1),
                       "host forwarded SKEL of area %d to peer %d in area %d", area, p->slot, p->area);
                if (from < sizeof p->others_area / sizeof *p->others_area && p->others_area[from])
                    EXPECT(p->others_area[from] - 1 == area, "host forwarded player %u SKEL from area %d after its SCENE to area %d",
                           from, area, p->others_area[from] - 1);
            }
        }
        if (type == 0x20 && n == 6 && b[5]) {
            int slot = flag_slot(b[2], (unsigned)(b[3] | b[4] << 8));
            if (slot >= 0) flag_cached[slot] = 1;
        }
        if (type == 0x03 && n >= 2) {
            uint16_t from = (uint16_t)(b[0] | b[1] << 8);
            if (from < sizeof p->others_area / sizeof *p->others_area) p->others_area[from] = 0;
        }
        off += 4 + len;
    }
    memmove(p->rx, p->rx + off, p->rn - off); p->rn -= off;
}
static bool peer_join(Peer *p, bool new_identity) {
    p->fd = socket(AF_INET, SOCK_STREAM, 0);
    int small = 16384; setsockopt(p->fd, SOL_SOCKET, SO_RCVBUF, &small, sizeof small);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(host_port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    if (connect(p->fd, (void *)&a, sizeof a)) { close(p->fd); p->fd = -1; p->rejoin_at = sst_now_ms() + 300; return false; }
    int one = 1; setsockopt(p->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    if (new_identity) for (int i = 0; i < 16; i++) p->session[i] = (uint8_t)rnd32();
    uint8_t b[300]; size_t n = 0;
    b[n++] = SST_PROTO & 255; b[n++] = SST_PROTO >> 8;
    char name[32]; snprintf(name, sizeof name, "Peer %d", p->slot);
    n += put_s(b + n, name); n += put_s(b + n, "coop"); n += put_s(b + n, "team");
    memcpy(b + n, p->session, 16); n += 16;
    frame_out(p->fd, 0x01, b, n);
    p->rn = 0; p->online = false; p->area_possible = 0;
    memset(p->others_area, 0, sizeof p->others_area);
    uint64_t deadline = sst_now_ms() + 2000;
    while (!p->online && p->fd >= 0 && sst_now_ms() < deadline) { peer_read(p); usleep(1000); }
    if (!p->online) { if (p->fd >= 0) peer_drop(p, "no welcome"); return false; }
    p->dead = false; p->cutscene = false; p->tainted = false; p->dead_until = p->slow_until = 0;
    p->motion_seq = rnd(2) ? 0 : UINT32_MAX - 5;
    p->prop_seq = rnd(2) ? 0 : UINT32_MAX - 3;
    p->tick = rnd(4) ? p->tick : UINT32_MAX - rnd(200); // restart near the wrap, or continue
    peer_scene(p); peer_pose(p);
    p->idle_until = 0;
    note("peer %d joined as id %u (%s identity)", p->slot, p->id, new_identity ? "new" : "same");
    return true;
}

// ---------------------------------------------------------------- local (real client) state
static SstConfig local_config;
static int local_area;
static uint32_t local_tick, local_epoch;
static bool local_dead, local_cutscene;
static uint64_t local_dead_until, stall_until;
static uint64_t local_stable_at; // last local transition/connection change
static uint16_t local_expect_id; // nonzero: expected ID after the next reconnect
static uint64_t local_reconnect_deadline; // after losing an ONLINE connection: first backoff plus slack
static bool attempts_armed; static unsigned attempts_base; // host became reachable during backoff
static uint32_t last_generation;
static bool host_up;
static uint64_t host_restart_at;
static unsigned host_generation;
static unsigned events[18];
static unsigned udp_received_total;
static unsigned long checked_poses, checked_displays, checked_live, handshakes_seen;

static void local_scene(void) {
    sst_net_send_scene(&areas[local_area]);
    local_epoch = next_epoch++;
    local_stable_at = sst_now_ms();
}
static void local_pose(void) {
    SstPose p = encode(local_area, LOCAL_SLOT, local_epoch, ++local_tick, local_dead ? 0 : 24);
    if (local_cutscene) p.equip_flags |= 0x40;
    sst_net_send_pose(&p);
}
// The real client streams its own tagged skeleton through sst_net_send_skeleton (live/droppable).
static void local_skel(void) {
    unsigned tag[3]; skel_tag_of(local_area, LOCAL_SLOT, local_epoch, tag);
    uint8_t seg[2][SKEL_BUF]; size_t n[2];
    if (!skel_segments(local_tick, tag, seg, n)) { violation("skeleton codec refused a valid frame"); return; }
    unsigned first = srnd(10) ? 0 : 1;
    sst_net_send_skeleton(seg[first], n[first]);
    sst_net_send_skeleton(seg[!first], n[!first]);
}

// ---------------------------------------------------------------- invariants
static unsigned long checked_owner, motion_from_owner;
// Ground-truth owner when the outcome is not racing a recent boundary; -1 when ambiguous.
// Sticky ownership (sst_motion_pick_owner_sticky): the client may keep any eligible incumbent, so the
// model checks that the elected owner is eligible (lowest ID or another eligible player in the area),
// and that relayed movement comes only from the owner the client elected (no split brain).
static bool model_eligible(uint16_t id) {
    if (id && id == sst_net_my_id()) return !local_cutscene && !local_dead;
    for (int k = 0; k < PEERS; k++) {
        Peer *p = &peers[k];
        if (p->id == id) return p->online && p->area == local_area && !p->cutscene && !p->dead;
    }
    return false;
}
static int expected_owner(uint64_t now) {
    // Sticky handoff after a local boundary: join listening (1200 ms) plus incumbency (1000 ms).
    if (sst_net_status(NULL, 0) != SST_ONLINE || now - local_stable_at < 2500 || now < stall_until + 300) return -1;
    uint16_t owner = local_cutscene || local_dead ? 0 : sst_net_my_id();
    for (int k = 0; k < PEERS; k++) {
        Peer *p = &peers[k];
        if (now - p->boundary_at < 1500 || now < p->idle_until + 1700 || now - p->offline_at < 1000 ||
            (p->online && p->tainted)) return -1;
        if (p->online && p->area == local_area && !p->cutscene && !p->dead && (!owner || p->id < owner)) owner = p->id;
    }
    return owner;
}
static int owner_now = -1;
// The owner the client itself elected at its last check (any eligible player under sticky ownership).
static uint16_t client_owner; static uint64_t client_owner_at;
static void motion_seen(const SstEnemyMotion *m, void *user) {
    (void)user;
    // Samples queued during a consumer stall predate this stable window; the bridge ages them out.
    static uint64_t mismatch_since; static unsigned matches;
    if (owner_now < 0 || sst_now_ms() - m->received_ms > 200) { mismatch_since = 0; matches = 0; return; }
    motion_from_owner++;
    // Compare with the owner the client elected (sticky), falling back to the model's lowest-ID owner.
    int expect = client_owner && model_eligible(client_owner) && sst_now_ms() - client_owner_at < 200 ?
        client_owner : owner_now;
    // Sticky handoffs can briefly relay the previous owner's samples (the bridge ignores them); only a
    // disagreement that persists for 1.5 s (not cleared by a sustained run of matching samples) is a split brain.
    if (m->from == expect) { if (++matches >= 5) mismatch_since = 0; }
    else { matches = 0; if (!mismatch_since) mismatch_since = sst_now_ms(); }
    EXPECT(m->from == expect || !mismatch_since || sst_now_ms() - mismatch_since < 1500,
           "client received enemy movement from %u while %d owns the area for 1.5 s", m->from, expect);
}
typedef struct { bool seen; uint32_t generation; SstScene scene; uint32_t tick; } Seen;
static Seen seen_players[65536];
static SstPropState prop_state;
static void prop_arrived(const SstProp *p, void *user) {
    (void)user; sst_props_update(&prop_state, p->from, p->presence_generation, p, sst_now_ms());
}
// The bridge binds the current-area roster each tick; a prop target must never outlive the
// presence (JOIN, SCENE, LEAVE, reconnect) that sent it.
static void check_props(const SstPlayer *ps, int n, uint64_t now) {
    if (sst_net_status(NULL, 0) != SST_ONLINE) { sst_props_reset(&prop_state); return; }
    sst_props_begin(&prop_state, &areas[local_area], local_epoch);
    SstPropPresence roster[SST_MAX_PLAYERS + 1]; size_t count = 0;
    roster[count++] = (SstPropPresence){sst_net_my_id(), sst_net_generation()};
    for (int i = 0; i < n && count <= SST_MAX_PLAYERS; i++)
        if (area_index(&ps[i].scene) == local_area) roster[count++] = (SstPropPresence){ps[i].id, ps[i].presence_generation};
    if (roster[0].id && count <= SST_MAX_PLAYERS) sst_props_roster(&prop_state, roster, count);
    if (now >= stall_until) sst_net_poll_props(prop_arrived, NULL);
    // Like the game bridge, read targets at a clock taken after the poll: a carry the net thread
    // stamped after this check began would otherwise look future-dated (not fresh) for one tick.
    now = sst_now_ms();
    for (int k = 0; k < PEERS; k++) {
        SstPropKey key = peer_key(k, local_area); SstProp out;
        Peer *src = &peers[k];
        if (!sst_props_get(&prop_state, &key, now, &out)) {
            if (src->online && src->area == local_area && !src->cutscene && !src->dead && !src->tainted &&
                now - src->boundary_at > 1500 && now > src->idle_until + 1500 && now - local_stable_at > 1500 &&
                now >= stall_until + 500) {
                props_live++;
                violation("stable peer %d carry not reproduced", k);
                src->boundary_at = now;
            }
            continue;
        }
        props_checked++;
        const SstPlayer *owner = NULL;
        for (int i = 0; i < n; i++) if (ps[i].id == out.from) owner = &ps[i];
        EXPECT(owner && owner->presence_generation == out.presence_generation && area_index(&owner->scene) == local_area,
               "carry from %u (presence %u) outlived its presence", out.from, out.presence_generation);
        EXPECT((int)out.origin[0] == k, "prop key %d replays slot %d", k, (int)out.origin[0]);
        int area, slot; uint32_t epoch;
        if (owner && owner->has_pose && decode(&owner->pose, &area, &slot, &epoch))
            EXPECT(epoch == (uint32_t)out.origin[1], "carry from epoch %u shown for presence epoch %u",
                   (uint32_t)out.origin[1], epoch);
        EXPECT(src->online || now - src->offline_at < 2000, "departed peer %d carry still replayed", k);
    }
}
// Skeleton coverage is judged per display window, not by wall clock: a window is one remote
// presence (id + presence generation) shown in the client's area on consecutive check ticks.
// Peers start streaming skeletons at most 650 ms after a presence boundary and then every 6
// frames, so a window of SKEL_WINDOW_TICKS (>= 1.5 s of frames) must have presented a tagged
// skeleton at least once; windows shorter than that judge nothing, and so does a window whose
// source was idle (it stops streaming), dead (liveness needs no skeleton then) or tainted (the
// host may drop its frames) at any tick.
// Coverage, also by ground truth rather than wall clock: if any peer was live, stable and in the
// client's area (the liveness conditions) for SKEL_WINDOW_TICKS ticks, at least one judged
// window must exist. A run where that never happened (short runs, unlucky seeds) proves nothing
// about skeletons and passes; the liveness check flags a missing display on its own.
enum { SKEL_WINDOW_TICKS = 150 };
typedef struct { uint16_t id; uint32_t presence, ticks; bool skel, excused; } DisplayWindow;
static DisplayWindow windows[SST_MAX_PLAYERS];
static int window_count;
static unsigned long skel_windows, skel_windows_unchecked, skel_windows_excused;
static unsigned long skel_windows_due; // ground truth: a live peer stayed stable in the client's area that long
static void window_close(const DisplayWindow *w) {
    if (w->ticks < SKEL_WINDOW_TICKS) return;
    if (w->excused && !w->skel) { skel_windows_excused++; return; }
    skel_windows++;
    if (!w->skel) {
        skel_windows_unchecked++;
        violation("remote %u (presence %u) displayed %u ticks without a streamed skeleton", w->id, w->presence, w->ticks);
    }
}
static void windows_update(const SstRemote *shown, const bool *skel, const bool *excused, int count) {
    DisplayWindow next[SST_MAX_PLAYERS]; int m = 0;
    for (int i = 0; i < count && m < SST_MAX_PLAYERS; i++) {
        DisplayWindow w = {shown[i].id, shown[i].presence_generation, 0, false, false};
        for (int k = 0; k < window_count; k++)
            if (windows[k].id == w.id && windows[k].presence == w.presence) { w = windows[k]; windows[k].ticks = 0; }
        w.ticks++; w.skel |= skel[i]; w.excused |= excused[i];
        next[m++] = w;
    }
    for (int k = 0; k < window_count; k++) window_close(&windows[k]); // ended windows (continued ones were zeroed)
    memcpy(windows, next, sizeof next); window_count = m;
}
static void windows_finish(void) {
    for (int k = 0; k < window_count; k++) window_close(&windows[k]);
    window_count = 0;
}

static void check_client(uint64_t frame) {
    uint64_t now = sst_now_ms();
    SstStatus status = sst_net_status(NULL, 0);
    EXPECT(status != SST_FAILED, "client entered FAILED (auto-reconnect stops)");
    SstConnectionStats stats = sst_net_stats();
    static unsigned last_udp; if (stats.udp_received >= last_udp) udp_received_total += stats.udp_received - last_udp;
    last_udp = stats.udp_received;
    EXPECT(stats.queued_bytes <= 256 * 1024, "client send queue grew to %llu bytes", (unsigned long long)stats.queued_bytes);
    uint32_t generation = sst_net_generation();
    if (generation != last_generation) {
        EXPECT((int32_t)(generation - last_generation) > 0, "connection generation went backwards");
        memset(seen_players, 0, sizeof seen_players);
        last_generation = generation; local_stable_at = now;
        uint16_t id = sst_net_my_id();
        if (local_expect_id && id) {
            EXPECT(id == local_expect_id, "own-client reconnect with the same session changed ID %u -> %u", local_expect_id, id);
            local_expect_id = 0;
        }
        local_reconnect_deadline = 0; attempts_armed = false;
        handshakes_seen++;
        note("client handshake %u as id %u", generation, id);
    }
    if (attempts_armed && status != SST_ONLINE) {
        // Backoff may legitimately escalate across failed connects while the host was down, but
        // once the host is reachable, the next attempts must succeed.
        SstNetDiag d = sst_net_diag();
        if (d.attempts > attempts_base + 2) {
            violation("client made %u connect attempts after the host became reachable without joining (%s)",
                      d.attempts - attempts_base, d.last_error);
            attempts_armed = false;
        }
    }
    if (status == SST_ONLINE) attempts_armed = false;
    if (local_reconnect_deadline && status != SST_ONLINE && now > local_reconnect_deadline) {
        SstNetDiag d = sst_net_diag();
        violation("client still offline %llu ms after the host became reachable (phase %s, retry in %llu ms)",
                  (unsigned long long)(now - local_reconnect_deadline + 3000), sst_net_phase_name(d.phase),
                  (unsigned long long)d.next_retry_in_ms);
        local_reconnect_deadline = 0;
    }
    SstPlayer ps[SST_MAX_PLAYERS];
    int n = sst_net_players(ps, SST_MAX_PLAYERS);
    for (int i = 0; i < n; i++) {
        SstPlayer *p = &ps[i];
        EXPECT(p->id && p->id != sst_net_my_id(), "roster lists invalid/own id %u", p->id);
        for (int j = 0; j < i; j++) EXPECT(ps[j].id != p->id, "roster lists id %u twice", p->id);
        Seen *s = &seen_players[p->id];
        if (s->seen) {
            EXPECT((int32_t)(p->presence_generation - s->generation) >= 0, "presence generation of %u went backwards", p->id);
            if (memcmp(&s->scene, &p->scene, sizeof s->scene))
                EXPECT(p->presence_generation != s->generation, "player %u changed scene without a new presence", p->id);
            if (p->has_pose && p->presence_generation == s->generation && s->tick)
                EXPECT((int32_t)(p->pose.tick - s->tick) >= 0, "pose tick of %u went backwards in one presence", p->id);
        }
        s->seen = true; s->generation = p->presence_generation; s->scene = p->scene;
        s->tick = p->has_pose ? p->pose.tick : 0;
        if (p->has_pose) {
            int area, slot; uint32_t epoch;
            checked_poses++;
            bool ok = decode(&p->pose, &area, &slot, &epoch);
            EXPECT(ok, "client kept an undecodable pose for %u", p->id);
            if (ok) EXPECT(area == area_index(&p->scene), "client pairs player %u area %d with a pose from area %d",
                           p->id, area_index(&p->scene), area);
            if (ok && slot < PEERS) {
                Peer *src = &peers[slot];
                bool departed = !src->online && now - src->offline_at > 2000;
                EXPECT(!departed, "departed peer %d still listed with a pose %llu ms after leaving", slot,
                       (unsigned long long)(now - src->offline_at));
            }
        }
    }
    check_props(ps, n, now);
    static unsigned recoveries_this_connection;
    if (stats.queue_recoveries > recoveries_this_connection) recoveries_seen += stats.queue_recoveries - recoveries_this_connection;
    recoveries_this_connection = stats.queue_recoveries;
    owner_now = expected_owner(now);
    if (owner_now >= 0) {
        checked_owner++;
        uint16_t owner = sst_net_motion_owner(&areas[local_area], !local_dead && !local_cutscene);
        EXPECT(owner == owner_now || (owner && model_eligible(owner)),
               "client elects movement owner %u, expected %d or another eligible player", owner, owner_now);
        client_owner = owner; client_owner_at = now;
    }
    // Production render path.
    sst_remote_frame(&areas[local_area], frame);
    SstRemote shown[SST_MAX_PLAYERS];
    int count = sst_remote_network_sample(&areas[local_area], shown, SST_MAX_PLAYERS);
    bool shown_skel[SST_MAX_PLAYERS] = {0}, shown_excused[SST_MAX_PLAYERS] = {0};
    for (int i = 0; i < count; i++) {
        int area, slot; uint32_t epoch;
        bool ok = decode(&shown[i].pose, &area, &slot, &epoch);
        checked_displays++;
        EXPECT(ok, "displayed remote %u blends across a presence boundary (%.2f,%.2f,%.2f)", shown[i].id,
               shown[i].pose.pos[0], shown[i].pose.pos[1], shown[i].pose.pos[2]);
        if (!ok) continue;
        EXPECT(area == local_area, "remote %u from area %d displayed in area %d", shown[i].id, area, local_area);
        if (slot < PEERS) {
            Peer *src = &peers[slot];
            EXPECT(src->online || now - src->offline_at < 2000, "departed peer %d still displayed", slot);
            shown_excused[i] = !src->online || src->tainted || src->dead || now < src->idle_until;
        }
        // The streamed skeleton the renderer would use (same arguments as the render path):
        // only this presence's, never a blend with another presence, area or departed peer.
        SstRigFrame rf; unsigned tag[3], want[3];
        if (sst_rig_remote_frame(shown[i].id, shown[i].presence_generation, shown[i].tick_a, shown[i].tick_c,
                                 shown[i].tick_t, sst_now_ms(), &rf)) {
            skel_checked++; shown_skel[i] = true;
            skel_tag_of(area, slot, epoch, want);
            bool tagged = skel_tag(&rf, tag);
            EXPECT(tagged, "skeleton of %u blends presences or is corrupt", shown[i].id);
            if (tagged)
                EXPECT(skel_same(tag, want), "skeleton of %u (presence %u) shows area/slot %u epoch %u; its pose: area %d slot %d epoch %u",
                       shown[i].id, shown[i].presence_generation, tag[0], tag[1] + 1000 * tag[2], area, slot, epoch);
        }
    }
    windows_update(shown, shown_skel, shown_excused, count);
    // Players absent from the roster have no skeleton at all (LEAVE forgets, reconnects reset).
    static uint8_t ever[65536];
    static uint32_t max_presence;
    for (int i = 0; i < n; i++) {
        ever[ps[i].id] = 1;
        if (ps[i].presence_generation > max_presence) max_presence = ps[i].presence_generation;
    }
    ever[0x7ffe] = 1; // proxy-injected skeletons for a player that never joined
    if (frame % 50 == 0) {
        SstPlayer again[SST_MAX_PLAYERS];
        for (unsigned id = 1; id < 65536; id++) {
            if (!ever[id]) continue;
            bool listed = false;
            for (int i = 0; i < n; i++) if (ps[i].id == id) listed = true;
            if (listed) continue;
            for (uint32_t pres = 0; pres <= max_presence + 2; pres++) {
                skel_absent_checked++;
                if (!sst_rig_remote_newest((uint16_t)id, pres, NULL)) continue;
                int m = sst_net_players(again, SST_MAX_PLAYERS);
                for (int i = 0; i < m; i++) if (again[i].id == id) listed = true;
                EXPECT(listed, "skeleton kept for absent player %u (presence %u)", id, pres);
                break;
            }
        }
    }
    // Liveness: a stable, live, same-area peer is displayed with its current incarnation.
    static uint32_t eligible_run[PEERS]; // consecutive ticks a live peer had to be displayed with a skeleton
    bool eligible[PEERS] = {0};
    if (status == SST_ONLINE && now - local_stable_at > 1500)
        for (int k = 0; k < PEERS; k++) {
            Peer *src = &peers[k];
            if (!src->online || src->tainted || src->area != local_area || now - src->boundary_at < 1500 ||
                now < src->idle_until + 1500)
                continue;
            eligible[k] = !src->dead;
            bool found = false;
            checked_live++;
            for (int i = 0; i < count; i++) {
                int area, slot; uint32_t epoch;
                if (shown[i].id == src->id && decode(&shown[i].pose, &area, &slot, &epoch) && slot == k &&
                    epoch == src->epoch) {
                    found = true;
                    SstRigFrame rf;
                    uint32_t newest;
                    bool old_restart = false;
                    if (src->skel_restarted && sst_rig_remote_newest(shown[i].id, shown[i].presence_generation, &newest))
                        for (unsigned o = 0; o < src->skel_restarted && o < SKEL_OLD_TICKS; o++)
                            old_restart |= newest == src->skel_old_ticks[o];
                    if (!src->dead && !old_restart && !sst_rig_remote_frame(shown[i].id, shown[i].presence_generation, shown[i].tick_a,
                                                            shown[i].tick_c, shown[i].tick_t, sst_now_ms(), &rf)) {
                        violation("stable peer %d (id %u) displayed without its streamed skeleton", k, src->id);
                        src->boundary_at = now;
                    }
                }
            }
            if (!found) {
                violation("stable peer %d (id %u, epoch %u, tick %u) not displayed in shared area %d", k, src->id,
                          src->epoch, src->tick, local_area);
                src->boundary_at = now; // report once per stable interval
            }
        }
    for (int k = 0; k < PEERS; k++) {
        eligible_run[k] = eligible[k] ? eligible_run[k] + 1 : 0;
        if (eligible_run[k] == SKEL_WINDOW_TICKS) skel_windows_due++;
    }
}

// ---------------------------------------------------------------- malformed traffic
static bool malformed_to_host(Peer *p) {
    uint8_t b[600] = {0};
    unsigned choice = rnd(8);
    switch (choice) {
    case 0: { uint32_t bad = 0; send_all(p->fd, &bad, 4); break; }                 // zero length
    case 1: { uint32_t bad = 70000; send_all(p->fd, &bad, 4); break; }             // oversized
    case 2: frame_out(p->fd, 0x11, b, 20); break;                                  // short POSE
    case 3: b[0] = 200; frame_out(p->fd, 0x10, b, 4); break;                        // SCENE string overrun
    case 4: b[0] = 17; frame_out(p->fd, 0x20, b, 4); break;                         // FLAG kind
    case 5: frame_out(p->fd, 0x30, b, 3); break;                                    // ENEMY truncated
    case 6: frame_out(p->fd, 0x01, b, 2); break;                                    // repeated HELLO (ignored)
    default: frame_out(p->fd, 0x7e, b, 9); break;                                   // unknown type (ignored)
    }
    return choice < 6; // the host closes the sender
}
static void malformed_to_client(void) {
    uint8_t b[600] = {0};
    switch (rnd(12)) {
    case 0: proxy_frame(0x03, b, 2, 3); break;                                     // JOIN id 0, truncated
    case 1: b[0] = 0; b[1] = 0; b[2] = 0; b[3] = 0; proxy_frame(0x03, b, 4, 5); break; // JOIN id 0
    case 2: proxy_frame(0x04, b, 3, 4); break;                                     // LEAVE wrong size
    case 3: b[0] = 1; b[2] = 250; proxy_frame(0x10, b, 6, 7); break;                // SCENE overrun
    case 4: { b[0] = (uint8_t)peers[rnd(PEERS)].id; float nan = NAN; memcpy(b + 6, &nan, 4);
              proxy_frame(0x11, b, 38, 39); break; }                                // POSE NaN
    case 5: b[0] = 1; proxy_frame(0x11, b, 12, 13); break;                          // POSE short
    case 6: proxy_frame(0x30, b, 7, 8); break;                                      // ENEMY garbage
    case 7: b[2] = 5; memcpy(b + 3, "F001r", 5); proxy_frame(0x31, b, 40, 41); break; // MOTION short
    case 8: proxy_frame(0x34, b, 30, 31); break;                                    // PROPS garbage
    case 9: proxy_frame(0x33, b, 9, 10); break;                                     // PICKUP garbage
    case 10: proxy_frame(0x0a, b, 3, 4); break;                                     // UDP_SCENE short
    default: proxy_frame(0x6f, b, 1, 2); break;                                     // unknown type
    }
}

// Injected SKEL at frame boundaries: corrupted segments for a live player (must be rejected) and
// valid segments for an ID that never joined (must be ignored).
static void skel_to_client(void) {
    uint8_t b[2 + SKEL_BUF], seg[2][SKEL_BUF]; size_t n[2];
    unsigned tag[3] = {999, 999, 999};
    if (!skel_segments(UINT32_MAX - srnd(4), tag, seg, n)) return;
    unsigned s = srnd(2);
    if (srnd(2)) {
        uint16_t id = peers[srnd(PEERS)].id; b[0] = (uint8_t)id; b[1] = (uint8_t)(id >> 8);
        size_t bn = skel_corrupt(seg[s], n[s], s, b + 2, srnd(8));
        proxy_frame(0x12, b, (uint32_t)(2 + bn), (uint32_t)(3 + bn));
    } else {
        b[0] = 0xfe; b[1] = 0x7f; memcpy(b + 2, seg[s], n[s]);
        proxy_frame(0x12, b, (uint32_t)(2 + n[s]), (uint32_t)(3 + n[s]));
    }
}

// ---------------------------------------------------------------- main soak
static void drain_flag(uint8_t kind, uint16_t index, uint8_t value, uint16_t from, void *user) {
    (void)from; (void)user;
    int slot = flag_slot(kind, index);
    if (slot >= 0 && value) flag_delivered[slot] = 1;
}
static void drain_enemy(const SstEnemyEvent *e, void *user) { (void)e; (void)user; }
static void host_start(void) {
    char why[160];
    for (int attempt = 0; attempt < 50; attempt++) {
        if (sst_host_start(host_port, "coop", why, sizeof why)) {
            host_port = sst_host_port(); host_up = true; host_generation++;
            memset(flag_cached, 0, sizeof flag_cached); memset(flag_delivered, 0, sizeof flag_delivered);
            return;
        }
        usleep(100000);
    }
    fprintf(stderr, "host start failed: %s\n", why); exit(2);
}

static void soak(unsigned seconds) {
    host_start();
    proxy_start();
    local_config = (SstConfig){.host = "127.0.0.1", .port = proxy_port, .room = "coop", .team = "team",
                               .name = "Observer", .auto_reconnect = true, .use_udp = udp_mode};
    if (udp_mode) local_config.port = host_port;
    local_tick = UINT32_MAX - 300; // wraps during the first seconds
    local_area = 0;
    sst_net_start(&local_config);
    local_scene();
    for (int i = 0; i < PEERS; i++) {
        peers[i] = (Peer){.fd = -1, .slot = i, .area = (int)rnd(2), .tick = UINT32_MAX - rnd(200)};
        for (int k = 0; k < 16; k++) peers[i].session[k] = (uint8_t)rnd32();
        peer_join(&peers[i], false);
    }
    size_t baseline_bytes = 0; bool baseline = false;
    uint64_t end = sst_now_ms() + (uint64_t)seconds * 1000, frame = 0;
    while (sst_now_ms() < end) {
        uint64_t now = sst_now_ms();
        frame++;
        if (!host_up && now >= host_restart_at) {
            host_start();
            note("host restarted (session %u)", host_generation);
            attempts_armed = sst_net_status(NULL, 0) != SST_ONLINE; attempts_base = sst_net_diag().attempts;
            for (int i = 0; i < PEERS; i++) peers[i].rejoin_at = now + rnd(500);
        }
        for (int i = 0; i < PEERS; i++) {
            Peer *p = &peers[i];
            if (p->fd >= 0 && now >= p->slow_until) peer_read(p);
            if (p->online && p->slow_until && now >= p->slow_until + 1000) {
                p->slow_until = 0; p->tainted = false; p->boundary_at = now;
                note("peer %d kept by the host after its stall", p->slot);
            }
            if (p->online && p->dead && now >= p->dead_until) {                // reload after death
                p->dead = false; peer_scene(p); peer_pose(p);
                note("peer %d reloaded after death", p->slot);
            }
            if (!p->online && host_up && p->fd < 0 && now >= p->rejoin_at) {
                uint16_t old = p->id;
                bool fresh = !rnd(3);
                if (peer_join(p, fresh) && !fresh && p->last_id && p->last_id == old && host_generation == p->host_gen)
                    EXPECT(p->id == old, "peer %d same-session rejoin changed id %u -> %u", i, old, p->id);
                p->last_id = p->id; p->host_gen = host_generation;
            }
            if (p->online && p->fd >= 0 && now >= p->idle_until && frame % 3 == (unsigned)i % 3) {
                peer_pose(p);
                if (frame % 6 == (unsigned)i % 3 && now >= p->skel_hold_until) peer_skel(p);
            }
            if (p->online && p->fd >= 0 && now >= p->idle_until && frame % 10 == (unsigned)i) peer_motion(p);
            if (p->online && p->fd >= 0 && now >= p->idle_until && !p->dead && !p->cutscene && frame % 10 == (unsigned)i + 4)
                peer_prop(p);
        }
        if (local_dead && now >= local_dead_until) {
            local_dead = false; local_scene(); note("local reloaded after death");
        }
        if (sst_net_status(NULL, 0) == SST_ONLINE && frame % 3 == 0) local_pose();
        if (sst_net_status(NULL, 0) == SST_ONLINE && frame % 6 == 3) local_skel();
        owner_now = expected_owner(now);
        // Drain consumer queues as the game bridge would, except while a native menu/load stalls it.
        if (now >= stall_until) {
            sst_net_poll_flags(drain_flag, NULL);
            sst_net_poll_enemies(drain_enemy, NULL);
            sst_net_poll_motion(motion_seen, NULL);
            sst_net_poll_pickups(NULL, NULL);
            sst_net_poll_chests(NULL, NULL);
            sst_net_take_world_request();
        }
        check_client(frame);

        bool calm = (now - t_start) % 9000 >= 5500 || now + 8000 > end;
        // Skeleton coverage on every run: in the event-free tail, keep a live peer in the
        // client's area (no rnd() draw, so the seeded schedule is unchanged).
        if (now + 8000 > end && host_up) {
            Peer *mate = NULL; bool shared = false;
            for (int k = 0; k < PEERS; k++) {
                Peer *q = &peers[k];
                if (!q->online || q->fd < 0 || q->tainted || q->dead) continue;
                if (q->area == local_area) shared = true; else if (!mate) mate = q;
            }
            if (!shared && mate) {
                mate->area = local_area; peer_scene(mate); peer_pose(mate);
                note("peer %d -> area %d epoch %u (tail coverage)", mate->slot, mate->area, mate->epoch);
            }
        }
        if (!calm && frame % 40 == 0) {
            Peer *p = &peers[rnd(PEERS)];
            unsigned kind = rnd(100);
            if (kind < 18 && p->online) {                                  // peer area change / same-area reload
                events[0]++; p->area = rnd(3) ? pick_area() : p->area; peer_scene(p);
                if (!srnd(3)) peer_skel(p);
                peer_pose(p);
                note("peer %d -> area %d epoch %u", p->slot, p->area, p->epoch);
            } else if (kind < 24 && p->online && !p->dead) {               // death, game over, reload
                events[1]++; p->dead = true; p->dead_until = now + 800 + rnd(1500); p->boundary_at = now; peer_pose(p);
                note("peer %d died", p->slot);
            } else if (kind < 32 && p->online) {                           // unplanned disconnect, maybe mid-frame
                events[2]++;
                if (rnd(2)) { uint8_t part[9] = {37, 0, 0, 0, 0x11, 1, 2, 3, 4}; send_all(p->fd, part, sizeof part); }
                p->last_id = p->id; p->host_gen = host_generation;
                peer_drop(p, "unplanned disconnect");
            } else if (kind < 36 && p->online) {                           // live socket replacement
                events[3]++;
                int old = p->fd; uint16_t id = p->id;
                p->fd = -1; p->online = false;
                if (peer_join(p, false)) EXPECT(p->id == id, "live replacement changed id %u -> %u", id, p->id);
                close(old);
            } else if (kind < 42 && p->online) {                           // malformed frame to the host
                events[4]++; p->tainted = malformed_to_host(p);
                note("peer %d sent malformed traffic", p->slot);
            } else if (kind < 47 && p->online) {                           // idle (stale pose)
                events[5]++; p->idle_until = now + 1200 + rnd(1800);
                note("peer %d idle", p->slot);
            } else if (kind < 50 && p->online && !p->tainted) {            // slow reader under an enemy flood
                events[16]++; p->tainted = true; p->slow_until = now + 2000 + rnd(3000);
                for (int k = 0; k < PEERS; k++) if (peers[k].online && &peers[k] != p && !peers[k].tainted) {
                    if (peers[k].area != p->area) { peers[k].area = p->area; peer_scene(&peers[k]); peer_pose(&peers[k]); }
                    peer_enemies(&peers[k], 2000 + rnd(4000)); break;
                }
                note("peer %d stops reading during an enemy flood", p->slot);
            } else if (kind < 54) {                                        // consumer stall + progress/damage burst
                events[17]++; stall_until = now + 1500 + rnd(2500);
                bool flood = false;
                for (int k = 0; k < PEERS; k++) if (peers[k].online && !peers[k].tainted) {
                    peer_flags(&peers[k], 600 + rnd(1200));
                    if (!flood) { // one teammate fights in the stalled player's area: overflow its damage queue
                        if (peers[k].area != local_area) { peers[k].area = local_area; peer_scene(&peers[k]); peer_pose(&peers[k]); }
                        peer_enemies(&peers[k], 600 + rnd(400)); flood = true;
                    }
                }
                note("client consumer stalled during a progress/damage burst");
            } else if (kind < 60) {                                        // local area change / reload
                events[6]++; local_area = rnd(3) ? pick_area() : local_area; local_scene();
                note("local -> area %d", local_area);
            } else if (kind < 64) {                                        // local death and reload
                if (!local_dead) {
                    events[7]++; local_dead = true; local_dead_until = now + 800 + rnd(1500);
                    local_stable_at = now; local_pose(); note("local died");
                }
            } else if (kind < 70 && !udp_mode) {                           // own-client transport loss
                events[8]++;
                bool was_online = sst_net_status(NULL, 0) == SST_ONLINE && host_up;
                if (was_online) local_expect_id = sst_net_my_id();
                proxy_command_cut(rnd(2) ? CUT_MID_FRAME : CUT_CLEAN);
                if (was_online) local_reconnect_deadline = sst_now_ms() + 3000; // backoff restarts at 1 s
                note("client transport cut");
            } else if (kind < 73) {                                        // own-client Disconnect/Connect
                events[9]++; sst_net_stop(); sst_net_start(&local_config); local_scene();
                local_expect_id = 0; local_reconnect_deadline = host_up ? sst_now_ms() + 3000 : 0; attempts_armed = false;
                note("client restarted (new session)");
            } else if (kind < 82 && !udp_mode) {                           // malformed frames to the client
                events[10]++; for (unsigned k = 1 + rnd(4); k; k--) malformed_to_client();
                for (unsigned k = srnd(4); k; k--) skel_to_client();
            } else if (kind < 84 && !udp_mode) {                           // corrupt framing to the client
                events[11]++; uint8_t b[1] = {0}; proxy_frame(0x11, b, 0, rnd(2) ? 0 : 1u << 20);
                if (sst_net_status(NULL, 0) == SST_ONLINE && host_up) local_reconnect_deadline = sst_now_ms() + 3000;
                note("corrupt frame length sent to client");
            } else if (kind < 87 && host_up) {                             // host leaves and returns
                events[12]++; sst_host_stop(); host_up = false; host_restart_at = now + 200 + rnd(1500);
                for (int k = 0; k < PEERS; k++) if (peers[k].fd >= 0) { peers[k].slow_until = 0; peer_read(&peers[k]); }
                local_expect_id = 0; local_reconnect_deadline = 0; attempts_armed = false;
                note("host stopped");
            } else if (kind < 89 && p->online) {                           // fifth player rejected
                events[13]++;
                int fd = socket(AF_INET, SOCK_STREAM, 0);
                struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(host_port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
                if (!connect(fd, (void *)&a, sizeof a)) {
                    uint8_t b[300]; size_t n = 0; b[n++] = SST_PROTO & 255; b[n++] = SST_PROTO >> 8;
                    n += put_s(b + n, "Extra"); n += put_s(b + n, "coop"); n += put_s(b + n, "team");
                    for (int k = 0; k < 16; k++) b[n++] = (uint8_t)rnd32();
                    frame_out(fd, 0x01, b, n);
                }
                usleep(20000); close(fd);
            } else if (kind < 92) {                                        // cutscene / native menu toggles
                events[13]++;
                if (rnd(2) && p->online) { p->cutscene = !p->cutscene; p->boundary_at = now; peer_pose(p); }
                else { local_cutscene = !local_cutscene; local_stable_at = now; local_pose(); }
                note("cutscene toggled");
            } else if (kind < 94) {                                        // flags and world request bursts
                events[14]++;
                for (int k = 0; k < 64; k++) sst_net_send_flag(1, (uint16_t)(9 + rnd(4)), 1);
                sst_net_request_world();
            } else {                                                       // everyone idles
                events[15]++;
                for (int k = 0; k < PEERS; k++) peers[k].idle_until = now + 1500 + rnd(1000);
                note("global idle");
            }
        }
        // Compare like with like: the embedded host owns a ~2 MiB arena while running.
        if (!baseline && host_up && sst_now_ms() > t_start + 4000 && __sanitizer_get_current_allocated_bytes) {
            baseline_bytes = __sanitizer_get_current_allocated_bytes(); baseline = true;
        }
        usleep(10000);
    }
    if (sst_net_status(NULL, 0) == SST_ONLINE && host_up && sst_now_ms() - local_stable_at > 3000) {
        unsigned cached = 0, missing = 0;
        for (int i = 0; i < FLAG_UNIVERSE; i++) { cached += flag_cached[i]; missing += flag_cached[i] && !flag_delivered[i]; }
        fprintf(stderr, "flags: %u cached this host session, %u not delivered to the client\n", cached, missing);
        EXPECT(!missing, "%u cached progress flags never reached the client", missing);
    }
    if (!host_up) host_start();
    if (baseline) {
        size_t now_bytes = __sanitizer_get_current_allocated_bytes();
        fprintf(stderr, "heap: %zu -> %zu bytes\n", baseline_bytes, now_bytes);
        EXPECT(now_bytes <= baseline_bytes + (1u << 20), "heap grew by %zu bytes", now_bytes - baseline_bytes);
    }
    pthread_mutex_lock(&proxy_mu); unsigned frame_errors = proxy_host_frame_errors; pthread_mutex_unlock(&proxy_mu);
    EXPECT(!frame_errors, "host emitted %u malformed frames to the client", frame_errors);
    windows_finish();
    sst_net_stop();
    for (int i = 0; i < PEERS; i++) if (peers[i].fd >= 0) close(peers[i].fd);
    proxy_stop();
    sst_host_stop();
}

int main(int argc, char **argv) {
    uint64_t seed = 0x5eed5eedULL;
    unsigned seconds = 30;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--seed") && i + 1 < argc) seed = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = (unsigned)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--quiet")) quiet = true;
        else if (!strcmp(argv[i], "--udp")) udp_mode = true;
        else { fprintf(stderr, "usage: %s [--seed N] [--seconds N] [--udp] [--quiet]\n", argv[0]); return 2; }
    }
    rng = seed ? seed : 1;
    t_start = sst_now_ms();
    fuzz_pose_buffer(200);
    fuzz_remote_sample(400);
    fuzz_rig_remote(300);
    fprintf(stderr, "skeleton fuzz: %lu accepted updates, %lu/%lu queries presented\n", skel_fuzz_accepts,
            skel_fuzz_frames, skel_fuzz_queries);
    EXPECT(skel_fuzz_accepts > 1000 && skel_fuzz_frames > 1000, "skeleton fuzz exercised too little");
    unsigned pure = violations;
    fprintf(stderr, "lifecycle soak: pure playout fuzz %s\n", pure ? "FAILED" : "passed");
    if (seconds) soak(seconds);
    fprintf(stderr, "events: area %u death %u drop %u replace %u bad-to-host %u idle %u local-area %u local-death %u "
            "cut %u restart %u bad-to-client %u bad-length %u host-restart %u fifth/cutscene %u flags %u global-idle %u "
            "slow-reader %u stall %u\n",
            events[0], events[1], events[2], events[3], events[4], events[5], events[6], events[7], events[8],
            events[9], events[10], events[11], events[12], events[13], events[14], events[15], events[16], events[17]);
    fprintf(stderr, "queues: %lu automatic recoveries; props: %lu replayed carries checked\n", recoveries_seen, props_checked);
    fprintf(stderr, "udp: %u datagrams received by the client\n", udp_received_total);
    fprintf(stderr, "skeletons: %lu forwarded to peers (%lu tag-checked), %lu malformed sent, %lu displayed checked, "
            "%lu absent-player probes\n", skel_forwarded, skel_tag_checked, skel_sent_bad, skel_checked, skel_absent_checked);
    fprintf(stderr, "skeleton windows: %lu remote displays of >= %d ticks, %lu without a skeleton, %lu excused (idle/tainted); "
            "%lu due by ground truth\n", skel_windows, SKEL_WINDOW_TICKS, skel_windows_unchecked, skel_windows_excused,
            skel_windows_due);
    // Three peers start in two areas, so two always share one from the first second: the host
    // forwards their tagged skeletons to each other well within 10 s.
    if (seconds >= 10) EXPECT(skel_tag_checked > 0, "host never forwarded a tagged skeleton to a peer");
    EXPECT(!skel_windows_due || skel_windows, "%lu stable same-area peer windows but no remote displayed %d ticks with a skeleton",
           skel_windows_due, SKEL_WINDOW_TICKS);
    fprintf(stderr, "checked: %lu roster poses, %lu displayed remotes, %lu liveness, %lu client handshakes, "
            "%lu owner elections, %lu owned movement samples\n",
            checked_poses, checked_displays, checked_live, handshakes_seen, checked_owner, motion_from_owner);
    if (violations) {
        fprintf(stderr, "lifecycle soak FAILED (seed %#llx): %u violations. Recent events:\n",
                (unsigned long long)seed, violations);
        for (unsigned i = log_n > LOG_RING ? log_n - LOG_RING : 0; i < log_n; i++)
            fprintf(stderr, "  %s\n", log_ring[i % LOG_RING]);
        return 1;
    }
    printf("lifecycle soak: seed %#llx, %u s, all invariants held\n", (unsigned long long)seed, seconds);
    return 0;
}
