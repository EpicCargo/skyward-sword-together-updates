// SPDX-License-Identifier: MIT
// Per-game-frame co-op CPU cost outside the skeleton rig (rig_bench_test covers the rig):
// 4-player session (this client + 3 peers), 256 enemy actors. Prints microseconds per frame
// and an output hash per component, so two builds can be compared for identical behaviour.
// Timings are only meaningful from an unsanitized -O2 build (make build/frame_bench); the test
// target runs it sanitized for correctness and never asserts on time.
#include "../src/sst_net.c" // queue_live, udp_tick and on_frame_locked run under the network lock
#include "../src/sst_enemy_motion.h"
#include "../src/sst_notice.h"
#include "../src/sst_props.h"
#include "../src/sst_remote.h"
#include "../src/sst_enemy_anim.h"
#include "../src/sst_teammate.h"
#include "../src/sst_destinations.h"
#include <assert.h>
#include <stddef.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

static unsigned failures, checks;
#define CHECK(x) do { checks++; if (!(x)) { failures++; fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }
static uint64_t fnv(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001b3ull; }
    return h;
}
#define FNV0 0xcbf29ce484222325ull
enum { ACTORS = 256, PEERS = 3, FRAMES = 600 };
static const uint16_t profiles[] = {0x14f, 0x156, 0x158, 0x15a, 0x15c, 0x15f, 0x162, 0x163};
static uint64_t actor_key(unsigned i) { uint16_t p = profiles[i % 8]; return (uint64_t)p << 16 | (uint64_t)(i + 1) << 32 | (i & 0xff); }
static uint16_t actor_profile(unsigned i) { return profiles[i % 8]; }

// ---- enemy motion follower (sst_enemy_motion.c): observe + receive + sample + reconcile, 256 actors
static SstMotionState motion;
static void motion_frames(double *per_frame, uint64_t *hash) {
    SstScene area = {.stage = "F100", .room = 1, .layer = 0};
    memset(&motion, 0, sizeof motion);
    uint64_t h = FNV0;
    double total = 0;
    uint32_t sequence = 0;
    for (unsigned f = 0; f < FRAMES; f++) {
        uint64_t now = 100000 + f * 16;
        double t0 = now_s();
        sst_motion_begin_at(&motion, &area, 1, 2, now);
        for (unsigned i = 0; i < ACTORS; i++) {
            float here[3] = {10.0f * i, 0, 5.0f * f}; int16_t facing[3] = {0, (int16_t)(i * 99), 0};
            sst_motion_observe_at(&motion, actor_key(i), 1000 + i, actor_profile(i), here, facing);
        }
        // The owner sends every 100 ms: a full set of 256 corrections arrives about every 6th frame.
        if (f % 6 == 0) {
            sequence++;
            for (unsigned i = 0; i < ACTORS; i++) {
                SstEnemyMotion m = {.scene = area, .key = actor_key(i), .profile = actor_profile(i), .sequence = sequence,
                                    .from = 2, .presence_generation = 1, .received_ms = now};
                m.pos[0] = 10.0f * i + 3; m.pos[2] = 5.0f * f + (float)(i % 7) * 40; m.rot[1] = (int16_t)(i * 101 + f);
                m.velocity[0] = 1;
                h = fnv(h, &(bool){sst_motion_receive(&motion, &m, now)}, 1);
            }
        }
        for (unsigned i = 0; i < ACTORS; i++) {
            float pos[3], velocity[3], native[3] = {10.0f * i, 0, 5.0f * f}, out[3]; int16_t rot[3];
            if (!sst_motion_sample(&motion, actor_key(i), 1000 + i, now, pos, rot, velocity)) continue;
            SstMotionReconcile mode = sst_motion_reconcile(native, pos, out);
            h = fnv(h, pos, sizeof pos); h = fnv(h, rot, sizeof rot); h = fnv(h, out, sizeof out); h = fnv(h, &mode, sizeof mode);
        }
        total += now_s() - t0;
    }
    h = fnv(h, &motion.accepted, sizeof motion.accepted); h = fnv(h, &motion.rejected, sizeof motion.rejected);
    CHECK(motion.accepted == (unsigned)ACTORS * ((FRAMES + 5) / 6));
    *per_frame = total / FRAMES; *hash = h;
}

// ---- enemy health tracking (sst_world.c): runtime observation of 256 live actors per frame
static SstEnemies enemies;
static unsigned sent_events;
static void count_send(const SstEnemyEvent *e, void *u) { (void)e; (void)u; sent_events++; }
static void enemies_frames(double *per_frame, uint64_t *hash) {
    SstScene area = {.stage = "F100", .room = 1, .layer = 0};
    memset(&enemies, 0, sizeof enemies);
    sent_events = 0;
    sst_enemies_begin(&enemies, &area, 1);
    double total = 0;
    for (unsigned f = 0; f < FRAMES; f++) {
        double t0 = now_s();
        for (unsigned i = 0; i < ACTORS; i++)
            sst_enemies_observe_live(&enemies, actor_key(i), 1000 + i, actor_profile(i), (uint16_t)(8 - (f / 100 + i) % 4), count_send, NULL);
        total += now_s() - t0;
    }
    uint64_t h = fnv(FNV0, &sent_events, sizeof sent_events);
    h = fnv(h, enemies.actors, sizeof enemies.actors);
    *per_frame = total / FRAMES; *hash = h;
}

// ---- remote players (sst_remote.c): interpolation of 3 peers per frame
// jitter: poses arrive 0..40 ms late, sometimes two in one frame, so the cadence median sees spread periods.
static void remote_frames_at(bool jitter, double *per_frame, uint64_t *hash) {
    SstScene area = {.stage = "F100", .room = 1, .layer = 0};
    SstPlayer ps[PEERS];
    memset(ps, 0, sizeof ps);
    for (unsigned p = 0; p < PEERS; p++) {
        ps[p].active = ps[p].has_pose = true; ps[p].id = (uint16_t)(2 + p); ps[p].presence_generation = 1;
        ps[p].scene = area; snprintf(ps[p].name, sizeof ps[p].name, "peer%u", p);
        ps[p].pose.max_health = ps[p].pose.health = 24;
    }
    sst_remote_reset();
    uint64_t h = FNV0;
    double total = 0;
    for (unsigned f = 0; f < FRAMES; f++) {
        double now = 200000 + f * 16.0;
        for (unsigned p = 0; p < PEERS; p++)
            if (!jitter && f % 2 == 0) { // 30 Hz poses
                ps[p].pose.tick = 10 + f / 2; ps[p].pose_time_ms = (uint64_t)now;
                ps[p].pose.pos[0] = 3.0f * f + p; ps[p].pose.rot[1] = (int16_t)(f * 50);
            } else if (jitter && (f + p) % 7 != 3) { // newest tick whose late arrival time has passed
                uint32_t tick = (uint32_t)(f / 2);
                while (tick && (tick * 2 + (tick * 2654435761u >> 27) % 3) > f) tick--;
                if (10 + tick != ps[p].pose.tick) {
                    ps[p].pose.tick = 10 + tick; ps[p].pose_time_ms = (uint64_t)now;
                    ps[p].pose.pos[0] = 3.0f * tick + p; ps[p].pose.rot[1] = (int16_t)(tick * 100);
                }
            }
        SstRemote out[SST_MAX_PLAYERS];
        double t0 = now_s();
        int n = sst_remote_sample(&area, ps, PEERS, now, out, SST_MAX_PLAYERS);
        total += now_s() - t0;
        for (int i = 0; i < n; i++) { h = fnv(h, &out[i].pose, sizeof out[i].pose); h = fnv(h, &out[i].tick_a, 12); }
    }
    *per_frame = total / FRAMES; *hash = h;
}

static void remote_frames(double *per_frame, uint64_t *hash) { remote_frames_at(false, per_frame, hash); }
static void remote_jitter_frames(double *per_frame, uint64_t *hash) { remote_frames_at(true, per_frame, hash); }

// ---- prop playout (sst_props.c): 32 tracked keys looked up per frame
static SstPropState props;
static void prop_frames(double *per_frame, uint64_t *hash) {
    SstScene area = {.stage = "F100", .room = 1, .layer = 0};
    sst_props_reset(&props);
    sst_props_begin(&props, &area, 1);
    uint64_t h = FNV0;
    double total = 0;
    for (unsigned f = 0; f < FRAMES; f++) {
        double t0 = now_s();
        for (unsigned i = 0; i < SST_PROPS; i++) {
            SstPropKey key = {.placed_id = (uint16_t)(i + 1), .profile = SST_PROP_PROFILE, .params = i, .room = 1};
            SstProp out;
            bool got = sst_props_get_any(&props, &key, 300000 + f * 16, &out);
            h = fnv(h, &got, 1);
        }
        total += now_s() - t0;
    }
    *per_frame = total / FRAMES; *hash = h;
}

// ---- notices (sst_notice.c): one observation per frame, roster churn every 100 frames
static SstNoticeState notices;
static void notice_frames(double *per_frame, uint64_t *hash) {
    sst_notice_init(&notices);
    SstNoticeSample in = {.status = SST_ONLINE, .generation = 1, .roster_valid = true, .in_game = true, .drawable = true};
    uint64_t h = FNV0;
    double total = 0;
    for (unsigned f = 0; f < FRAMES; f++) {
        in.peer_count = PEERS - (f / 100) % 2;
        for (int p = 0; p < in.peer_count; p++) { in.peers[p].id = (uint16_t)(2 + p); snprintf(in.peers[p].name, SST_STR, "peer%d", p); }
        double t0 = now_s();
        sst_notice_observe(&notices, &in, 400000 + f * 16);
        SstNotice shown[SST_NOTICE_MAX];
        int n = sst_notice_visible(&notices, 400000 + f * 16, shown, SST_NOTICE_MAX);
        total += now_s() - t0;
        h = fnv(h, &n, sizeof n);
        for (int i = 0; i < n; i++) h = fnv(h, shown[i].text, strlen(shown[i].text));
    }
    *per_frame = total / FRAMES; *hash = h;
}

// ---- network lock (sst_net.c): what the game thread waits for while the network thread holds mu
static int udp_pair(int *rx) {
    int a = socket(AF_INET, SOCK_DGRAM, 0), b = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len = sizeof addr;
    if (a < 0 || b < 0 || bind(b, (void *)&addr, sizeof addr) || getsockname(b, (void *)&addr, &len) ||
        connect(a, (void *)&addr, sizeof addr)) return -1;
    int big = 1 << 22; setsockopt(b, SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
    *rx = b;
    return a;
}
static void drain(int fd) { uint8_t b[512]; while (recv(fd, b, sizeof b, MSG_DONTWAIT) > 0) {} }
static Buf motion_body(unsigned i, uint32_t sequence) {
    Buf b = {0}; putstr(&b, "F100"); put8(&b, 1); put8(&b, 0);
    uint64_t key = actor_key(i);
    put32(&b, (uint32_t)key); put32(&b, (uint32_t)(key >> 32)); put32(&b, sequence); put16(&b, actor_profile(i));
    for (int k = 0; k < 3; k++) putf(&b, 10.0f * i + k);
    for (int k = 0; k < 3; k++) put16(&b, (uint16_t)(i * 7 + k));
    for (int k = 0; k < 3; k++) putf(&b, 0.5f);
    return b;
}
// A stand-in game thread that takes mu back to back while the network thread works: the longest
// time it waited for the lock is what a real game frame could lose.
static atomic_bool contend_run;
static double contend_max, contend_sum;
static unsigned long contend_n;
static void *contender(void *arg) {
    (void)arg;
    while (atomic_load(&contend_run)) {
        double t = now_s();
        pthread_mutex_lock(&mu);
        double d = now_s() - t;
        pthread_mutex_unlock(&mu);
        if (d > contend_max) contend_max = d;
        contend_sum += d; contend_n++;
        for (volatile int spin = 0; spin < 200; spin++) {}
    }
    return NULL;
}
static void net_lock(double *queue_us, double *tick_us, double *tick_max_us, double *rx_us, uint64_t *hash) {
    int rx = -1, tx = udp_pair(&rx);
    CHECK(tx >= 0);
    udp_clear_live(); udp_sent = 0; udp_tx_seq = 0; motion_n = 0; presence_serial = 0;
    udp_sock = tx; udp_offered = udp_active = true; udp_scene = 1; udp_probe_at = udp_ack_at = 0;
    uint64_t h = FNV0;
    const unsigned rounds = 60;
    contend_max = contend_sum = 0; contend_n = 0;
    double queue = 0, tick = 0, tick_max = 0, recv_total = 0;
    for (unsigned r = 0; r < rounds; r++) {
        uint64_t now = sst_now_ms(); // queue_live stamps entries with the real clock
        // Game thread (owner): one motion sample per live actor every 100 ms, each under mu.
        double t0 = now_s();
        for (unsigned i = 0; i < ACTORS; i++) {
            Buf b = motion_body(i, r + 1);
            pthread_mutex_lock(&mu); queue_live(T_MOTION, &b, actor_key(i)); pthread_mutex_unlock(&mu);
        }
        { Buf b = {.n = 30}; pthread_mutex_lock(&mu); queue_live(T_POSE, &b, 0); pthread_mutex_unlock(&mu); }
        queue += now_s() - t0;
        h = fnv(h, &udp_out_n, sizeof udp_out_n);
        // Network thread: udp_tick polls every ~10 ms at the top datagram rate (24 kB/s: 240 bytes per poll),
        // except that every 4th round starts with a full 6 kB credit (after a quiet spell): the worst burst.
        pthread_t waiter;
        atomic_store(&contend_run, true);
        pthread_create(&waiter, NULL, contender, NULL);
        for (unsigned poll = 0; poll < 8; poll++) {
            udp_probe_at = udp_ack_at = now;
            udp_pose_at = udp_motion_spill_at = now; // no clock-dependent TCP fallbacks: a deterministic hash
            udp_budget = (SstUdpBudget){.at = now, .credit = poll == 0 && r % 4 == 3 ? 6000 : 240, .rate = 24000};
            double t1 = now_s();
            udp_tick(now);
            double d = now_s() - t1;
            tick += d; if (d > tick_max) tick_max = d;
            now = sst_now_ms();
        }
        atomic_store(&contend_run, false);
        pthread_join(waiter, NULL);
        h = fnv(h, &udp_out_n, sizeof udp_out_n); h = fnv(h, &udp_cursor, sizeof udp_cursor);
        drain(rx);
        // Network thread receive: the peers' 256 MOTION frames dispatched under mu (TCP or UDP path).
        pthread_mutex_lock(&mu);
        memset(players, 0, sizeof players);
        SstPlayer *peer = player(2, true); peer->scene = (SstScene){.stage = "F100", .room = 1};
        pthread_mutex_unlock(&mu);
        double t2 = now_s();
        for (unsigned i = 0; i < ACTORS; i++) {
            Buf b = {0}; put16(&b, 2);
            Buf m = motion_body(i, r + 1);
            memcpy(b.b + b.n, m.b, m.n); b.n += m.n;
            pthread_mutex_lock(&mu); on_frame_locked(T_MOTION, b.b, b.n); pthread_mutex_unlock(&mu);
        }
        recv_total += now_s() - t2;
        pthread_mutex_lock(&mu);
        h = fnv(h, &motion_n, sizeof motion_n);
        for (int i = 0; i < motion_n; i++) { h = fnv(h, &in_motion[i].key, 8); h = fnv(h, in_motion[i].pos, 12); h = fnv(h, &in_motion[i].sequence, 4); }
        if (r % 3 == 2) motion_n = 0; // the game drains about every third burst (sst_net_poll_motion)
        pthread_mutex_unlock(&mu);
    }
    h = fnv(h, &udp_sent, sizeof udp_sent);
    udp_clear_live(); udp_active = udp_offered = false; udp_sock = SST_INVALID_SOCKET;
    close(tx); close(rx);
    *queue_us = queue / rounds * 1e6; *tick_us = tick / (rounds * 8) * 1e6; *tick_max_us = tick_max * 1e6;
    *rx_us = recv_total / rounds * 1e6; *hash = h;
    printf("frame_bench:   (run) game-thread wait for mu during udp_tick: worst %.2f us, mean %.3f us over %lu takes\n",
           contend_max * 1e6, contend_n ? contend_sum / contend_n * 1e6 : 0, contend_n);
}

#ifdef SST_FRAME_BENCH_EQUIVALENCE // needs the hint tables (not in older sources, for A/B timing builds)
// ---- equivalence: the lookup hints must never change a result. The reference twin runs every
// operation with its hint table wiped first, which forces the original first-match scans.
static uint32_t seed = 0x1234567u;
static uint32_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static SstMotionState mot_a, mot_b;
static SstEnemies en_a, en_b;
static void equivalence(void) {
    SstScene areas[2] = {{.stage = "F100", .room = 1}, {.stage = "D200", .room = 3}};
    unsigned motion_same = 0, motion_ops = 0, enemy_same = 0, enemy_ops = 0, motion_accepted = 0, motion_sampled = 0;
    memset(&mot_a, 0, sizeof mot_a); memset(&mot_b, 0, sizeof mot_b);
    for (unsigned step = 0; step < 40000; step++) {
        uint64_t now = 50000 + step;
        unsigned op = rnd() % 100, i = rnd() % 300; // 300 keys for 256 tracks: tables fill up
        uint64_t key = actor_key(i);
        uint32_t instance = 1000 + i + (rnd() % 400 == 0); // occasional respawn
        bool ra = false, rb = false;
        float pa[3] = {0}, pb[3] = {0}, va[3] = {0}, vb[3] = {0}; int16_t qa[3] = {0}, qb[3] = {0};
        memset(mot_b.hint, 0, sizeof mot_b.hint);
        if (op < 2 && rnd() % 8 == 0) {
            const SstScene *area = &areas[rnd() % 2];
            uint16_t owner = (uint16_t)(2 + rnd() % 2);
            sst_motion_begin_at(&mot_a, area, 1, owner, now); sst_motion_begin_at(&mot_b, area, 1, owner, now);
        } else if (op < 45) {
            float here[3] = {(float)(rnd() % 1000), 0, 0}; int16_t facing[3] = {0, (int16_t)rnd(), 0};
            sst_motion_observe_at(&mot_a, key, instance, actor_profile(i), here, facing);
            sst_motion_observe_at(&mot_b, key, instance, actor_profile(i), here, facing);
        } else if (op < 75) {
            SstEnemyMotion m = {.scene = mot_a.scene, .key = key, .profile = (uint16_t)(rnd() % 20 ? actor_profile(i) : 0x156),
                                .sequence = step + rnd() % 3, .from = (uint16_t)(rnd() % 4 ? mot_a.owner : 2 + rnd() % 2),
                                .presence_generation = 1 + (rnd() % 16 == 0), .received_ms = now - rnd() % 520};
            if (m.profile != actor_profile(i)) m.key = (m.key & ~0xffff0000ull) | (uint64_t)m.profile << 16;
            m.pos[0] = (float)(rnd() % 2000); m.rot[1] = (int16_t)rnd(); m.velocity[2] = 1;
            ra = sst_motion_receive(&mot_a, &m, now); rb = sst_motion_receive(&mot_b, &m, now);
            motion_accepted += ra;
        } else {
            ra = sst_motion_sample(&mot_a, key, instance, now, pa, qa, va);
            rb = sst_motion_sample(&mot_b, key, instance, now, pb, qb, vb);
            motion_sampled += ra;
        }
        motion_ops++;
        if (ra == rb && !memcmp(pa, pb, sizeof pa) && !memcmp(qa, qb, sizeof qa) && !memcmp(va, vb, sizeof va) &&
            !memcmp(mot_a.actors, mot_b.actors, sizeof mot_a.actors) && mot_a.accepted == mot_b.accepted &&
            mot_a.rejected == mot_b.rejected) motion_same++;
    }
    static unsigned sent_a, sent_b;
    memset(&en_a, 0, sizeof en_a); memset(&en_b, 0, sizeof en_b);
    sst_enemies_begin(&en_a, &areas[0], 1); sst_enemies_begin(&en_b, &areas[0], 1);
    for (unsigned step = 0; step < 40000; step++) {
        unsigned op = rnd() % 100, i = rnd() % 300;
        memset(en_b.hint, 0, sizeof en_b.hint);
        if (op < 2) { sst_enemies_begin(&en_a, &areas[step % 3 == 0], 1 + step % 2); sst_enemies_begin(&en_b, &areas[step % 3 == 0], 1 + step % 2); }
        else if (op < 4) { // the engine frees a deleted actor's record in place
            unsigned slot = rnd() % SST_ENEMIES;
            memset(&en_a.actors[slot], 0, sizeof en_a.actors[slot]); memset(&en_b.actors[slot], 0, sizeof en_b.actors[slot]);
        } else {
            uint32_t instance = 1000 + i + (rnd() % 50 == 0);
            uint16_t hp = (uint16_t)(rnd() % 5);
            unsigned before_a = sent_events;
            if (op < 50) sst_enemies_observe_live(&en_a, actor_key(i), instance, actor_profile(i), hp, count_send, NULL);
            else sst_enemies_observe(&en_a, actor_key(i), instance, actor_profile(i), hp, count_send, NULL);
            sent_a += sent_events - before_a;
            unsigned before_b = sent_events;
            if (op < 50) sst_enemies_observe_live(&en_b, actor_key(i), instance, actor_profile(i), hp, count_send, NULL);
            else sst_enemies_observe(&en_b, actor_key(i), instance, actor_profile(i), hp, count_send, NULL);
            sent_b += sent_events - before_b;
        }
        enemy_ops++;
        if (sent_a == sent_b && en_a.sequence == en_b.sequence && !memcmp(en_a.actors, en_b.actors, sizeof en_a.actors)) enemy_same++;
    }
    CHECK(motion_same == motion_ops && enemy_same == enemy_ops);
    // The twins really accepted and sampled tracks and sent events, not only rejections.
    printf("frame_bench: equivalence exercised %u accepted samples, %u sampled tracks, %u health events\n", motion_accepted, motion_sampled, sent_a);
    CHECK(motion_accepted > 100 && motion_sampled > 100 && sent_a > 100);
    // queue_live: same queue contents with and without hints, through sends, expiry and scene resets.
    static Live with_hints[SST_ENEMIES + 1];
    unsigned live_same = 0, live_ops = 0;
    udp_clear_live(); udp_active = true; udp_scene = 1;
    static Live ref_out[SST_ENEMIES + 1]; unsigned ref_n = 0;
    memset(ref_out, 0, sizeof ref_out);
    for (unsigned step = 0; step < 20000; step++) {
        unsigned op = rnd() % 100, i = rnd() % 300;
        Buf b = motion_body(i % 256, step);
        uint8_t type = op < 3 ? T_POSE : T_MOTION;
        uint64_t key = type == T_POSE ? 0 : actor_key(i);
        if (op >= 95) { // the network thread sends or expires one entry
            unsigned slot = rnd() % (SST_ENEMIES + 1);
            if (udp_out[slot].type) { udp_out[slot].type = 0; udp_out_n--; }
            if (ref_out[slot].type) { ref_out[slot].type = 0; ref_n--; }
        } else if (op == 94) { udp_clear_live(); memset(ref_out, 0, sizeof ref_out); ref_n = 0; }
        else {
            static uint16_t hints[UDP_HINTS];
            queue_live(type, &b, key);
            memcpy(with_hints, udp_out, sizeof udp_out); unsigned n = udp_out_n; memcpy(hints, udp_hint, sizeof hints);
            // Reference: the same call on the previous reference queue with no hints.
            memcpy(udp_out, ref_out, sizeof udp_out); udp_out_n = ref_n; memset(udp_hint, 0, sizeof udp_hint);
            queue_live(type, &b, key);
            memcpy(ref_out, udp_out, sizeof udp_out); ref_n = udp_out_n;
            memcpy(udp_out, with_hints, sizeof udp_out); udp_out_n = n; memcpy(udp_hint, hints, sizeof hints);
        }
        live_ops++;
        for (unsigned k = 0; k < SST_ENEMIES + 1; k++) { with_hints[k].updated = 0; ref_out[k].updated = 0; udp_out[k].updated = 0; }
        if (udp_out_n == ref_n && !memcmp(udp_out, ref_out, sizeof udp_out)) live_same++;
    }
    udp_clear_live(); udp_active = false; udp_scene = 0;
    CHECK(live_same == live_ops);
    printf("frame_bench: hinted lookups equal the full scans: motion %u/%u, enemy health %u/%u, udp queue %u/%u operations\n",
           motion_same, motion_ops, enemy_same, enemy_ops, live_same, live_ops);
}

// ---- prop roster (sst_props_roster): skipping unused peer slots must leave every state byte and
// result as the original, which re-zeroed every non-kept slot's watermarks over all 32 tracks.
static bool roster_tombstone(const SstPropTrack *t) { return t->has_target && t->target.phase == SST_PROP_BREAK; }
static bool roster_reference(SstPropState *s, const SstPropPresence *live, size_t count) {
    if (!s || !s->initialized || count > SST_MAX_PLAYERS || (count && !live)) return false;
    for (size_t i = 0; i < count; i++) {
        if (!live[i].id) return false;
        for (size_t j = 0; j < i; j++) if (live[i].id == live[j].id) return false;
    }
    bool keep[SST_MAX_PLAYERS] = {0}, mapped[SST_MAX_PLAYERS] = {0};
    for (size_t i = 0; i < count; i++) for (unsigned slot = 0; slot < SST_MAX_PLAYERS; slot++) {
        SstPropPeer *peer = &s->peers[slot];
        if (peer->used && peer->active && peer->id == live[i].id && peer->generation == live[i].generation) {
            keep[slot] = true; mapped[i] = true; break;
        }
    }
    for (unsigned slot = 0; slot < SST_MAX_PLAYERS; slot++) {
        if (keep[slot]) continue;
        SstPropPeer old = s->peers[slot];
        for (unsigned prop = 0; prop < SST_PROPS; prop++) {
            SstPropTrack *track = &s->props[prop];
            track->senders[slot] = (SstPropSequence){0};
            if (old.used && track->has_target && track->target.from == old.id &&
                track->owner_generation == old.generation && !roster_tombstone(track)) track->has_target = false;
        }
        s->peers[slot] = (SstPropPeer){0};
    }
    for (size_t i = 0; i < count; i++) {
        if (mapped[i]) continue;
        for (unsigned slot = 0; slot < SST_MAX_PLAYERS; slot++) if (!s->peers[slot].used) {
            s->peers[slot] = (SstPropPeer){.used = true, .active = true, .id = live[i].id, .generation = live[i].generation};
            break;
        }
    }
    for (unsigned prop = 0; prop < SST_PROPS; prop++) {
        SstPropTrack *track = &s->props[prop];
        if (!track->used || track->has_target) continue;
        bool evidence = false;
        for (unsigned slot = 0; slot < SST_MAX_PLAYERS; slot++) if (track->senders[slot].seen) { evidence = true; break; }
        if (!evidence) memset(track, 0, sizeof *track);
    }
    s->roster_bound = true;
    return true;
}
static SstPropState roster_a, roster_b;
static void roster_equivalence(void) {
    SstScene areas[2] = {{.stage = "F100", .room = 1}, {.stage = "D200", .room = 3}};
    unsigned same = 0, ops = 0, rosters = 0, accepted = 0, retired = 0;
    sst_props_reset(&roster_a); sst_props_reset(&roster_b);
    uint32_t sequence = 0;
    for (unsigned step = 0; step < 60000; step++) {
        uint64_t now = 70000 + step;
        unsigned op = rnd() % 100;
        if (op < 1) { // area or load change (unbinds the roster: senders allocate slots again)
            SstScene *a = &areas[rnd() % 2]; uint32_t g = 1 + rnd() % 3;
            sst_props_begin(&roster_a, a, g); sst_props_begin(&roster_b, a, g);
        } else if (op < 15) { // a roster refresh: 0..6 of ids 1..10, mostly stable generations
            SstPropPresence live[SST_MAX_PLAYERS]; size_t n = rnd() % 7;
            for (size_t i = 0; i < n; i++) live[i] = (SstPropPresence){(uint16_t)(1 + (i * 3 + rnd() % 3) % 10), 1 + (rnd() % 8 == 0)};
            if (rnd() % 20 == 0 && n) live[0].id = 0; // invalid rosters must agree too
            unsigned before = 0; for (unsigned k = 0; k < SST_MAX_PLAYERS; k++) before += roster_a.peers[k].used;
            bool ra = sst_props_roster(&roster_a, live, n), rb = roster_reference(&roster_b, live, n);
            unsigned after = 0; for (unsigned k = 0; k < SST_MAX_PLAYERS; k++) after += roster_a.peers[k].used;
            if (ra != rb) { ops++; continue; }
            rosters++; if (after < before) retired++;
        } else if (op < 18) {
            uint16_t id = (uint16_t)(1 + rnd() % 10); uint32_t g = 1 + rnd() % 2;
            sst_props_forget(&roster_a, id, g); sst_props_forget(&roster_b, id, g);
        } else { // a peer's prop stream: CARRY/PLACE, now and then BREAK
            SstScene *a = &areas[rnd() % 2]; bool big = rnd() % 4 == 0; unsigned k = rnd() % 40;
            SstPropKey key = {.placed_id = (uint16_t)(1 + k), .profile = big ? SST_PROP_BIG_PROFILE : SST_PROP_PROFILE, .params = big ? 0 : k, .room = a->room};
            unsigned ph = rnd() % 20;
            SstProp p = {.scene = *a, .key = key, .sequence = ++sequence - (rnd() % 8 == 0 ? 3 : 0), .pose_tick = step,
                         .phase = ph == 0 ? SST_PROP_BREAK : ph < 10 ? SST_PROP_CARRY : SST_PROP_PLACE, .received_ms = now};
            p.origin[0] = (float)k * 50; p.pos[0] = p.origin[0] + 20; p.pos[1] = 40; p.matrix[0] = p.matrix[5] = p.matrix[10] = 1;
            p.matrix[3] = p.pos[0]; p.matrix[7] = p.pos[1];
            uint16_t from = (uint16_t)(1 + rnd() % 10); uint32_t g = 1 + (rnd() % 8 == 0);
            bool ua = sst_props_update(&roster_a, from, g, &p, now), ub = sst_props_update(&roster_b, from, g, &p, now);
            accepted += ua;
            if (ua != ub) { ops++; continue; }
        }
        ops++;
        if (!memcmp(&roster_a, &roster_b, sizeof roster_a)) same++;
    }
    CHECK(same == ops && rosters > 5000 && retired > 500 && accepted > 1000);
    printf("frame_bench: prop roster skip equals the full re-zero: %u/%u operations (%u rosters, %u retiring, %u accepted)\n",
           same, ops, rosters, retired, accepted);
}

// ---- pending MOTION/ANIM coalescing (on_frame_locked): the index must pick the slot and make the
// accept decision of the original first-match scan. The reference is that scan run on a snapshot.
static SstEnemyMotion motion_snap[512];
static SstEnemyAnim anim_snap[512];
static bool pending_newer(uint32_t gen, uint32_t old_gen, uint32_t seq, uint32_t old_seq) {
    return gen == old_gen ? (int32_t)(seq - old_seq) > 0 : (int32_t)(gen - old_gen) > 0;
}
static void pending_equivalence(void) {
    static const SstScene areas[3] = {{.stage = "F100", .room = 1}, {.stage = "F100", .room = 2}, {.stage = "D100", .room = 2}};
    memset(players, 0, sizeof players);
    players[0] = (SstPlayer){.active = true, .id = 2, .presence_generation = 1};
    players[1] = (SstPlayer){.active = true, .id = 3, .presence_generation = 1};
    motion_n = anim_n = 0;
    unsigned ops = 0, same = 0, accepted = 0, replaced = 0, refused = 0, full = 0, drains = 0;
    for (unsigned step = 0; step < 60000; step++) {
        unsigned op = rnd() % 1000;
        if (op < 2) { motion_n = 0; drains++; continue; } // the game drained the queue
        if (op < 4) { anim_n = 0; drains++; continue; }
        if (op < 10) { players[rnd() % 2].presence_generation++; continue; } // a peer rejoined
        bool anim = op >= 600;
        unsigned i = rnd() % 300;
        uint16_t from = (uint16_t)(rnd() % 50 ? 2 + rnd() % 2 : 9); // 9: not a known player
        const SstScene *area = &areas[rnd() % 3];
        uint32_t seq = rnd() % 64;
        SstPlayer *source = player(from, false);
        uint32_t gen = source ? source->presence_generation : 0;
        uint64_t key = actor_key(i);
        int n0 = anim ? anim_n : motion_n, slot = n0;
        if (anim) memcpy(anim_snap, in_anim, (size_t)n0 * sizeof *in_anim);
        else memcpy(motion_snap, in_motion, (size_t)n0 * sizeof *in_motion);
        for (int k = 0; k < n0; k++) {
            const SstScene *sc = anim ? &anim_snap[k].scene : &motion_snap[k].scene;
            uint16_t f = anim ? anim_snap[k].from : motion_snap[k].from;
            uint64_t ky = anim ? anim_snap[k].key : motion_snap[k].key;
            if (f == from && ky == key && sst_world_same_area(sc, area)) { slot = k; break; }
        }
        bool accept = slot < 512 && (slot == n0 || (anim ?
            pending_newer(gen, anim_snap[slot].presence_generation, seq, anim_snap[slot].sequence) :
            pending_newer(gen, motion_snap[slot].presence_generation, seq, motion_snap[slot].sequence)));
        Buf b = {0}; put16(&b, from);
        if (anim) {
            SstEnemyAnim a = {.scene = *area, .key = key, .sequence = seq, .profile = actor_profile(i), .state = 0x51,
                              .clip = 0x1000, .state_serial = 1, .clip_serial = 2, .frame = (float)(rnd() % 60), .length = 60, .speed = 30};
            b.n += sst_anim_encode(&a, b.b + b.n, sizeof b.b - b.n);
            on_frame_locked(T_ANIM, b.b, b.n);
        } else {
            putstr(&b, area->stage); put8(&b, area->room); put8(&b, area->layer);
            put32(&b, (uint32_t)key); put32(&b, (uint32_t)(key >> 32)); put32(&b, seq); put16(&b, actor_profile(i));
            for (int k = 0; k < 3; k++) putf(&b, (float)(rnd() % 1000));
            for (int k = 0; k < 3; k++) put16(&b, (uint16_t)rnd());
            for (int k = 0; k < 3; k++) putf(&b, 0.5f);
            on_frame_locked(T_MOTION, b.b, b.n);
        }
        int n1 = anim ? anim_n : motion_n;
        bool ok = n1 == n0 + (accept && slot == n0);
        for (int k = 0; k < n0 && ok; k++)
            if (!(accept && k == slot))
                ok = anim ? !memcmp(&in_anim[k], &anim_snap[k], sizeof *in_anim) : !memcmp(&in_motion[k], &motion_snap[k], sizeof *in_motion);
        if (ok && accept) {
            const SstScene *sc = anim ? &in_anim[slot].scene : &in_motion[slot].scene;
            ok = (anim ? in_anim[slot].sequence == seq && in_anim[slot].from == from && in_anim[slot].key == key &&
                         in_anim[slot].presence_generation == gen
                       : in_motion[slot].sequence == seq && in_motion[slot].from == from && in_motion[slot].key == key &&
                         in_motion[slot].presence_generation == gen) && sst_world_same_area(sc, area);
        }
        ops++; same += ok;
        accepted += accept && slot == n0; replaced += accept && slot < n0; refused += !accept && slot < 512; full += slot == 512;
    }
    motion_n = anim_n = 0;
    memset(players, 0, sizeof players);
    CHECK(same == ops);
    CHECK(accepted > 1000 && replaced > 1000 && refused > 1000 && full > 100 && drains > 50);
    printf("frame_bench: pending MOTION/ANIM index equals the scan: %u/%u frames (%u new, %u replaced, %u stale, %u queue full)\n",
           same, ops, accepted, replaced, refused, full);
}

#ifdef SST_ANIM_HINTS
// ---- enemy animation hints: the hinted twin must match a twin whose hint table is wiped before
// every operation (the original first-match scans) in every output, track and counter.
static SstAnimSender atx_a, atx_b;
static SstAnimState arx_a, arx_b;
static void anim_equivalence(void) {
    SstScene areas[2] = {{.stage = "F100", .room = 1}, {.stage = "D200", .room = 3}};
    memset(&atx_a, 0, sizeof atx_a); memset(&atx_b, 0, sizeof atx_b);
    memset(&arx_a, 0, sizeof arx_a); memset(&arx_b, 0, sizeof arx_b);
    unsigned ops = 0, same = 0, sent = 0, accepted = 0, steered = 0, frames = 0, rates = 0, unapplied = 0;
    static SstEnemyAnim pending[64]; unsigned pending_n = 0;
    for (unsigned step = 0; step < 160000; step++) {
        uint64_t now = 60000 + step / 8;
        unsigned op = rnd() % 100, i = rnd() % 3 ? rnd() % 24 : rnd() % 300; // a busy few, and 300 keys for 256 tracks
        uint64_t key = actor_key(i);
        uint32_t instance = 1000 + i + (rnd() % 300 == 0); // occasional respawn
        uint16_t profile = rnd() % 40 ? actor_profile(i) : 0x156;
        // Mostly the actor's own clip and state, sometimes another (a clip change or local AI).
        SstAnimNative n = {.state = 0x5000 + (rnd() % 16 ? i % 3 : rnd() % 3), .clip = 0x1000 + (rnd() % 16 ? i % 3 : rnd() % 3) * 0x40,
                           .mode = (uint8_t)(i % 5 == 0),
                           .length = 40, .rate = 1.0f + (float)(rnd() % 3) * 0.25f};
        n.frame = (float)(rnd() % 40);
        bool ra = false, rb = false; SstEnemyAnim ma = {0}, mb = {0}; SstAnimCommand ca = {0}, cb = {0};
        float fa = 0, fb = 0;
        memset(atx_b.hint, 0, sizeof atx_b.hint); memset(arx_b.hint, 0, sizeof arx_b.hint);
        if (op < 2 && rnd() % 100 == 0) { // an area change (or an owner handoff) every second or so
            const SstScene *area = &areas[rnd() % 2]; uint32_t load = 1 + rnd() % 2; uint16_t owner = (uint16_t)(2 + rnd() % 2);
            sst_anim_sender_begin(&atx_a, area, load); sst_anim_sender_begin(&atx_b, area, load);
            sst_anim_begin_at(&arx_a, area, load, owner, now); sst_anim_begin_at(&arx_b, area, load, owner, now);
        } else if (op < 3 && rnd() % 50 == 0) { // a menu pause, or rate mirroring switched off
            if (rnd() % 2) { sst_anim_sender_pause(&atx_a); sst_anim_sender_pause(&atx_b); }
            else { sst_anim_rate_forget(&arx_a); sst_anim_rate_forget(&arx_b); }
        } else if (op < 25) {
            if (rnd() % 64) { n.clip = 0x1000 + (i % 3) * 0x40; n.state = 0x5000 + i % 3; } // owners change clips rarely
            ra = sst_anim_sender_observe(&atx_a, key, instance, profile, &n, now, &ma);
            rb = sst_anim_sender_observe(&atx_b, key, instance, profile, &n, now, &mb);
            if (ra) {
                SstEnemyAnim m = ma;
                sent++;
                m.from = (uint16_t)(rnd() % 8 ? arx_a.owner : 2 + rnd() % 3); m.presence_generation = 1 + (rnd() % 30 == 0);
                m.received_ms = now - rnd() % 400; m.scene = rnd() % 10 ? arx_a.scene : areas[rnd() % 2];
                if (pending_n < 64) pending[pending_n++] = m;
                else pending[rnd() % 64] = m;
            }
        } else if (op < 45) {
            sst_anim_observe(&arx_a, key, instance, profile); sst_anim_observe(&arx_b, key, instance, profile);
        } else if (op < 65) {
            if (pending_n) {
                SstEnemyAnim m = pending[rnd() % pending_n];
                if (rnd() % 4 == 0) { unsigned k = rnd() % pending_n; pending_n--; pending[k] = pending[pending_n]; }
                ra = sst_anim_receive(&arx_a, &m, now); rb = sst_anim_receive(&arx_b, &m, now);
                accepted += ra;
            }
        } else {
            ca = sst_anim_steer(&arx_a, key, instance, &n, now); cb = sst_anim_steer(&arx_b, key, instance, &n, now);
            steered += ca.action != SST_ANIM_NONE;
            float native_rate = (rnd() % 4) ? n.rate : 1.5f;
            bool wa = sst_anim_rate_to_write(&arx_a, key, instance, &ca, &n, native_rate, now, &fa);
            bool wb = sst_anim_rate_to_write(&arx_b, key, instance, &cb, &n, native_rate, now, &fb);
            rates += wa; ra = wa; rb = wb;
            if (wa && rnd() % 2) { sst_anim_rate_unapply(&arx_a, key, instance, now); sst_anim_rate_unapply(&arx_b, key, instance, now); unapplied++; }
            else if (rnd() % 16 == 0) { sst_anim_rate_unapply(&arx_a, key, instance, now); sst_anim_rate_unapply(&arx_b, key, instance, now); }
            float ga = 0, gb = 0;
            bool xa = sst_anim_frame_to_write(&ca, &n, &ga), xb = sst_anim_frame_to_write(&cb, &n, &gb);
            frames += xa;
            if (xa != xb || memcmp(&ga, &gb, sizeof ga)) rb = !ra;
        }
        ops++;
        if (ra == rb && !memcmp(&ma, &mb, sizeof ma) && !memcmp(&ca, &cb, sizeof ca) && !memcmp(&fa, &fb, sizeof fa) &&
            !memcmp(atx_a.actors, atx_b.actors, sizeof atx_a.actors) && !memcmp(arx_a.actors, arx_b.actors, sizeof arx_a.actors) &&
            !memcmp(&arx_a, &arx_b, offsetof(SstAnimState, actors))) same++;
    }
    CHECK(same == ops);
    CHECK(sent > 1000 && accepted > 1000 && steered > 1000 && frames > 100 && rates > 30 && unapplied > 5);
    printf("frame_bench: enemy anim hints equal the full scans: %u/%u operations (%u sent, %u accepted, %u steered, %u frame and %u rate writes)\n",
           same, ops, sent, accepted, steered, frames, rates);
}
#endif
#endif

// ---- 4-player busy room: the per-frame / per-tick paths added for the Multiplayer tab, notices,
// save binding, quest holds, event hide, enemy animation sync and big-object streams, all at once.
// Render frames at 60 Hz; the world tick (anim, flags, save bind) runs on every second frame.
// Each component reports its own cost and output hash, so a change that alters any result shows.
// Half the actors are Bokoblins (0x17e), the profile with a confirmed native layout row.
static uint16_t busy_profile(unsigned i) { return i % 2 ? 0x17e : actor_profile(i); }
static uint64_t busy_key(unsigned i) { return (uint64_t)busy_profile(i) << 16 | (uint64_t)(i + 1) << 32 | (i & 0xff); }
static SstAnimSender busy_tx;
static SstAnimState busy_rx;
static SstAnimNative busy_native(unsigned i, unsigned tick, bool follower) {
    unsigned phase = (tick + i * 13) / 90; // each actor changes state/clip about every 3 s
    SstAnimNative n = {.state = 0x5000 + (phase % 3) * 0x10, .clip = 0x1000 + ((i + phase) % 5) * 0x40,
                       .mode = (uint8_t)(i % 4 == 3 ? 1 : 0), .length = 40.0f + (float)(i % 20), .rate = 1.0f};
    float f = (float)((tick + i * 7) % 90) * (follower ? 1.0f + (float)(i % 7) * 0.01f : 1.0f) + (follower ? (float)(i % 5) * 0.8f : 0);
    n.frame = n.mode & 1 ? (f < n.length - 1 ? f : n.length - 1) : fmodf(f, n.length);
    if (follower && i % 11 == 5 && phase % 2) n.clip += 0x40; // local AI plays another clip
    return n;
}
static void anim_owner_ticks(double *per_tick, uint64_t *hash) {
    SstScene area = {.stage = "F100", .room = 1, .layer = 0};
    memset(&busy_tx, 0, sizeof busy_tx);
    uint64_t h = FNV0; double total = 0; unsigned sent = 0;
    for (unsigned t = 0; t < FRAMES / 2; t++) {
        uint64_t now = 500000 + t * 33;
        double t0 = now_s();
        sst_anim_sender_begin(&busy_tx, &area, 1);
        for (unsigned i = 0; i < ACTORS; i++) {
            SstAnimNative n = busy_native(i, t, false); SstEnemyAnim m;
            h = fnv(h, &(bool){sst_anim_layout(busy_profile(i)) != NULL}, 1); // the bridge's per-actor gate
            if (sst_anim_sender_observe(&busy_tx, busy_key(i), 1000 + i, busy_profile(i), &n, now, &m)) {
                sent++; h = fnv(h, &m.sequence, 4); h = fnv(h, &m.frame, 4); h = fnv(h, &m.speed, 4); h = fnv(h, &m.state_serial, 2);
            }
        }
        total += now_s() - t0;
    }
    h = fnv(h, &sent, sizeof sent);
    CHECK(sent > ACTORS * 4);
    *per_tick = total / (FRAMES / 2); *hash = h;
}
static void anim_follower_ticks(double *per_tick, uint64_t *hash) {
    SstScene area = {.stage = "F100", .room = 1, .layer = 0};
    memset(&busy_tx, 0, sizeof busy_tx);
    memset(&busy_rx, 0, sizeof busy_rx);
    busy_rx.policy = SST_ANIM_POLICY_FRAMES; busy_rx.latency_ms = 20;
    static SstEnemyAnim inbox[ACTORS]; unsigned inbox_n = 0;
    uint64_t h = FNV0; double total = 0; unsigned writes = 0, rates = 0;
    for (unsigned t = 0; t < FRAMES / 2; t++) {
        uint64_t now = 500000 + t * 33;
        // The owner (peer 2) generates last tick's packets; they arrive this tick.
        unsigned n_in = inbox_n; inbox_n = 0;
        static SstEnemyAnim arrived[ACTORS]; memcpy(arrived, inbox, n_in * sizeof *inbox);
        sst_anim_sender_begin(&busy_tx, &area, 1);
        for (unsigned i = 0; i < ACTORS; i++) {
            SstAnimNative n = busy_native(i, t, false); SstEnemyAnim m;
            if (sst_anim_sender_observe(&busy_tx, busy_key(i), 1000 + i, busy_profile(i), &n, now, &m)) {
                m.from = 2; m.presence_generation = 1; m.received_ms = now + 33; inbox[inbox_n++] = m;
            }
        }
        double t0 = now_s();
        sst_anim_begin_at(&busy_rx, &area, 1, 2, now);
        for (unsigned k = 0; k < n_in; k++) h = fnv(h, &(bool){sst_anim_receive(&busy_rx, &arrived[k], now)}, 1);
        for (unsigned i = 0; i < ACTORS; i++) {
            h = fnv(h, &(bool){sst_anim_layout(busy_profile(i)) != NULL}, 1);
            sst_anim_observe(&busy_rx, busy_key(i), 1000 + i, busy_profile(i));
            SstAnimNative n = busy_native(i, t, true);
            SstAnimCommand c = sst_anim_steer(&busy_rx, busy_key(i), 1000 + i, &n, now);
            float rate, f;
            if (sst_anim_rate_to_write(&busy_rx, busy_key(i), 1000 + i, &c, &n, 1.0f + (float)(i % 3) * 0.2f, now, &rate)) {
                rates++; h = fnv(h, &rate, 4);
                if (i % 2) sst_anim_rate_unapply(&busy_rx, busy_key(i), 1000 + i, now); // a skipped write
            }
            if (sst_anim_frame_to_write(&c, &n, &f)) { writes++; h = fnv(h, &f, 4); }
            h = fnv(h, &c.action, sizeof c.action);
        }
        total += now_s() - t0;
    }
    h = fnv(h, &busy_rx.accepted, sizeof busy_rx.accepted); h = fnv(h, &busy_rx.rejected, sizeof busy_rx.rejected);
    h = fnv(h, &busy_rx.frame_nudges, sizeof busy_rx.frame_nudges); h = fnv(h, &busy_rx.frame_snaps, sizeof busy_rx.frame_snaps);
    h = fnv(h, &busy_rx.rate_writes, sizeof busy_rx.rate_writes); h = fnv(h, &busy_rx.rate_overrides, sizeof busy_rx.rate_overrides);
    h = fnv(h, &busy_rx.oneshot_skips, sizeof busy_rx.oneshot_skips);
    for (unsigned i = 0; i < SST_ENEMIES; i++) { // every field by name: struct padding is not state
        const SstAnimTrack *a = &busy_rx.actors[i]; const SstEnemyAnim *t = &a->target;
        bool flags[8] = {a->used, a->has_target, a->has_applied_clip, a->has_applied_state, a->has_applied_rate, a->correcting, a->has_frame_cmd};
        h = fnv(h, flags, sizeof flags); h = fnv(h, &a->key, 8); h = fnv(h, &a->instance, 4); h = fnv(h, &a->presence_generation, 4);
        h = fnv(h, &a->profile, 2); h = fnv(h, &a->state_since_ms, 8); h = fnv(h, &a->applied_clip_ms, 8); h = fnv(h, &a->applied_state_ms, 8);
        h = fnv(h, &a->applied_clip_serial, 1); h = fnv(h, &a->applied_state_serial, 1); h = fnv(h, &a->applied_clip, 4); h = fnv(h, &a->applied_state, 4);
        h = fnv(h, &a->rate_clip_serial, 1); h = fnv(h, &a->rate_clip, 4); h = fnv(h, &a->applied_rate, 4); h = fnv(h, &a->applied_rate_ms, 8);
        h = fnv(h, &a->rate_hold_until_ms, 8); h = fnv(h, &a->frame_cmd, 4); h = fnv(h, &a->frame_cmd_ms, 8);
        h = fnv(h, t->scene.stage, strnlen(t->scene.stage, sizeof t->scene.stage)); h = fnv(h, &t->scene.room, 1); h = fnv(h, &t->scene.layer, 1); h = fnv(h, &t->scene.entrance, 1);
        h = fnv(h, &t->key, 8); h = fnv(h, &t->sequence, 4); h = fnv(h, &t->profile, 2); h = fnv(h, &t->from, 2); h = fnv(h, &t->state, 4);
        h = fnv(h, &t->clip, 4); h = fnv(h, &t->state_serial, 1); h = fnv(h, &t->clip_serial, 1); h = fnv(h, &t->mode, 1); h = fnv(h, &t->frame, 4);
        h = fnv(h, &t->length, 4); h = fnv(h, &t->speed, 4); h = fnv(h, &t->rate, 4); h = fnv(h, &t->received_ms, 8); h = fnv(h, &t->presence_generation, 4);
    }
    CHECK(busy_rx.accepted > ACTORS * 4 && writes > 100 && rates > 10);
    *per_tick = total / (FRAMES / 2); *hash = h;
}
// Teammates: peer 2 here, peer 3 in a boss arena, peer 4 in a Silent Realm, roster churn, a link
// that drops every 300 frames (offline for 40), save binding pausing for a while, a slow catch-up.
static void busy_peers(SstPlayer ps[PEERS], unsigned f, uint64_t now) {
    static const SstScene where[PEERS] = {{.stage = "F100", .room = 1}, {.stage = "B100", .room = 0}, {.stage = "S100", .room = 0}};
    for (unsigned p = 0; p < PEERS; p++) {
        ps[p] = (SstPlayer){.active = true, .id = (uint16_t)(2 + p), .presence_generation = 1 + f / 250, .has_pose = true,
                            .pose_time_ms = now - (p == 0 && f % 200 > 180 ? 4000 : 16), .scene = where[p]};
        snprintf(ps[p].name, sizeof ps[p].name, "Teammate %u", p + 1); snprintf(ps[p].team, sizeof ps[p].team, "team");
        ps[p].pose.max_health = 24; ps[p].pose.health = (uint16_t)(f % 150 < 140 ? 24 : 0);
        ps[p].pose.pos[0] = 100.0f * p + (float)f; ps[p].pose.pos[2] = 50.0f;
        ps[p].pose.equip_flags = (uint8_t)(f % 120 < 20 ? 0x40 : f % 120 < 40 ? 1 : 0);
    }
}
static SstNoticeState busy_notices;
static void busy_notice_frames(double *per_frame, uint64_t *hash) {
    sst_notice_init(&busy_notices);
    uint64_t h = FNV0; double total = 0;
    SstPlayer ps[PEERS];
    for (unsigned f = 0; f < FRAMES * 2; f++) {
        uint64_t now = 600000 + f * 16;
        busy_peers(ps, f, now); // stands in for the sst_net_players snapshot (not timed)
        // Timed from here: the engine's sst_notice_frame builds this sample (reason and name copies)
        // on every render frame, then observes and asks for the visible list twice.
        double t0 = now_s();
        SstNoticeSample in = {.generation = 1 + f / 300, .roster_valid = true};
        bool down = f % 300 >= 260;
        in.status = down ? (f % 600 >= 560 ? SST_OFFLINE : SST_CONNECTING) : SST_ONLINE;
        in.failure = down ? SST_FAIL_CONNECT_TIMEOUT : SST_FAIL_NONE;
        snprintf(in.why, sizeof in.why, "%s", down ? "Connection to 203.0.113.7:7777 timed out after 5 seconds." : "");
        in.udp_state = f > 900 ? SST_UDP_STATE_BLOCKED : SST_UDP_STATE_ACTIVE;
        in.catchup = (SstNetCatchup){.serial = 1 + f / 300, .active = f % 300 < 200, .marker = f % 300 > 150,
                                     .complete = f % 300 >= 200, .story_flags = 12, .chests = 3};
        in.save_paused = f % 700 > 500;
        if (in.status == SST_ONLINE) {
            unsigned count = PEERS - (f / 170) % 2;
            for (unsigned p = 0; p < count; p++) { in.peers[in.peer_count].id = ps[p].id; snprintf(in.peers[in.peer_count].name, SST_STR, "%s", ps[p].name); in.peer_count++; }
        }
        in.in_game = true; in.drawable = f % 400 < 380; in.held = f % 120 < 20;
        sst_notice_observe(&busy_notices, &in, now);
        SstNotice shown[SST_NOTICE_MAX];
        int n = sst_notice_visible(&busy_notices, now, shown, SST_NOTICE_MAX); // frame: overlay pass needed?
        int m = sst_notice_visible(&busy_notices, now, shown, SST_NOTICE_MAX); // draw
        float alpha = 0;
        for (int i = 0; i < m; i++) alpha += sst_notice_alpha(&shown[i], now);
        total += now_s() - t0;
        h = fnv(h, &n, sizeof n); h = fnv(h, &alpha, sizeof alpha);
        for (int i = 0; i < m; i++) { h = fnv(h, &shown[i].kind, sizeof shown[i].kind); h = fnv(h, shown[i].text, strlen(shown[i].text)); }
    }
    *per_frame = total / (FRAMES * 2); *hash = h;
}
// Multiplayer tab open: one teammate row per peer (status, distance, area name) and the host row.
static void busy_tab_frames(double *per_frame, uint64_t *hash) {
    SstScene local = {.stage = "F100", .room = 1};
    float here[3] = {0, 0, 0};
    uint64_t h = FNV0; double total = 0;
    SstPlayer ps[PEERS];
    for (unsigned f = 0; f < FRAMES; f++) {
        uint64_t now = 700000 + f * 16;
        busy_peers(ps, f, now);
        double t0 = now_s();
        for (unsigned p = 0; p < PEERS; p++) {
            SstTeammateView v = sst_teammate_view(&ps[p], f % 300 < 280, &local, here, now);
            const char *status = sst_teammate_status_text(v.status);
            char area[96];
            size_t n = sst_destination_area_name(area, sizeof area, ps[p].scene.stage, ps[p].scene.room);
            h = fnv(h, &v, sizeof v); h = fnv(h, status, strlen(status)); h = fnv(h, area, n < sizeof area ? n : sizeof area - 1);
        }
        char host_area[96];
        size_t n = sst_destination_area_name(host_area, sizeof host_area, "D100", 2);
        total += now_s() - t0;
        h = fnv(h, host_area, n);
    }
    *per_frame = total / FRAMES; *hash = h;
}
// World tick bookkeeping: the story-flag walk with every quest hold on, save binding.
static void busy_world_ticks(double *per_tick, uint64_t *hash) {
    sst_world_quest_hold("all");
    SstSaveBind bind = {0};
    uint64_t h = FNV0; double total = 0;
    for (unsigned t = 0; t < FRAMES / 2; t++) {
        if (t == FRAMES / 4) sst_world_quest_hold(NULL); // second half: holds off (the default)
        double t0 = now_s();
        unsigned shared = 0, held = 0;
        for (unsigned id = 0; id < 1202; id++) {
            if (!sst_world_flag_allowed(SST_WORLD_STORY, id)) continue;
            shared++;
            if (sst_world_quest_release(id, 0)) {
                held++;
                for (unsigned slot = 0, flag; slot < SST_QUEST_HOLD_DONE && (flag = sst_world_quest_release(id, slot)); slot++) h = fnv(h, &flag, 4);
            }
        }
        for (unsigned id = 0; id < 510; id++) shared += sst_world_flag_allowed(SST_WORLD_ITEM, id) && !sst_world_song(id);
        SstBindState st = sst_save_bind_update(&bind, true, t % 200 < 190, 1 + t / 150, t % 50 != 0, t % 100 < 70 ? 0x40 : 0x2000);
        total += now_s() - t0;
        h = fnv(h, &shared, 4); h = fnv(h, &held, 4); h = fnv(h, &st, sizeof st);
    }
    sst_world_quest_hold(NULL);
    *per_tick = total / (FRAMES / 2); *hash = h;
}
// Remote players with event hide toggling (my cutscene), 3 peers, plus 32 props of which 8 are
// big objects in a THROW stream, looked up every render frame.
static SstPropState busy_props;
static void busy_props_frames(double *per_frame, uint64_t *hash) {
    SstScene area = {.stage = "F100", .room = 1, .layer = 0};
    sst_props_reset(&busy_props);
    sst_props_begin(&busy_props, &area, 1);
    SstPropPresence roster[PEERS + 1] = {{1, 1}, {2, 1}, {3, 1}, {4, 1}};
    CHECK(sst_props_roster(&busy_props, roster, PEERS + 1));
    uint64_t h = FNV0; double total = 0; unsigned got_n = 0;
    for (unsigned f = 0; f < FRAMES; f++) {
        uint64_t now = 800000 + f * 16;
        double t0 = now_s();
        for (unsigned i = 0; i < SST_PROPS; i++) {
            bool big = i < 8;
            SstPropKey key = {.placed_id = (uint16_t)(i + 1), .profile = big ? SST_PROP_BIG_PROFILE : SST_PROP_PROFILE, .params = big ? 0 : i, .room = 1};
            if (f % 2 == 0 && (big || i % 8 == 0)) { // owners stream at 30 Hz
                SstProp p = {.scene = area, .key = key, .sequence = 1 + f / 2, .pose_tick = f / 2,
                             .phase = big ? (f % 120 < 60 ? SST_PROP_CARRY : SST_PROP_THROW) : SST_PROP_CARRY};
                p.origin[0] = (float)i * 50; p.pos[0] = p.origin[0] + 20; p.pos[1] = 40; p.matrix[0] = p.matrix[5] = p.matrix[10] = 1;
                p.matrix[3] = p.pos[0]; p.matrix[7] = p.pos[1];
                if (p.phase == SST_PROP_THROW) { p.velocity[0] = 200; p.velocity[1] = 100; }
                p.received_ms = now;
                h = fnv(h, &(bool){sst_props_update(&busy_props, (uint16_t)(2 + i % PEERS), 1, &p, now)}, 1);
            }
            SstProp out;
            if (sst_props_get_any(&busy_props, &key, now, &out)) {
                got_n++;
                float fp[3];
                if (out.phase == SST_PROP_THROW && sst_prop_flight_position(&out, now, -980.0f, fp)) h = fnv(h, fp, sizeof fp);
                h = fnv(h, &out.phase, sizeof out.phase); h = fnv(h, out.pos, sizeof out.pos);
            }
        }
        total += now_s() - t0;
    }
    h = fnv(h, &got_n, 4);
    CHECK(got_n > 1000);
    *per_frame = total / FRAMES; *hash = h;
}
static void busy_remote_frames(double *per_frame, uint64_t *hash) {
    SstScene area = {.stage = "F100", .room = 1, .layer = 0};
    SstPlayer ps[PEERS];
    sst_remote_reset();
    uint64_t h = FNV0; double total = 0;
    for (unsigned f = 0; f < FRAMES; f++) {
        double now = 900000 + f * 16.0;
        busy_peers(ps, f, (uint64_t)now);
        for (unsigned p = 0; p < PEERS; p++) { ps[p].scene = area; ps[p].pose.tick = 10 + f / 2; ps[p].pose_time_ms = (uint64_t)now - (f % 2) * 16; }
        SstRemote out[SST_MAX_PLAYERS];
        double t0 = now_s();
        sst_remote_set_event_hide(f % 200 >= 150);
        int n = sst_remote_sample(&area, ps, PEERS, now, out, SST_MAX_PLAYERS);
        bool hidden = sst_remote_event_hidden();
        total += now_s() - t0;
        h = fnv(h, &n, sizeof n); h = fnv(h, &hidden, 1);
        for (int i = 0; i < n; i++) { h = fnv(h, &out[i].pose, sizeof out[i].pose); h = fnv(h, &out[i].tick_a, 12); }
    }
    sst_remote_set_event_hide(false);
    *per_frame = total / FRAMES; *hash = h;
}
// The prop bridge's roster refresh (sst_props_roster): prop_tick once, prop_callback_context twice per
// bound actor callback, so 2 * 32 + 2 a tick in a full room. 4 live players, 32 tracks with targets.
static void busy_roster_ticks(double *per_tick, uint64_t *hash) {
    static SstPropState st;
    SstScene area = {.stage = "F100", .room = 1};
    sst_props_reset(&st); sst_props_begin(&st, &area, 1);
    SstPropPresence live[PEERS + 1] = {{1, 1}, {2, 1}, {3, 1}, {4, 1}};
    CHECK(sst_props_roster(&st, live, PEERS + 1));
    for (unsigned i = 0; i < SST_PROPS; i++) {
        SstProp p = {.scene = area, .key = {.placed_id = (uint16_t)(i + 1), .profile = SST_PROP_PROFILE, .params = i, .room = 1},
                     .sequence = 1, .phase = SST_PROP_PLACE, .received_ms = 1000};
        p.origin[0] = (float)i * 50; p.pos[0] = p.origin[0] + 20; p.matrix[0] = p.matrix[5] = p.matrix[10] = 1; p.matrix[3] = p.pos[0];
        CHECK(sst_props_update(&st, (uint16_t)(1 + i % (PEERS + 1)), 1, &p, 1000));
    }
    uint64_t h = FNV0; double total = 0; const unsigned per = 2 * SST_PROPS + 2;
    for (unsigned t = 0; t < FRAMES / 2; t++) {
        live[3].generation = 1 + t / 100; // teammate 4 re-enters now and then (a retirement)
        double t0 = now_s();
        unsigned ok = 0;
        for (unsigned k = 0; k < per; k++) ok += sst_props_roster(&st, live, PEERS + 1);
        total += now_s() - t0;
        h = fnv(h, &ok, sizeof ok);
        for (unsigned i = 0; i < SST_PROPS; i++) { h = fnv(h, &st.props[i].has_target, 1); h = fnv(h, &st.props[i].used, 1); }
        for (unsigned k = 0; k < SST_MAX_PLAYERS; k++) h = fnv(h, &st.peers[k], sizeof st.peers[k]);
    }
    *per_tick = total / (FRAMES / 2); *hash = h;
}
// Engine-side network snapshots (sst_net_diag 448 B, sst_net_players 256 B per active peer, each
// one take of mu). Per render frame: sst_notice_frame takes 1 diag + 1 players; the open Multiplayer
// tab adds 2 diag + 2 players. Per 30 Hz world tick: enemy motion, anim_owner_live and prop_tick's
// roster take 1 players each, and the prop bridge's prop_callback_context 2 more per prop actor
// callback (before and after the original execute; up to 32 actors). Times one game-thread call each, uncontended; the "wait for mu" line above is
// the contended cost a take can add. Time-dependent fields (ages, retry, drain age) are held at 0.
static void busy_net_snapshots(double *diag_us, double *players_us, double *tick_us, uint64_t *hash) {
    SstPlayer ps[PEERS];
    pthread_mutex_lock(&mu);
    memset(players, 0, sizeof players);
    busy_peers(ps, 0, 1000000);
    for (unsigned p = 0; p < PEERS; p++) players[1 + 2 * p] = ps[p]; // sparse slots, as after a leave
    snprintf(cfg.host, sizeof cfg.host, "%s", "203.0.113.7"); cfg.port = 7777; cfg.auto_reconnect = true; cfg.use_udp = true;
    snprintf(last_error, sizeof last_error, "%s", "Connection to 203.0.113.7:7777 timed out after 5 seconds.");
    my_id = 1; handshakes = 0; udp_probes_sent = udp_probes_acked = 0; enemy_rx_at = motion_rx_at = 0; flags_polled_at = 0; udp_offered = udp_active = true;
    memset(&catchup, 0, sizeof catchup);
    pthread_mutex_unlock(&mu);
    atomic_store(&status, SST_ONLINE); atomic_store(&phase, SST_PHASE_ONLINE);
    {   // Twin: the snapshot is exactly the active slots in slot order.
        SstPlayer got[SST_MAX_PLAYERS]; int n = sst_net_players(got, SST_MAX_PLAYERS);
        CHECK(n == PEERS);
        for (int k = 0; k < n && k < PEERS; k++) CHECK(!memcmp(&got[k], &ps[k], sizeof got[k]));
        CHECK(sst_net_players(got, 2) == 2 && !memcmp(&got[1], &ps[1], sizeof got[1]));
    }
    enum { CALLS = 20000, TICK_PLAYERS = 3 + 2 * SST_PROPS };
    uint64_t h = FNV0; double t0, best_d = 1e30, best_p = 1e30, best_t = 1e30;
    SstPlayer out[SST_MAX_PLAYERS];
    for (unsigned round = 0; round < 5; round++) {
        uint64_t hd = FNV0, hp = FNV0;
        t0 = now_s();
        for (unsigned i = 0; i < CALLS; i++) {
            SstNetDiag d = sst_net_diag();
            if (!i) {
                hd = fnv(hd, &d.status, sizeof d.status); hd = fnv(hd, &d.phase, sizeof d.phase); hd = fnv(hd, d.host, strlen(d.host));
                hd = fnv(hd, &d.port, 2); hd = fnv(hd, &d.my_id, 2); hd = fnv(hd, d.last_error, strlen(d.last_error));
                hd = fnv(hd, &d.next_retry_in_ms, 8); hd = fnv(hd, &d.since_handshake_ms, 8); hd = fnv(hd, &d.udp_state, 4);
                hd = fnv(hd, &d.session_full, 1); hd = fnv(hd, &d.catchup.pending, 4); hd = fnv(hd, &d.catchup.drain_age_ms, 8);
            }
        }
        double v = (now_s() - t0) / CALLS; if (v < best_d) best_d = v;
        t0 = now_s();
        for (unsigned i = 0; i < CALLS; i++) {
            int n = sst_net_players(out, SST_MAX_PLAYERS);
            if (!i) { // field by field: struct padding is not part of the result
                hp = fnv(hp, &n, sizeof n);
                for (int k = 0; k < n; k++) {
                    const SstPlayer *q = &out[k];
                    hp = fnv(hp, &q->id, 2); hp = fnv(hp, &q->presence_generation, 4); hp = fnv(hp, q->name, strlen(q->name));
                    hp = fnv(hp, q->scene.stage, strlen(q->scene.stage)); hp = fnv(hp, &q->scene.room, 1); hp = fnv(hp, &q->pose.pos, 12);
                    hp = fnv(hp, &q->pose.health, 2); hp = fnv(hp, &q->pose.equip_flags, 1); hp = fnv(hp, &q->pose_time_ms, 8);
                }
            }
        }
        v = (now_s() - t0) / CALLS; if (v < best_p) best_p = v;
        t0 = now_s();
        unsigned seen = 0;
        for (unsigned i = 0; i < CALLS / TICK_PLAYERS; i++)
            for (unsigned k = 0; k < TICK_PLAYERS; k++) seen += (unsigned)sst_net_players(out, SST_MAX_PLAYERS);
        v = (now_s() - t0) / (CALLS / TICK_PLAYERS); if (v < best_t) best_t = v;
        CHECK(seen == (CALLS / TICK_PLAYERS) * TICK_PLAYERS * PEERS);
        uint64_t hr = fnv(fnv(FNV0, &hd, 8), &hp, 8);
        if (round) CHECK(hr == h); // same snapshot every round
        h = hr;
    }
    pthread_mutex_lock(&mu); memset(players, 0, sizeof players); pthread_mutex_unlock(&mu);
    atomic_store(&status, SST_OFFLINE); atomic_store(&phase, SST_PHASE_IDLE);
    *diag_us = best_d * 1e6; *players_us = best_p * 1e6; *tick_us = best_t * 1e6; *hash = h;
}
// Save binding's identity check (sst_save_locate, twice: both world buffers) runs on the game
// thread once per load and every 5 s while the save is unidentified (a new game before its first
// save). Sparse synthetic slots, as in save_bind_test; the save in play is on no slot.
static uint8_t save_disk[1 << 20], save_mem[2][21440];
static void save_fill(uint8_t *slot, uint32_t seed, unsigned words) {
    memset(slot, 0, 21440);
    for (unsigned i = 0; i < words; i++) { seed = seed * 1664525u + 1013904223u; slot[(seed >> 8) % 21440] = (uint8_t)(seed >> 24 | 1); }
}
static void save_identity(size_t m, double *ms, uint64_t *hash) {
    memset(save_disk, 0, sizeof save_disk);
    for (unsigned k = 0; k < 3 && 32 + (k + 1) * 21440u <= m; k++) save_fill(save_disk + 32 + k * 21440, 11 + k, 900 + 800 * k);
    save_fill(save_mem[0], 99, 1500); save_fill(save_mem[1], 98, 1500);
    uint64_t h = FNV0;
    double t0 = now_s();
    for (unsigned b = 0; b < 2; b++) {
        unsigned matched = 0, distinct = 0;
        uint32_t id = sst_save_locate(save_mem[b], 21440, save_disk, m, 85, 0, &matched, &distinct);
        h = fnv(h, &id, 4); h = fnv(h, &matched, 4); h = fnv(h, &distinct, 4);
    }
    // And a loaded slot: found.
    memcpy(save_mem[0], save_disk + 32 + 21440, 21440);
    unsigned matched = 0, distinct = 0;
    uint32_t id = sst_save_locate(save_mem[0], 21440, save_disk, m, 85, 0, &matched, &distinct);
    *ms = (now_s() - t0) * 1e3;
    CHECK(id == 32 + 21440 + 1);
    h = fnv(h, &id, 4); h = fnv(h, &matched, 4); h = fnv(h, &distinct, 4);
    *hash = h;
}
static void busy_room(unsigned repeat) {
    double best[7]; uint64_t hashes[7] = {0};
    for (unsigned i = 0; i < 7; i++) best[i] = 1e30;
    for (unsigned r = 0; r < repeat; r++) {
        double v[7]; uint64_t hs[7];
        anim_owner_ticks(&v[0], &hs[0]);
        anim_follower_ticks(&v[1], &hs[1]);
        busy_world_ticks(&v[2], &hs[2]);
        busy_notice_frames(&v[3], &hs[3]);
        busy_tab_frames(&v[4], &hs[4]);
        busy_props_frames(&v[5], &hs[5]);
        busy_remote_frames(&v[6], &hs[6]);
        for (unsigned i = 0; i < 7; i++) {
            v[i] *= 1e6; if (v[i] < best[i]) best[i] = v[i];
            if (r && hashes[i] != hs[i]) { failures++; fprintf(stderr, "FAIL busy-room hash %u differs between repeats\n", i); }
            checks++; hashes[i] = hs[i];
        }
    }
    double save_ms[2] = {1e30, 1e30}; uint64_t save_hash[2] = {0};
    for (unsigned r = 0; r < repeat; r++)
        for (unsigned k = 0; k < 2; k++) {
            double v; uint64_t hs;
            save_identity(k ? sizeof save_disk : 32 + 3 * 21440 + 160, &v, &hs);
            if (v < save_ms[k]) save_ms[k] = v;
            if (r && hs != save_hash[k]) { failures++; fprintf(stderr, "FAIL save identity hash differs between repeats\n"); }
            checks++; save_hash[k] = hs;
        }
    printf("frame_bench: 4-player busy room, %u actors (best of %u):\n", ACTORS, repeat);
    printf("frame_bench:   world tick: enemy anim owner observe (%u actors)          %8.2f us  hash %016llx\n", ACTORS, best[0], (unsigned long long)hashes[0]);
    printf("frame_bench:   world tick: enemy anim follower receive+steer+writes      %8.2f us  hash %016llx\n", best[1], (unsigned long long)hashes[1]);
    printf("frame_bench:   world tick: flag walk with quest holds + save bind        %8.2f us  hash %016llx\n", best[2], (unsigned long long)hashes[2]);
    printf("frame_bench:   render frame: notice sample+observe+2x visible (flapping)  %8.2f us  hash %016llx\n", best[3], (unsigned long long)hashes[3]);
    printf("frame_bench:   render frame: Multiplayer tab teammate rows + area names  %8.2f us  hash %016llx\n", best[4], (unsigned long long)hashes[4]);
    printf("frame_bench:   render frame: props, 8 big objects streaming               %8.2f us  hash %016llx\n", best[5], (unsigned long long)hashes[5]);
    printf("frame_bench:   render frame: remote sample with event hide               %8.2f us  hash %016llx\n", best[6], (unsigned long long)hashes[6]);
    printf("frame_bench:   save identity check (3 lookups), 64 KiB save image        %8.3f ms  hash %016llx\n", save_ms[0], (unsigned long long)save_hash[0]);
    printf("frame_bench:   save identity check (3 lookups), 1 MiB save image         %8.3f ms  hash %016llx\n", save_ms[1], (unsigned long long)save_hash[1]);
    double roster_best = 1e30; uint64_t roster_hash = 0;
    for (unsigned r = 0; r < repeat; r++) {
        double v; uint64_t hs; busy_roster_ticks(&v, &hs); v *= 1e6;
        if (v < roster_best) roster_best = v;
        if (r && hs != roster_hash) { failures++; fprintf(stderr, "FAIL prop roster hash differs between repeats\n"); }
        checks++; roster_hash = hs;
    }
    printf("frame_bench:   world tick: prop roster refresh x%u (bridge, 4 live)      %8.2f us  hash %016llx\n", 2 * SST_PROPS + 2, roster_best, (unsigned long long)roster_hash);
    double diag_us, players_us, tick_us; uint64_t net_hash;
    busy_net_snapshots(&diag_us, &players_us, &tick_us, &net_hash);
    printf("frame_bench:   engine snapshot: one sst_net_diag (uncontended mu)        %8.3f us  hash %016llx\n", diag_us, (unsigned long long)net_hash);
    printf("frame_bench:   engine snapshot: one sst_net_players, 3 peers             %8.3f us\n", players_us);
    printf("frame_bench:   render frame: notice + Multiplayer tab (3 diag + 3 players) %6.2f us\n", 3 * diag_us + 3 * players_us);
    printf("frame_bench:   world tick: %u sst_net_players (3 + 2 per prop callback)    %8.2f us\n", 3u + 2 * SST_PROPS, tick_us);
}

int main(int argc, char **argv) {
    unsigned repeat = argc > 1 ? (unsigned)atoi(argv[1]) : 1;
    if (!repeat) repeat = 1;
    double best[10];
    uint64_t hashes[8] = {0};
    for (unsigned i = 0; i < 10; i++) best[i] = 1e30;
#ifdef SST_FRAME_BENCH_EQUIVALENCE
    equivalence();
    pending_equivalence();
    roster_equivalence();
#ifdef SST_ANIM_HINTS
    anim_equivalence();
#endif
#endif
    for (unsigned r = 0; r < repeat; r++) {
        double v[10]; uint64_t hs[8];
        motion_frames(&v[0], &hs[0]);
        enemies_frames(&v[1], &hs[1]);
        remote_frames(&v[2], &hs[2]);
        prop_frames(&v[3], &hs[3]);
        notice_frames(&v[4], &hs[4]);
        net_lock(&v[5], &v[6], &v[7], &v[8], &hs[5]);
        remote_jitter_frames(&v[9], &hs[6]);
        for (unsigned i = 0; i < 5; i++) v[i] *= 1e6;
        v[9] *= 1e6;
        for (unsigned i = 0; i < 10; i++) if (v[i] < best[i]) best[i] = v[i];
        for (unsigned i = 0; i < 7; i++) { if (r && hashes[i] != hs[i]) { failures++; fprintf(stderr, "FAIL hash %u differs between repeats\n", i); } checks++; hashes[i] = hs[i]; }
    }
    printf("frame_bench: per game frame, %u actors, %u peers (best of %u):\n", ACTORS, PEERS, repeat);
    printf("frame_bench:   enemy motion follower (observe+receive+sample+reconcile) %8.2f us  hash %016llx\n", best[0], (unsigned long long)hashes[0]);
    printf("frame_bench:   enemy health observe_live                               %8.2f us  hash %016llx\n", best[1], (unsigned long long)hashes[1]);
    printf("frame_bench:   remote player sample                                    %8.2f us  hash %016llx\n", best[2], (unsigned long long)hashes[2]);
    printf("frame_bench:   remote player sample, jittered arrivals                 %8.2f us  hash %016llx\n", best[9], (unsigned long long)hashes[6]);
    printf("frame_bench:   prop playout lookups (%u keys)                           %8.2f us  hash %016llx\n", SST_PROPS, best[3], (unsigned long long)hashes[3]);
    printf("frame_bench:   notice state machine                                    %8.2f us  hash %016llx\n", best[4], (unsigned long long)hashes[4]);
    printf("frame_bench: network lock, hash %016llx:\n", (unsigned long long)hashes[5]);
    printf("frame_bench:   game thread: 256 motion sends + pose (100 ms burst)     %8.2f us\n", best[5]);
    printf("frame_bench:   net thread udp_tick duration per poll (avg / worst)     %8.2f / %.2f us\n", best[6], best[7]);
    printf("frame_bench:   net thread 256 MOTION frames dispatched under mu        %8.2f us\n", best[8]);
    busy_room(repeat);
    printf("frame_bench_test: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
