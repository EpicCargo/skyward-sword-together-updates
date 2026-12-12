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
#include <assert.h>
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
#endif

int main(int argc, char **argv) {
    unsigned repeat = argc > 1 ? (unsigned)atoi(argv[1]) : 1;
    if (!repeat) repeat = 1;
    double best[10];
    uint64_t hashes[8] = {0};
    for (unsigned i = 0; i < 10; i++) best[i] = 1e30;
#ifdef SST_FRAME_BENCH_EQUIVALENCE
    equivalence();
    pending_equivalence();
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
    printf("frame_bench_test: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
