// Seeded wire fuzz of every embedded-host inbound parser (sst_host.c): receive_frame for all
// client->host types (HELLO, SCENE, POSE, SKEL 0x12, FLAG, WORLD_REQUEST, CHEST, RESYNC, ENEMY,
// MOTION, ENEMY_ANIM 0x35, PICKUP, props 0x32/0x34/0x36, UDP control), the UDP movement path
// (receive_udp over loopback + sst_udp.h) and TCP framing (serve() through sst_host_start).
// Build with the ordinary client LIB except src/sst_host.c (included here).
// Usage: fuzz_host_test [seed] [cases]
#include "../src/sst_host.c"
#include "../src/sst_rig.h"
#include "fuzz_util.h"
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>

static const SstScene area = {.stage = "D100", .room = 2, .layer = 0, .entrance = 1};
#define AUTHED 4 // peer[0..3] joined (ids 1..4); peer[4] is a pending handshake
static FuzzSeed seeds[64];
static unsigned seed_n;
static FuzzStat stats[256];
static uint64_t enemy_key;

static FuzzSeed *seed(uint8_t type, const char *name, const uint8_t *body, size_t n) {
    if (!n || seed_n == sizeof seeds / sizeof seeds[0]) FUZZ_FAIL("seed %s", name);
    FuzzSeed *s = &seeds[seed_n++]; s->type = type; s->name = name; memcpy(s->body, body, n); s->n = n;
    if (!stats[type].name) stats[type].name = name;
    return s;
}
static void seed_packet(uint8_t type, const char *name, const Packet *p) { seed(type, name, p->b, p->n); }
static void p32(Packet *p, uint32_t v) { u16(p, v & 0xffff); u16(p, v >> 16); }
static void pf(Packet *p, float f) { uint32_t v; memcpy(&v, &f, 4); p32(p, v); }
static void pose36(uint8_t out[36], uint32_t tick) {
    Packet p = {0}; p32(&p, tick); pf(&p, 100); pf(&p, 200); pf(&p, -300);
    u16(&p, 0); u16(&p, 1000); u16(&p, 0); u16(&p, 3); pf(&p, 2.5f); u16(&p, 0); u16(&p, 24); u16(&p, 24);
    u8(&p, 0); u8(&p, 0);
    if (p.n != 36) FUZZ_FAIL("pose layout %zu", p.n);
    memcpy(out, p.b, 36);
}
static SstProp sample_prop(SstPropPhase phase, uint32_t sequence) {
    SstProp p = {.scene = area, .key = {.placed_id = 9, .profile = SST_PROP_PROFILE, .room = area.room, .layer = area.layer},
                 .sequence = sequence, .pose_tick = 100, .phase = phase, .matrix = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}};
    if (phase == SST_PROP_THROW) p.velocity[1] = 300;
    return p;
}
static void identity(float m[12]) { memset(m, 0, 48); m[0] = m[5] = m[10] = 1; }
static void build_seeds(void) {
    Packet p;
    enemy_key = sst_world_enemy_key(0x16d, 15, 123);
    p = (Packet){0}; u16(&p, SST_PROTO); str(&p, "joiner"); str(&p, "room"); str(&p, "team");
    for (int i = 0; i < 16; i++) u8(&p, 0xa0 + i);
    seed_packet(HELLO, "HELLO", &p);
    p = (Packet){0}; p32(&p, 0xabcd); seed_packet(PING, "PING", &p);
    p = (Packet){0}; str(&p, area.stage); u8(&p, area.room); u8(&p, area.layer); u8(&p, area.entrance);
    seed_packet(SCENE, "SCENE", &p);
    uint8_t pose[36]; pose36(pose, 120); seed(POSE, "POSE", pose, 36);
    static SstRigFrame frame; frame.tick = 120;
    static const unsigned joints[SST_RIG_CLASSES] = {35, 10, 5, 3};
    for (unsigned c = 0; c < SST_RIG_CLASSES; c++) {
        frame.joint_count[c] = (uint8_t)joints[c]; frame.classes |= (uint8_t)(1u << c);
        for (unsigned j = 0; j < joints[c]; j++) identity(frame.joints[c][j]);
    }
    frame.part_count = 2; identity(frame.part[0]); identity(frame.part[1]); frame.part_mesh[1] = 7;
    uint8_t seg[SST_RIG_SEGMENT_MAX];
    seed(SKEL, "SKEL", seg, sst_rig_encode(&frame, 0, seg, sizeof seg));
    seed(SKEL, "SKEL", seg, sst_rig_encode(&frame, 1, seg, sizeof seg));
    p = (Packet){0}; u8(&p, 0); u16(&p, 4321); u8(&p, 0x10); seed_packet(FLAG, "FLAG", &p);
    p = (Packet){0}; u8(&p, 2); u16(&p, 17); u8(&p, 1); seed_packet(FLAG, "FLAG", &p);
    p = (Packet){0}; p32(&p, 55); seed_packet(WORLD_REQUEST, "WORLD_REQUEST", &p);
    SstChestReward reward = {0}; bool found = false;
    for (unsigned index = 0; index < SST_CHESTS && !found; index++)
        for (unsigned item = 1; item < 200 && !found; item++) {
            reward = (SstChestReward){.index = (uint16_t)index, .item = (uint16_t)item};
            found = sst_chest_valid(&reward);
        }
    if (!found) FUZZ_FAIL("no valid chest");
    p = (Packet){0}; u16(&p, reward.index); u16(&p, reward.item); seed_packet(CHEST, "CHEST", &p);
    seed(RESYNC, "RESYNC", (const uint8_t *)"", 0 + 1)->n = 0;
    p = (Packet){0}; str(&p, area.stage); u8(&p, area.room); u8(&p, area.layer);
    p32(&p, (uint32_t)enemy_key); p32(&p, (uint32_t)(enemy_key >> 32)); p32(&p, 5); u16(&p, 0x16d);
    u16(&p, 2); u16(&p, 6); u8(&p, 0); seed_packet(ENEMY, "ENEMY", &p);
    p = (Packet){0}; str(&p, area.stage); u8(&p, area.room); u8(&p, area.layer);
    p32(&p, (uint32_t)enemy_key); p32(&p, (uint32_t)(enemy_key >> 32)); p32(&p, 6); u16(&p, 0x16d);
    for (int i = 0; i < 3; i++) pf(&p, 10.f * (float)i);
    for (int i = 0; i < 3; i++) u16(&p, 100u * (unsigned)i);
    for (int i = 0; i < 3; i++) pf(&p, 1.f);
    seed_packet(MOTION, "MOTION", &p);
    uint8_t body[256];
    SstEnemyAnim anim = {.scene = area, .key = enemy_key, .sequence = 7, .profile = 0x16d, .state = 0x51,
                         .clip = 0x1000, .state_serial = 1, .clip_serial = 2, .frame = 3, .length = 60,
                         .speed = 30, .rate = 1.07f};
    seed(ANIM, "ANIM", body, sst_anim_encode(&anim, body, sizeof body));
    SstPickup pickup = {.scene = area, .placed_id = 7, .params = 4 | (255u << 10), .item = 4, .sequence = 1};
    seed(PICKUP, "PICKUP", body, sst_pickup_encode(&pickup, body, sizeof body));
    SstProp carry = sample_prop(SST_PROP_CARRY, 1), place = sample_prop(SST_PROP_PLACE, 2);
    seed(PROP, "PROP", body, sst_prop_encode(&carry, body, sizeof body));
    seed(PROPS_ALL, "PROPS_ALL", body, sst_prop_encode(&carry, body, sizeof body));
    seed(PROPS_ALL, "PROPS_ALL", body, sst_prop_encode(&place, body, sizeof body));
    static const SstPropPhase phases[] = {SST_PROP_THROW, SST_PROP_DROP, SST_PROP_BREAK};
    for (unsigned i = 0; i < 3; i++) {
        SstProp e = sample_prop(phases[i], 3 + i);
        seed(PROP_EVENT, "PROP_EVENT", body, sst_prop_event_encode(&e, body, sizeof body));
    }
    p = (Packet){0}; p32(&p, 3); seed_packet(SST_UDP_READY, "UDP_READY", &p);
    p = (Packet){0}; p32(&p, 9); seed_packet(SST_UDP_SCENE, "UDP_SCENE", &p);
}

// ---- host priming: four joined, same-area, same-team peers with fresh poses and a pending one.
static Host *h;
static struct sockaddr_in udp_source; // the fuzzer's UDP socket, used as every peer's UDP address
static bool starve; // a starved UDP budget: POSE/MOTION spill to TCP (motion_spill)
static void prime_peer(Peer *p, uint16_t id) {
    if (p->fd == SST_INVALID_SOCKET) { p->fd = open("/dev/null", O_RDWR); if (p->fd < 0) FUZZ_FAIL("open"); }
    p->id = id; p->closing = false; p->scene = area; p->has_pose = true; p->last_pose = sst_now_ms();
    p->last_rx = p->last_pose; p->last_request = 0; p->chest_left = p->flag_left = p->done_left = 0; p->world_cookie = 0;
    pose36(p->pose, 100); p->pose[34] = SST_MOTION_CAPABLE; // eligible enemy-motion owner
    snprintf(p->name, sizeof p->name, "peer%u", id); snprintf(p->team, sizeof p->team, "team");
    memset(p->session, id, 16);
    p->prop_rate_at = 0; p->prop_carries = p->prop_places = 0; p->motion_accepted_at = 0;
    p->tcp_address.sin_family = AF_INET; p->tcp_address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    p->udp_address = udp_source; p->udp_offered = true; p->udp_ready = true; p->udp_scene_ready = true;
    p->udp_scene = 50 + id; p->udp_at = sst_now_ms(); p->udp_probe = 3; p->udp_probe_at = 0;
    p->udp_rx_seq = p->udp_probe_seq = 0;
    memset(p->udp_token, 0x40 + id, 16);
    memset(&p->udp_budget, 0, sizeof p->udp_budget);
    if (starve) p->udp_budget = (SstUdpBudget){.at = sst_now_ms(), .credit = 0, .rate = 1500};
    p->motion_spill_at = 0; p->motion_spill_key = 0; p->motion_spill_probing = false;
}
static void prime(FuzzRng *r) {
    starve = fuzz_chance(r, 30);
    for (unsigned i = 0; i < AUTHED; i++) prime_peer(&h->peer[i], (uint16_t)(i + 1));
    Peer *pending = &h->peer[AUTHED];
    if (pending->fd == SST_INVALID_SOCKET) pending->fd = open("/dev/null", O_RDWR);
    pending->id = 0; pending->closing = false; memset(pending->session, 0xee, 16);
    snprintf(h->room, sizeof h->room, "room");
    for (unsigned i = 0; i < CONNECTIONS; i++)
        if (fuzz_chance(r, 95)) h->peer[i].tx_n = 0; // sometimes let queues build toward TX_MAX
}

// Every queued frame must be well formed: the relay/client parsers trust the host framing.
static void check_peer_queues(const char *what, uint64_t index) {
    for (unsigned i = 0; i < CONNECTIONS; i++) {
        const Peer *p = &h->peer[i];
        if (p->tx_n > TX_MAX || p->rx_n > sizeof p->rx)
            FUZZ_FAIL("%s case %llu: peer %u tx_n %zu rx_n %zu", what, (unsigned long long)index, i, p->tx_n, p->rx_n);
        size_t at = 0;
        while (at < p->tx_n) {
            if (p->tx_n - at < 5) FUZZ_FAIL("%s case %llu: torn frame in peer %u queue", what, (unsigned long long)index, i);
            uint32_t len = rd32(p->tx + at);
            if (len < 1 || len - 1 > FRAME_MAX || at + 4 + len > p->tx_n)
                FUZZ_FAIL("%s case %llu: peer %u queued frame len %u (type 0x%02x)", what, (unsigned long long)index, i,
                          len, p->tx[at + 4]);
            at += 4 + len;
        }
        if (!memchr(p->name, 0, SST_STR) || !memchr(p->team, 0, SST_STR) || !memchr(p->scene.stage, 0, SST_STR))
            FUZZ_FAIL("%s case %llu: peer %u string unterminated", what, (unsigned long long)index, i);
    }
}
static uint64_t fingerprint(const Peer *from) {
    uint64_t f = 1469598103934665603ull;
#define MIX(x) do { const uint8_t *_p = (const uint8_t *)&(x); for (size_t _i = 0; _i < sizeof(x); _i++) f = (f ^ _p[_i]) * 1099511628211ull; } while (0)
    for (unsigned i = 0; i < CONNECTIONS; i++) MIX(h->peer[i].tx_n);
    MIX(from->id); MIX(from->pose); MIX(from->scene); MIX(from->udp_ready); MIX(from->udp_cookie);
    MIX(from->udp_scene_ready); MIX(from->motion_accepted_at); MIX(from->world_cookie); MIX(from->flag_at); MIX(from->flag_left); MIX(from->chest_left); MIX(from->last_request);
#undef MIX
    return f;
}

static void tcp_case(FuzzRng *r, uint64_t index) {
    uint8_t buf[FRAME_MAX]; uint8_t type; size_t n;
    if (fuzz_chance(r, 8)) {
        type = (uint8_t)fuzz_next(r); n = fuzz_below(r, FRAME_MAX);
        for (size_t i = 0; i < n; i++) buf[i] = (uint8_t)fuzz_next(r);
    } else {
        const FuzzSeed *s = &seeds[fuzz_below(r, seed_n)];
        type = s->type; memcpy(buf, s->body, s->n); n = s->n;
        // serve() delivers at most FRAME_MAX-1 body bytes (length includes the type byte).
        if (!fuzz_chance(r, 12)) n = fuzz_mutate(r, buf, n, FRAME_MAX - 1);
        if (fuzz_chance(r, 6)) type = seeds[fuzz_below(r, seed_n)].type;
    }
    if (fuzz_chance(r, 90)) prime(r);
    Peer *from = type == HELLO && fuzz_chance(r, 80) ? &h->peer[AUTHED] : &h->peer[fuzz_below(r, AUTHED)];
    if (from->fd == SST_INVALID_SOCKET || from->closing) prime(r);
    if (type == HELLO && fuzz_chance(r, 70)) h->peer[AUTHED - 1].id = 0; // a free seat, so a join can succeed
    uint64_t before = fingerprint(from);
    uint8_t *exact = fuzz_exact(buf, n);
    forward_reliable = fuzz_chance(r, 50);
    receive_frame(h, from, type, exact, n);
    forward_reliable = false;
    free(exact);
    stats[type].tried++;
    if (!from->closing && fingerprint(from) != before) stats[type].accepted++;
    check_peer_queues("tcp", index);
}

// ---- UDP: real loopback datagrams into receive_udp, sealed per peer token with a rising sequence.
static SstSocket udp_tx = SST_INVALID_SOCKET;
static unsigned udp_tried, udp_accepted;
static void udp_drain_replies(void) {
    uint8_t b[512];
    while (recv(udp_tx, b, sizeof b, MSG_DONTWAIT) > 0) {}
}
static void udp_case(FuzzRng *r, uint64_t index) {
    prime(r);
    uint32_t seq[AUTHED] = {0};
    unsigned batch = 1 + fuzz_below(r, 6);
    for (unsigned k = 0; k < batch; k++) {
        unsigned who = fuzz_below(r, AUTHED); Peer *p = &h->peer[who];
        uint8_t payload[SST_UDP_MAX + 64], out[SST_UDP_MAX + 64]; size_t n; uint8_t type;
        unsigned pick = fuzz_below(r, 10);
        fuzz_put32(payload, p->udp_scene); n = 4;
        if (pick < 4) { type = POSE; pose36(payload + 4, 200 + k); n += 36; }
        else if (pick < 8) {
            type = MOTION;
            for (unsigned i = 0; i < seed_n; i++)
                if (seeds[i].type == MOTION) { memcpy(payload + 4, seeds[i].body, seeds[i].n); n = 4 + seeds[i].n; }
        } else { type = 0; fuzz_put32(payload, 1 + k); n = 4; } // probe
        if (fuzz_chance(r, 80)) n = fuzz_mutate(r, payload, n, SST_UDP_MAX - SST_UDP_HEADER);
        if (fuzz_chance(r, 5)) type = (uint8_t)fuzz_next(r);
        size_t len = sst_udp_pack(out, p->udp_token, ++seq[who], type, payload, n);
        if (!len || fuzz_chance(r, 15)) {
            static const size_t sizes[] = {0, 1, 28, 29, 30, 191, 192, 193};
            len = fuzz_chance(r, 50) ? sizes[fuzz_below(r, 8)] : fuzz_below(r, SST_UDP_MAX + 2);
            for (size_t i = 0; i < len; i++) out[i] = (uint8_t)fuzz_next(r);
            if (len >= 20 && fuzz_chance(r, 50)) { memcpy(out, "SSU1", 4); memcpy(out + 4, p->udp_token, 16); }
        }
        struct sockaddr_in to; SstSocklen tl = sizeof to; getsockname(h->udp, (void *)&to, &tl);
        if (sendto(udp_tx, out, len, 0, (void *)&to, sizeof to) != (ssize_t)len) FUZZ_FAIL("udp sendto");
        udp_tried++;
    }
    // Loopback delivery is synchronous on Linux, but wait briefly for the datagrams to be readable.
    SstPoll pf = {h->udp, POLLIN, 0}; sst_socket_poll(&pf, 1, 50);
    uint32_t before = 0;
    for (unsigned i = 0; i < AUTHED; i++) before += h->peer[i].udp_rx_seq + h->peer[i].udp_probe_seq;
    receive_udp(h);
    uint32_t after = 0;
    for (unsigned i = 0; i < AUTHED; i++) after += h->peer[i].udp_rx_seq + h->peer[i].udp_probe_seq;
    if (after != before) udp_accepted++;
    check_peer_queues("udp", index);
    udp_drain_replies();
}

// ---- TCP framing through the real listener thread: a hostile byte stream per connection.
static unsigned stream_frames;
static void stream_case(FuzzRng *r, uint16_t port, unsigned index) {
    static uint8_t stream[64 * 1024]; size_t at = 0;
    if (fuzz_chance(r, 85)) { // a valid join first, with a per-stream session
        Packet p = {0}; u16(&p, SST_PROTO); str(&p, "streamer"); str(&p, "room"); str(&p, "");
        for (int i = 0; i < 16; i++) u8(&p, (uint8_t)(index >> (i % 4 * 8)) ^ (uint8_t)i);
        uint32_t len = (uint32_t)p.n + 1; memcpy(stream, &len, 4); stream[4] = HELLO; memcpy(stream + 5, p.b, p.n);
        at = 5 + p.n;
    }
    unsigned frames = 1 + fuzz_below(r, 30);
    for (unsigned f = 0; f < frames; f++) {
        uint8_t buf[FRAME_MAX]; const FuzzSeed *s = &seeds[fuzz_below(r, seed_n)];
        memcpy(buf, s->body, s->n); size_t n = s->n;
        if (fuzz_chance(r, 70)) n = fuzz_mutate(r, buf, n, FRAME_MAX - 1);
        if (at + 5 + n > sizeof stream) break;
        uint32_t len = (uint32_t)n + 1;
        if (fuzz_chance(r, 4)) { static const uint32_t lens[] = {0, 1, FRAME_MAX, FRAME_MAX + 1, 0xffffffffu, 0x80000000u};
            len = lens[fuzz_below(r, 6)]; }
        memcpy(stream + at, &len, 4); stream[at + 4] = s->type; memcpy(stream + at + 5, buf, n);
        at += 5 + n; stream_frames++;
    }
    if (fuzz_chance(r, 20)) for (size_t i = 0, junk = fuzz_below(r, 64); i < junk && at < sizeof stream; i++)
        stream[at++] = (uint8_t)fuzz_next(r);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port)}; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (void *)&a, sizeof a)) FUZZ_FAIL("stream connect");
    for (size_t sent = 0; sent < at;) {
        ssize_t w = send(fd, stream + sent, at - sent, MSG_NOSIGNAL);
        if (w <= 0) break; // the host may already have refused and closed us
        sent += (size_t)w;
    }
    shutdown(fd, SHUT_WR);
    // The host closes after EOF, a refusal or a bad length; reading to EOF proves it did not hang.
    uint8_t sink[4096]; uint64_t end = sst_now_ms() + 3000;
    for (;;) {
        SstPoll pf = {fd, POLLIN, 0};
        if (sst_socket_poll(&pf, 1, 100) > 0) { ssize_t got = recv(fd, sink, sizeof sink, 0); if (got <= 0) break; }
        if (sst_now_ms() > end) FUZZ_FAIL("stream %u: host did not close the connection", index);
    }
    close(fd);
}

int main(int argc, char **argv) {
    uint64_t seed_value = argc > 1 ? strtoull(argv[1], NULL, 0) : 0x5375737432303236ull;
    unsigned cases = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : 200000;
    alarm(120);
    FuzzRng r = {seed_value};
    uint64_t t0 = sst_now_ms();
    build_seeds();
    h = calloc(1, sizeof *h);
    if (!h) FUZZ_FAIL("calloc host");
    for (unsigned i = 0; i < CONNECTIONS; i++) h->peer[i].fd = SST_INVALID_SOCKET;
    h->next_id = 100;
    sst_pickup_host_reset(&h->pickups);
    // Loopback UDP: the host socket and a fuzzer socket that every peer claims as its UDP address.
    h->udp = socket(AF_INET, SOCK_DGRAM, 0); udp_tx = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET}; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(h->udp, (void *)&a, sizeof a) || bind(udp_tx, (void *)&a, sizeof a)) FUZZ_FAIL("udp bind");
    SstSocklen al = sizeof udp_source; getsockname(udp_tx, (void *)&udp_source, &al);
    sst_socket_nonblock(h->udp); sst_socket_nonblock(udp_tx);
    for (unsigned i = 0; i < cases; i++) {
        if (i % 8 == 7) udp_case(&r, i);
        else tcp_case(&r, i);
    }
    for (unsigned i = 0; i < CONNECTIONS; i++) if (h->peer[i].fd != SST_INVALID_SOCKET) close(h->peer[i].fd);
    close(h->udp); close(udp_tx); free(h);

    char why[160];
    if (!sst_host_start(0, "room", why, sizeof why)) FUZZ_FAIL("sst_host_start: %s", why);
    unsigned streams = 300;
    for (unsigned i = 0; i < streams; i++) stream_case(&r, sst_host_port(), i);
    sst_host_stop();

    int bad = 0;
    fprintf(stderr, "fuzz_host seed=0x%llx cases=%u\n", (unsigned long long)seed_value, cases);
    for (unsigned t = 0; t < 256; t++) {
        if (!stats[t].name) continue;
        fprintf(stderr, "  %-13s 0x%02x tried %6u accepted %6u\n", stats[t].name, t, stats[t].tried, stats[t].accepted);
        if (!stats[t].accepted) bad = 1;
    }
    fprintf(stderr, "  UDP datagrams %u (batches accepted %u); streams %u (%u frames)\n", udp_tried, udp_accepted, streams, stream_frames);
    if (!udp_accepted) bad = 1;
    if (bad) FUZZ_FAIL("a seeded message type never reached its accepting path (vacuous fuzz)");
    fprintf(stderr, "fuzz_host OK (%llu ms)\n", (unsigned long long)(sst_now_ms() - t0));
    return 0;
}
