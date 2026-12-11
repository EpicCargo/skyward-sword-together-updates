// Seeded wire fuzz of every client-side inbound parser (sst_net.c), for internet play where a peer
// or relay may send malformed or hostile frames. Covers on_frame (all relay->client types,
// including SKEL 0x12, ENEMY_ANIM 0x35, props 0x32/0x34/0x36, FLAG/WORLD_DONE/CHEST/PICKUP),
// the UDP movement path (udp_read + sst_udp.h), TCP framing (run_connection over a socketpair)
// and the notice state machine fed from the resulting roster/diagnostics.
// Build with the ordinary client LIB except src/sst_net.c (included here), plus src/sst_notice.c.
// Usage: fuzz_net_test [seed] [cases]   (defaults: fixed seed, a few seconds under ASan/UBSan)
#include "../src/sst_net.c"
#include "../src/sst_notice.h"
#include "../src/sst_pose_buffer.h"
#include "fuzz_util.h"
#include <fcntl.h>
#include <sys/socket.h>

static const SstScene area = {.stage = "D100", .room = 2, .layer = 0, .entrance = 1};
static const uint8_t token[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
static uint64_t enemy_key;
static FuzzSeed seeds[64];
static unsigned seed_n;
static FuzzStat stats[256];
static SstNoticeState notices;
static uint64_t notice_clock = 1000;

// ---- seed corpus (built with the real encoders)
static FuzzSeed *seed(uint8_t type, const char *name) {
    if (seed_n == sizeof seeds / sizeof seeds[0]) FUZZ_FAIL("seed table full");
    FuzzSeed *s = &seeds[seed_n++]; memset(s, 0, sizeof *s); s->type = type; s->name = name;
    stats[type].name = stats[type].name ? stats[type].name : name;
    return s;
}
static void seed_buf(uint8_t type, const char *name, const Buf *b) {
    FuzzSeed *s = seed(type, name); memcpy(s->body, b->b, b->n); s->n = b->n;
}
static void seed_from(uint8_t type, const char *name, uint16_t from, const uint8_t *body, size_t n) {
    if (!n) FUZZ_FAIL("seed %s did not encode", name);
    FuzzSeed *s = seed(type, name); s->body[0] = (uint8_t)from; s->body[1] = (uint8_t)(from >> 8);
    memcpy(s->body + 2, body, n); s->n = n + 2;
}
static SstPose sample_pose(uint32_t tick) {
    return (SstPose){.tick = tick, .pos = {100, 200, -300}, .rot = {0, 1000, 0}, .anim_id = 3, .anim_frame = 2.5f,
                     .health = 24, .max_health = 24};
}
static SstProp sample_prop(SstPropPhase phase, uint32_t sequence) {
    SstProp p = {.scene = area, .key = {.placed_id = 9, .profile = SST_PROP_PROFILE, .room = area.room, .layer = area.layer},
                 .sequence = sequence, .pose_tick = 100, .phase = phase, .matrix = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}};
    if (phase == SST_PROP_THROW) p.velocity[1] = 300;
    if (phase == SST_PROP_REVOKE) p.holder = 2;
    return p;
}
static void identity(float m[12]) { memset(m, 0, 48); m[0] = m[5] = m[10] = 1; }
static void build_seeds(void) {
    Buf b;
    enemy_key = sst_world_enemy_key(0x16d, 15, 123);
    // Handshake and roster.
    b = (Buf){0}; put16(&b, 1); put8(&b, 1); put16(&b, 2); putstr(&b, "friend"); putstr(&b, "team");
    putstr(&b, "D100"); put8(&b, 2); seed_buf(T_WELCOME, "WELCOME", &b);
    b = (Buf){0}; put16(&b, 4); putstr(&b, "late"); putstr(&b, "team"); seed_buf(T_PLAYER_JOIN, "JOIN", &b);
    b = (Buf){0}; put16(&b, 3); seed_buf(T_PLAYER_LEAVE, "LEAVE", &b);
    b = (Buf){0}; putstr(&b, "Session full (4 players)"); seed_buf(T_ERROR, "ERROR", &b);
    b = (Buf){0}; putstr(&b, "protocol mismatch"); seed_buf(T_ERROR, "ERROR", &b);
    b = (Buf){0}; put32(&b, 0x1234); seed_buf(T_PONG, "PONG", &b);
    b = (Buf){0}; for (int i = 0; i < 16; i++) put8(&b, token[i]); seed_buf(SST_UDP_OFFER, "UDP_OFFER", &b);
    b = (Buf){0}; put16(&b, 2); put32(&b, 9); put32(&b, 99); seed_buf(SST_UDP_SCENE, "UDP_SCENE", &b);
    b = (Buf){0}; put16(&b, 2); put_scene(&b, &area); seed_buf(T_SCENE, "SCENE", &b);
    b = (Buf){0}; put16(&b, 2); SstPose pose = sample_pose(200); put_pose(&b, &pose); seed_buf(T_POSE, "POSE", &b);
    // SKEL 0x12: both segments of a valid rig frame.
    static SstRigFrame frame; memset(&frame, 0, sizeof frame); frame.tick = 200;
    static const unsigned joints[SST_RIG_CLASSES] = {35, 10, 5, 3};
    for (unsigned c = 0; c < SST_RIG_CLASSES; c++) {
        frame.joint_count[c] = (uint8_t)joints[c]; frame.classes |= (uint8_t)(1u << c);
        for (unsigned j = 0; j < joints[c]; j++) identity(frame.joints[c][j]);
    }
    frame.part_count = 3;
    for (unsigned i = 0; i < 3; i++) { frame.part_mesh[i] = (uint16_t)(40 + i); identity(frame.part[i]); }
    uint8_t seg[SST_RIG_SEGMENT_MAX];
    seed_from(T_SKEL, "SKEL", 2, seg, sst_rig_encode(&frame, 0, seg, sizeof seg));
    seed_from(T_SKEL, "SKEL", 2, seg, sst_rig_encode(&frame, 1, seg, sizeof seg));
    b = (Buf){0}; put16(&b, 2); put8(&b, 0); put16(&b, 1234); put8(&b, 0x80); seed_buf(T_FLAG, "FLAG", &b);
    b = (Buf){0}; put32(&b, 77); seed_buf(T_WORLD_DONE, "WORLD_DONE", &b);
    b = (Buf){0}; put16(&b, 2); seed_buf(T_RESYNC, "RESYNC", &b);
    // CHEST: the first valid reward in the table.
    SstChestReward reward = {0}; bool found = false;
    for (unsigned index = 0; index < SST_CHESTS && !found; index++)
        for (unsigned item = 1; item < 200 && !found; item++) {
            reward = (SstChestReward){.index = (uint16_t)index, .item = (uint16_t)item};
            found = sst_chest_valid(&reward);
        }
    if (!found) FUZZ_FAIL("no valid chest reward");
    b = (Buf){0}; put16(&b, 2); put16(&b, reward.index); put16(&b, reward.item); seed_buf(T_CHEST, "CHEST", &b);
    b = (Buf){0}; put16(&b, 2); putstr(&b, area.stage); put8(&b, area.room); put8(&b, area.layer);
    put32(&b, (uint32_t)enemy_key); put32(&b, (uint32_t)(enemy_key >> 32)); put32(&b, 5); put16(&b, 0x16d);
    put16(&b, 2); put16(&b, 6); put8(&b, 0); seed_buf(T_ENEMY, "ENEMY", &b);
    b = (Buf){0}; put16(&b, 2); putstr(&b, area.stage); put8(&b, area.room); put8(&b, area.layer);
    put32(&b, (uint32_t)enemy_key); put32(&b, (uint32_t)(enemy_key >> 32)); put32(&b, 6); put16(&b, 0x16d);
    for (int i = 0; i < 3; i++) putf(&b, 10.f * (float)i);
    for (int i = 0; i < 3; i++) put16(&b, (uint16_t)(100 * i));
    for (int i = 0; i < 3; i++) putf(&b, 1.f);
    seed_buf(T_MOTION, "MOTION", &b);
    uint8_t body[SST_PROP_EVENT_WIRE_MAX + SST_ANIM_WIRE_MAX + SST_PICKUP_WIRE_MAX];
    SstEnemyAnim anim = {.scene = area, .key = enemy_key, .sequence = 7, .profile = 0x16d, .state = 0x51,
                         .clip = 0x1000, .state_serial = 1, .clip_serial = 2, .frame = 3, .length = 60,
                         .speed = 30, .rate = 1.07f};
    seed_from(T_ANIM, "ANIM", 2, body, sst_anim_encode(&anim, body, sizeof body));
    SstProp carry = sample_prop(SST_PROP_CARRY, 1), place = sample_prop(SST_PROP_PLACE, 2);
    seed_from(T_PROP, "PROP", 2, body, sst_prop_encode(&carry, body, sizeof body));
    seed_from(T_PROPS_ALL, "PROPS_ALL", 2, body, sst_prop_encode(&carry, body, sizeof body));
    seed_from(T_PROPS_ALL, "PROPS_ALL", 2, body, sst_prop_encode(&place, body, sizeof body));
    static const SstPropPhase peer_phases[] = {SST_PROP_THROW, SST_PROP_DROP, SST_PROP_BREAK};
    static const SstPropPhase host_phases[] = {SST_PROP_REVOKE, SST_PROP_PLACE, SST_PROP_BREAK};
    for (unsigned i = 0; i < 3; i++) {
        SstProp e = sample_prop(peer_phases[i], 3 + i);
        seed_from(T_PROP_EVENT, "PROP_EVENT", 2, body, sst_prop_event_encode(&e, body, sizeof body));
        e = sample_prop(host_phases[i], 3 + i);
        seed_from(T_PROP_EVENT, "PROP_EVENT", 0, body, sst_prop_event_encode(&e, body, sizeof body));
    }
    SstPickupCommit commit = {.pickup = {.scene = area, .placed_id = 7, .params = 4 | (255u << 10), .item = 4,
                                         .sequence = 1}, .epoch = 3, .from = 2};
    size_t pn = sst_pickup_commit_encode(&commit, body, sizeof body);
    if (!pn) FUZZ_FAIL("pickup seed did not encode");
    FuzzSeed *s = seed(T_PICKUP, "PICKUP"); memcpy(s->body, body, pn); s->n = pn;
    commit.snapshot = true; pn = sst_pickup_commit_encode(&commit, body, sizeof body);
    s = seed(T_PICKUP, "PICKUP"); memcpy(s->body, body, pn); s->n = pn;
}

// ---- state priming: every case starts from an online session with two live, same-area peers,
// so mutated frames reach the parsers instead of bouncing off a FAILED status or a stale gate.
static void prime(void) {
    uint64_t now = sst_now_ms();
    memset(players, 0, sizeof players);
    for (int i = 0; i < 2; i++) {
        SstPlayer *p = &players[i];
        p->active = true; p->id = (uint16_t)(2 + i); p->presence_generation = 7 + (uint32_t)i;
        p->scene = area; p->has_pose = true; p->pose = sample_pose(100); p->pose_time_ms = now;
        p->udp_scene = 9;
        snprintf(p->name, sizeof p->name, "peer%d", i); snprintf(p->team, sizeof p->team, "team");
    }
    presence_serial = 10;
    my_scene = area; have_scene = true; status = SST_ONLINE; my_id = 1;
    snprintf(cfg.team, sizeof cfg.team, "team"); cfg.use_udp = true;
    prop_rate_at = 0; prop_carries = prop_places = 0;
    refresh_active = 77; refresh_done = 0;
    ping_pending = true; ping_token = 0x1234; ping_sent_at = now;
    udp_offered = false; have_rtt = false; memcpy(udp_token, token, 16); udp_scene = 99; udp_cookie = 9;
    rejected_retry = false; last_error[0] = 0; failure = SST_FAIL_NONE;
    send_len = 0;
}

// ---- consumers: feed every delivered item into the game-side state machines that read it.
static volatile float sink;
static SstPropState prop_state;
static SstPickupState pickup_state;
static SstMotionState motion_state;
static SstPoseBuffer pose_buffers[2];
static void eat_flag(uint8_t kind, uint16_t index, uint8_t value, uint16_t from, void *u) {
    (void)u; sink += (float)(kind + index + value + from);
}
static void eat_enemy(const SstEnemyEvent *e, void *u) { (void)u; sink += (float)strlen(e->scene.stage) + e->health; }
static void eat_motion(const SstEnemyMotion *m, void *u) {
    (void)u; uint64_t now = sst_now_ms();
    float pos[3] = {0}, vel[3] = {0}; int16_t rot[3] = {0};
    sst_motion_observe_at(&motion_state, m->key, 1, m->profile, pos, rot);
    (void)sst_motion_receive(&motion_state, m, now);
    if (sst_motion_sample(&motion_state, m->key, 1, now + 16, pos, rot, vel)) sink += pos[0] + vel[1];
    sink += (float)strlen(m->scene.stage);
}
static void eat_anim(const SstEnemyAnim *a, void *u) { (void)u; sink += sst_anim_predict(a, 50) + (float)strlen(a->scene.stage); }
static void eat_prop(const SstProp *p, void *u) {
    (void)u; float out[3]; uint64_t now = sst_now_ms(); SstProp got;
    if (sst_prop_flight_position(p, now, 980, out)) sink += out[1];
    if (!p->from && (p->phase == SST_PROP_PLACE || p->phase == SST_PROP_BREAK)) (void)sst_props_snapshot(&prop_state, p, now);
    else (void)sst_props_update(&prop_state, p->from, p->presence_generation, p, now);
    if (sst_props_get_any(&prop_state, &p->key, now, &got)) sink += got.matrix[3];
    if (sst_props_get(&prop_state, &p->key, now, &got)) sink += got.pos[0];
    sink += p->matrix[3] + (float)strlen(p->scene.stage);
}
static void eat_pickup(const SstPickupCommit *c, void *u) {
    (void)u;
    if (sst_pickup_accept(&pickup_state, c, sst_now_ms()) == SST_PICKUP_NEW) (void)sst_pickup_applied(&pickup_state, c);
    sink += (float)c->pickup.item + (float)strlen(c->pickup.scene.stage);
}
static void eat_chest(const SstChestReward *r, void *u) { (void)u; sink += (float)(r->index + r->item); }

static void observe_notices(FuzzRng *r) {
    SstNoticeSample sample = {0};
    SstNetDiag d = sst_net_diag();
    sample.status = d.status; sample.failure = d.failure;
    snprintf(sample.why, sizeof sample.why, "%s", d.last_error);
    sample.generation = sst_net_generation(); sample.roster_valid = true;
    SstPlayer roster[SST_MAX_PLAYERS];
    int count = sst_net_players(roster, SST_MAX_PLAYERS);
    if (count < 0 || count > SST_MAX_PLAYERS) FUZZ_FAIL("sst_net_players returned %d", count);
    sample.peer_count = count;
    for (int i = 0; i < count; i++) {
        sample.peers[i].id = roster[i].id;
        snprintf(sample.peers[i].name, sizeof sample.peers[i].name, "%s", roster[i].name);
    }
    sample.in_game = fuzz_chance(r, 80); sample.drawable = sample.in_game && fuzz_chance(r, 80);
    notice_clock += 1 + fuzz_below(r, 700);
    sst_notice_observe(&notices, &sample, notice_clock);
    SstNotice shown[SST_NOTICE_MAX];
    int n = sst_notice_visible(&notices, notice_clock, shown, SST_NOTICE_MAX);
    if (n < 0 || n > SST_NOTICE_MAX) FUZZ_FAIL("sst_notice_visible returned %d", n);
    for (int i = 0; i < n; i++) {
        if (!memchr(shown[i].text, 0, sizeof shown[i].text)) FUZZ_FAIL("notice text unterminated");
        float a = sst_notice_alpha(&shown[i], notice_clock);
        if (!(a >= 0 && a <= 1)) FUZZ_FAIL("notice alpha %f", a);
    }
    (void)sst_notice_pending(&notices);
}

static void drain(FuzzRng *r) {
    uint64_t now = sst_now_ms();
    sst_props_begin(&prop_state, &area, 1);
    SstPropPresence roster[2] = {{2, players[0].presence_generation}, {3, players[1].presence_generation}};
    (void)sst_props_roster(&prop_state, roster, 2);
    sst_pickup_begin(&pickup_state, &area, 3);
    sst_motion_begin_at(&motion_state, &area, 1, 2, now);
    for (int i = 0; i < 2; i++) if (players[i].active && players[i].has_pose) {
        SstPose shown; sst_pose_buffer_push(&pose_buffers[i], &players[i].pose, (double)now);
        if (sst_pose_buffer_sample(&pose_buffers[i], (double)now + 33, &shown)) sink += shown.pos[0] + shown.anim_frame;
    }
    sst_net_poll_flags(eat_flag, NULL); sst_net_poll_enemies(eat_enemy, NULL);
    sst_net_poll_motion(eat_motion, NULL); sst_net_poll_anim(eat_anim, NULL);
    sst_net_poll_props(eat_prop, NULL); sst_net_poll_prop_events(eat_prop, NULL);
    sst_net_poll_pickups(eat_pickup, NULL); sst_net_poll_chests(eat_chest, NULL);
    (void)sst_net_take_world_request();
    SstRigFrame frame;
    for (int i = 0; i < 2; i++)
        (void)sst_rig_remote_frame(players[i].id, players[i].presence_generation, 150, 250, (float)fuzz_below(r, 100) / 99.f,
                                   sst_now_ms(), &frame);
    observe_notices(r);
}

// After every case: bounded queues and terminated strings.
static void check_invariants(const char *what, uint64_t index) {
    if (in_n < 0 || in_n > FLAG_QUEUE || enemy_n < 0 || enemy_n > 512 || motion_n < 0 || motion_n > 512 ||
        anim_n < 0 || anim_n > 512 || prop_n < 0 || prop_n > PROP_QUEUE || prop_event_n < 0 ||
        prop_event_n > PROP_EVENT_QUEUE || pickup_n > PICKUP_QUEUE || chest_n < 0 || chest_n > SST_CHESTS)
        FUZZ_FAIL("%s case %llu: queue counter out of range", what, (unsigned long long)index);
    if (!memchr(last_error, 0, sizeof last_error)) FUZZ_FAIL("%s case %llu: last_error unterminated", what, (unsigned long long)index);
    for (int i = 0; i < SST_MAX_PLAYERS; i++)
        if (!memchr(players[i].name, 0, SST_STR) || !memchr(players[i].team, 0, SST_STR) ||
            !memchr(players[i].scene.stage, 0, SST_STR))
            FUZZ_FAIL("%s case %llu: player %d string unterminated", what, (unsigned long long)index, i);
    if (send_len > (4u << 20)) FUZZ_FAIL("%s case %llu: send queue %zu", what, (unsigned long long)index, send_len);
}

// A cheap fingerprint of everything a frame may legitimately change: "accepted" means it moved.
static uint64_t fingerprint(void) {
    uint64_t h = 1469598103934665603ull;
#define MIX(x) do { const uint8_t *_p = (const uint8_t *)&(x); for (size_t _i = 0; _i < sizeof(x); _i++) h = (h ^ _p[_i]) * 1099511628211ull; } while (0)
    for (int i = 0; i < SST_MAX_PLAYERS; i++) {
        MIX(players[i].active); MIX(players[i].id); MIX(players[i].presence_generation); MIX(players[i].has_pose);
        MIX(players[i].pose_time_ms); MIX(players[i].pose.tick); MIX(players[i].udp_scene); MIX(players[i].scene.room);
    }
    int st = status; MIX(st); MIX(my_id); MIX(in_n); MIX(enemy_n); MIX(motion_n); MIX(anim_n); MIX(prop_n);
    MIX(prop_event_n); MIX(pickup_n); MIX(chest_n); MIX(refresh_done); MIX(world_request); MIX(udp_scene);
    MIX(udp_offered); MIX(udp_token); MIX(have_rtt); MIX(rejected_retry); MIX(udp_ack_at);
    SstRigStats rs = sst_rig_stats(); MIX(rs.received);
    for (int i = 0; i < motion_n; i++) MIX(in_motion[i].sequence);
    for (int i = 0; i < anim_n; i++) MIX(in_anim[i].sequence);
    for (int i = 0; i < prop_event_n; i++) MIX(in_prop_events[i].sequence);
    for (int i = 0; i < prop_n; i++) MIX(in_props[i].sequence);
    for (int i = 0; i < in_n; i++) MIX(in_flags[i].value);
#undef MIX
    return h;
}

static void tcp_case(FuzzRng *r, uint64_t index) {
    uint8_t buf[2048]; uint8_t type; size_t n;
    if (fuzz_chance(r, 8)) { // unknown/foreign type with random bytes
        type = (uint8_t)fuzz_next(r); n = fuzz_below(r, 300);
        for (size_t i = 0; i < n; i++) buf[i] = (uint8_t)fuzz_next(r);
    } else {
        const FuzzSeed *s = &seeds[fuzz_below(r, seed_n)];
        type = s->type; memcpy(buf, s->body, s->n); n = s->n;
        if (!fuzz_chance(r, 12)) n = fuzz_mutate(r, buf, n, fuzz_chance(r, 5) ? sizeof buf : 640);
        if (fuzz_chance(r, 6)) type = seeds[fuzz_below(r, seed_n)].type; // valid body under another type
    }
    if (fuzz_chance(r, 85)) prime();
    uint64_t before = fingerprint();
    uint8_t *exact = fuzz_exact(buf, n);
    on_frame(type, exact, n);
    free(exact);
    stats[type].tried++;
    if (fingerprint() != before) stats[type].accepted++;
    check_invariants("tcp", index);
    if (fuzz_chance(r, 90)) drain(r);
}

// ---- UDP movement path: sealed datagrams (valid magic/token/CRC, rising sequence) carrying
// mutated POSE/MOTION bodies, plus a minority of unsealed/oddly sized datagrams.
static int udp_pair[2] = {-1, -1};
static uint32_t udp_seq;
static unsigned udp_tried, udp_delivered;
static void udp_case(FuzzRng *r, uint64_t index) {
    prime(); udp_offered = true;
    udp_rx_seq = udp_ack_seq = 0; udp_seq = 0; udp_probe = 5;
    for (int i = 0; i < 4; i++) udp_probe_times[i] = sst_now_ms();
    unsigned batch = 1 + fuzz_below(r, 6);
    for (unsigned k = 0; k < batch; k++) {
        uint8_t payload[SST_UDP_MAX + 64], out[SST_UDP_MAX + 64]; size_t n = 0;
        uint8_t type;
        unsigned pick = fuzz_below(r, 10);
        payload[0] = 2; payload[1] = 0; fuzz_put32(payload + 2, 9); fuzz_put32(payload + 6, 99); n = 10;
        if (pick < 4) { // POSE: from, sender epoch, receiver epoch, 36-byte pose
            type = T_POSE; Buf b = {0}; SstPose p = sample_pose(300 + k); put_pose(&b, &p);
            memcpy(payload + n, b.b, b.n); n += b.n;
        } else if (pick < 8) { // MOTION body without the sender prefix
            type = T_MOTION;
            const FuzzSeed *s = NULL;
            for (unsigned i = 0; i < seed_n; i++) if (seeds[i].type == T_MOTION) s = &seeds[i];
            memcpy(payload + n, s->body + 2, s->n - 2); n += s->n - 2;
        } else { // probe acknowledgement
            type = 0; fuzz_put32(payload, 5); n = 4;
        }
        if (fuzz_chance(r, 80)) n = fuzz_mutate(r, payload, n, SST_UDP_MAX - SST_UDP_HEADER);
        if (fuzz_chance(r, 5)) type = (uint8_t)fuzz_next(r);
        size_t len = sst_udp_pack(out, udp_token, ++udp_seq, type, payload, n);
        if (!len || fuzz_chance(r, 15)) { // unsealed or header-corrupted datagrams, edge sizes
            static const size_t sizes[] = {0, 1, 28, 29, 30, 191, 192, 193};
            len = fuzz_chance(r, 50) ? sizes[fuzz_below(r, 8)] : fuzz_below(r, SST_UDP_MAX + 2);
            for (size_t i = 0; i < len; i++) out[i] = (uint8_t)fuzz_next(r);
            if (len >= 20 && fuzz_chance(r, 50)) { memcpy(out, "SSU1", 4); memcpy(out + 4, udp_token, 16); }
        }
        if (send(udp_pair[1], out, len, 0) != (ssize_t)len) FUZZ_FAIL("udp send");
        udp_tried++;
    }
    unsigned before = udp_received;
    udp_read();
    udp_delivered += udp_received - before;
    check_invariants("udp", index);
    if (fuzz_chance(r, 90)) drain(r);
}

// ---- TCP framing: a whole hostile stream through run_connection on a socketpair.
static unsigned stream_frames;
static size_t put_frame(uint8_t *out, size_t cap, uint8_t type, const uint8_t *body, size_t n) {
    if (5 + n > cap) return 0;
    uint32_t len = (uint32_t)n + 1; memcpy(out, &len, 4); out[4] = type; memcpy(out + 5, body, n);
    return 5 + n;
}
static void stream_case(FuzzRng *r) {
    static uint8_t stream[96 * 1024]; size_t at = 0;
    // Most streams start with a valid WELCOME so later frames reach the online parsers.
    if (fuzz_chance(r, 85)) {
        Buf b = {0}; put16(&b, 1); put8(&b, 0);
        at += put_frame(stream + at, sizeof stream - at, T_WELCOME, b.b, b.n);
        b = (Buf){0}; put16(&b, 2); putstr(&b, "friend"); putstr(&b, "");
        at += put_frame(stream + at, sizeof stream - at, T_PLAYER_JOIN, b.b, b.n);
    }
    unsigned frames = 1 + fuzz_below(r, 40);
    for (unsigned f = 0; f < frames; f++) {
        uint8_t buf[2048]; const FuzzSeed *s = &seeds[fuzz_below(r, seed_n)];
        if (s->type == T_PICKUP && fuzz_chance(r, 50)) continue;
        memcpy(buf, s->body, s->n); size_t n = s->n;
        if (fuzz_chance(r, 70)) n = fuzz_mutate(r, buf, n, sizeof buf);
        size_t w = put_frame(stream + at, sizeof stream - at, s->type, buf, n);
        if (!w) break;
        if (fuzz_chance(r, 4)) { // corrupt the length prefix: zero, short, oversized, > MAX_FRAME
            static const uint32_t lens[] = {0, 1, 2, MAX_FRAME, MAX_FRAME + 1, 0xffffffffu, 0x80000000u};
            uint32_t len = lens[fuzz_below(r, 7)]; memcpy(stream + at, &len, 4);
        }
        at += w; stream_frames++;
    }
    if (fuzz_chance(r, 20)) { size_t junk = fuzz_below(r, 64); // trailing partial frame or raw junk
        for (size_t i = 0; i < junk && at < sizeof stream; i++) stream[at++] = (uint8_t)fuzz_next(r); }
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv)) FUZZ_FAIL("socketpair");
    int big = 256 * 1024; setsockopt(sv[1], SOL_SOCKET, SO_SNDBUF, &big, sizeof big);
    setsockopt(sv[0], SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
    sst_socket_nonblock(sv[0]);
    for (size_t sent = 0; sent < at;) {
        ssize_t w = send(sv[1], stream + sent, at - sent, 0);
        if (w <= 0) FUZZ_FAIL("stream send");
        sent += (size_t)w;
    }
    shutdown(sv[1], SHUT_WR);
    cfg.use_udp = false; status = SST_CONNECTING;
    atomic_store(&running, true);
    run_connection(sv[0]); // returns on EOF, a bad frame or a rejection; closes sv[0]
    atomic_store(&running, false);
    close(sv[1]);
    check_invariants("stream", 0);
    drain(r);
}

int main(int argc, char **argv) {
    uint64_t seed_value = argc > 1 ? strtoull(argv[1], NULL, 0) : 0x5375737432303236ull;
    unsigned cases = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : 300000;
    alarm(120); // a hang fails the test instead of stalling make test
    FuzzRng r = {seed_value};
    uint64_t t0 = sst_now_ms();
    build_seeds();
    sst_debug_set_detail(SST_DBG_ENEMY, true); // exercise the debug sinks with hostile ids/stages
    sst_notice_init(&notices);
    sst_props_reset(&prop_state); sst_pickup_reset(&pickup_state);
    for (int i = 0; i < 2; i++) sst_pose_buffer_reset(&pose_buffers[i]);
    if (socketpair(AF_UNIX, SOCK_DGRAM, 0, udp_pair)) FUZZ_FAIL("udp socketpair");
    sst_socket_nonblock(udp_pair[0]); sst_socket_nonblock(udp_pair[1]);
    for (unsigned i = 0; i < cases; i++) {
        udp_sock = udp_pair[0];
        if (i % 8 == 7) udp_case(&r, i);
        else tcp_case(&r, i);
    }
    unsigned streams = cases / 200;
    for (unsigned i = 0; i < streams; i++) stream_case(&r);
    udp_sock = SST_INVALID_SOCKET;
    close(udp_pair[0]); close(udp_pair[1]);

    int bad = 0;
    fprintf(stderr, "fuzz_net seed=0x%llx cases=%u\n", (unsigned long long)seed_value, cases);
    for (unsigned t = 0; t < 256; t++) {
        if (!stats[t].name) continue;
        fprintf(stderr, "  %-11s 0x%02x tried %6u accepted %6u\n", stats[t].name, t, stats[t].tried, stats[t].accepted);
        if (!stats[t].accepted) bad = 1;
    }
    fprintf(stderr, "  UDP datagrams %u delivered/acked %u; streams %u (%u frames)\n", udp_tried, udp_delivered, streams, stream_frames);
    if (!udp_delivered) bad = 1;
    if (bad) FUZZ_FAIL("a seeded message type never reached its accepting path (vacuous fuzz)");
    fprintf(stderr, "fuzz_net OK (%llu ms)\n", (unsigned long long)(sst_now_ms() - t0));
    return 0;
}
