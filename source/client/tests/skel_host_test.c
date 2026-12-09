// Host forwarding of the optional streamed skeleton (SKEL 0x12): area scoping like POSE
// (stage/room/layer), nothing before the sender's first pose in an area, size limits without
// closing the sender, no delivery to a rejected other-team joiner, and backpressure that drops
// skeletons long before reliable frames. Real embedded host, raw protocol peers, loopback only.
#include "sst_test.h"
#include "../src/sst_host.h"
#include "../src/sst_rig.h"
#include <netinet/tcp.h>
#include <signal.h>

enum { HELLO = 1, WELCOME = 2, LEAVE = 4, HOST_ERROR = 5, PING = 6, PONG = 7, SCENE = 0x10, POSE = 0x11, SKEL = 0x12, FLAG = 0x20 };

static bool join(RawPeer *p, uint16_t port, uint8_t session, int rcvbuf, const char *team, uint16_t *id) {
    memset(p, 0, sizeof *p);
    p->fd = socket(AF_INET, SOCK_STREAM, 0);
    if (rcvbuf) setsockopt(p->fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof rcvbuf);
    int one = 1; setsockopt(p->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port)};
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(p->fd, (void *)&a, sizeof a)) return false;
    if (!raw_hello(p, SST_PROTO, "p", "room", team, session)) return false;
    uint8_t body[1100]; size_t n = 0;
    int t = raw_expect(p, WELCOME, body, sizeof body, &n, 2000);
    if (t != WELCOME) return false;
    *id = (uint16_t)(body[0] | body[1] << 8);
    return true;
}
static void scene(RawPeer *p, const char *stage, uint8_t room, uint8_t layer) {
    uint8_t b[64]; size_t n = put_str(b, stage); b[n++] = room; b[n++] = layer; b[n++] = 0;
    raw_send(p, SCENE, b, n);
}
static void pose(RawPeer *p, uint32_t tick) {
    uint8_t b[36] = {0}; memcpy(b, &tick, 4); b[30] = 24; b[32] = 24;
    raw_send(p, POSE, b, sizeof b);
}
// A skeleton-shaped body of n bytes; byte 1..4 carry a marker so deliveries can be matched.
static void skel(RawPeer *p, size_t n, uint32_t marker) {
    uint8_t b[SST_RIG_SEGMENT_MAX + 8] = {2};
    for (size_t i = 5; i < n; i++) b[i] = (uint8_t)(i * 7 + marker);
    if (n >= 5) memcpy(b + 1, &marker, 4);
    raw_send(p, SKEL, b, n);
}
// Round trip through the host: every frame the sender sent before is processed when the PONG
// arrives, and forwards triggered by it are queued ahead of anything queued later.
static bool barrier(RawPeer *p, uint32_t token) {
    uint8_t b[4]; memcpy(b, &token, 4); raw_send(p, PING, b, 4);
    uint8_t body[1100]; size_t n;
    for (int t; (t = raw_read(p, body, sizeof body, &n, 2000)) >= 0;)
        if (t == PONG && n == 4 && !memcmp(body, &token, 4)) return true;
    return false;
}
typedef struct { unsigned skel, flags; uint32_t markers[16]; size_t sizes[16]; bool eof; } Seen;
static Seen drain(RawPeer *p, int ms) {
    Seen s = {0};
    uint8_t body[1100]; size_t n;
    for (int t; (t = raw_read(p, body, sizeof body, &n, ms)) >= 0;) {
        if (t == SKEL) {
            if (s.skel < 16) { s.sizes[s.skel] = n; if (n >= 7) memcpy(&s.markers[s.skel], body + 3, 4); }
            s.skel++;
        }
        if (t == FLAG) s.flags++;
    }
    return s;
}

static void skel_follows_pose_scope(void) {
    char why[160];
    CHECK(sst_host_start(0, "room", why, sizeof why));
    uint16_t port = sst_host_port();
    // Four players fill a session; the fourth checks layer, then stage boundaries.
    RawPeer a, same, room, other, intruder;
    uint16_t ida = 0, idb = 0, idc = 0, idd = 0, idx = 0;
    CHECK(join(&a, port, 1, 0, "", &ida));
    // Another team is refused outright, so it can never see a skeleton.
    CHECK(!join(&intruder, port, 6, 0, "intruder", &idx));
    CHECK(join(&same, port, 2, 0, "", &idb));
    CHECK(join(&room, port, 3, 0, "", &idc));
    CHECK(join(&other, port, 4, 0, "", &idd));
    scene(&same, "F001r", 1, 1); scene(&room, "F001r", 2, 1); scene(&other, "F001r", 1, 2);
    CHECK(barrier(&same, 1) && barrier(&room, 1) && barrier(&other, 1));

    // Before its first pose in the area the sender's skeletons go nowhere.
    scene(&a, "F001r", 1, 1);
    skel(&a, 497, 100);
    CHECK(barrier(&a, 2));
    Seen s = drain(&same, 150);
    CHECK(s.skel == 0);
    // After the pose: forwarded intact to the same stage/room/layer only, at both size limits.
    pose(&a, 1);
    skel(&a, 7, 101); skel(&a, 497, 102); skel(&a, SST_RIG_SEGMENT_MAX, 103);
    skel(&a, 6, 104); skel(&a, SST_RIG_SEGMENT_MAX + 1, 105); skel(&a, 0, 106); // dropped, sender kept
    CHECK(barrier(&a, 3));
    s = drain(&same, 200);
    CHECK(s.skel == 3);
    CHECK(s.sizes[0] == 2 + 7 && s.markers[0] == 101);
    CHECK(s.sizes[1] == 2 + 497 && s.markers[1] == 102);
    CHECK(s.sizes[2] == 2 + SST_RIG_SEGMENT_MAX && s.markers[2] == 103);
    CHECK(drain(&room, 100).skel == 0 && drain(&other, 100).skel == 0);
    scene(&other, "D100", 1, 1); CHECK(barrier(&other, 2)); // same room/layer numbers, other stage
    skel(&a, 497, 110); CHECK(barrier(&a, 8));
    CHECK(drain(&same, 200).skel == 1 && drain(&other, 100).skel == 0);
    CHECK(raw_send(&a, PING, (const uint8_t *)"pong", 4) && raw_expect(&a, PONG, NULL, 0, NULL, 1000) == PONG);

    // Moving rooms: the old area stops at the SCENE, the new one starts at the next pose.
    scene(&a, "F001r", 2, 1);
    skel(&a, 497, 200);
    CHECK(barrier(&a, 4));
    CHECK(drain(&room, 150).skel == 0);
    pose(&a, 2); skel(&a, 497, 201);
    CHECK(barrier(&a, 5));
    s = drain(&room, 200);
    CHECK(s.skel == 1 && s.markers[0] == 201);
    CHECK(drain(&same, 100).skel == 0 && drain(&other, 100).skel == 0);
    // The receiver's own move is honored from its SCENE on.
    scene(&same, "F001r", 2, 1); CHECK(barrier(&same, 6));
    skel(&a, 497, 202); CHECK(barrier(&a, 7));
    s = drain(&same, 200);
    CHECK(s.skel == 1 && s.markers[0] == 202);
    raw_close(&a); raw_close(&same); raw_close(&room); raw_close(&other); raw_close(&intruder);
    sst_host_stop();
}

// A reader whose link stalls: replaceable skeletons stop queueing at a quarter of the host's
// send queue, so a skeleton flood can neither delay nor evict reliable progress frames and
// does not get the reader released for overflow.
static void skel_dropped_before_reliable(void) {
    char why[160];
    CHECK(sst_host_start(0, "room", why, sizeof why));
    uint16_t port = sst_host_port();
    RawPeer sender, frozen, observer; uint16_t ids = 0, idf = 0, ido = 0;
    CHECK(join(&sender, port, 1, 0, "", &ids));
    CHECK(join(&frozen, port, 2, 4096, "", &idf));
    CHECK(join(&observer, port, 3, 0, "", &ido));
    scene(&frozen, "F001r", 1, 1); scene(&observer, "F001r", 1, 1); scene(&sender, "F001r", 1, 1);
    CHECK(barrier(&frozen, 1) && barrier(&observer, 1));
    pose(&sender, 1);
    CHECK(barrier(&sender, 1));
    enum { FLAGS = 2000, PER_FLAG = 30 };
    uint8_t burst[1 << 16]; size_t bn = 0;
    unsigned skels = 0, flags = 0; bool saw_leave = false, sender_ok = true;
    Seen o = {0}; // the observer reads continuously and receives every skeleton and every flag
    uint8_t body[SST_RIG_SEGMENT_MAX] = {2};
    uint64_t start = sst_now_ms();
    while (flags < FLAGS && sender_ok && sst_now_ms() - start < 20000) {
        for (int k = 0; k < PER_FLAG; k++) {
            uint32_t len = sizeof body + 1; memcpy(burst + bn, &len, 4); burst[bn + 4] = SKEL;
            memcpy(burst + bn + 5, body, sizeof body); bn += 5 + sizeof body; skels++;
        }
        uint8_t f[4] = {3, (uint8_t)flags, (uint8_t)(flags >> 8), 1}; flags++;
        uint32_t len = 5; memcpy(burst + bn, &len, 4); burst[bn + 4] = FLAG; memcpy(burst + bn + 5, f, 4); bn += 9;
        if (bn > sizeof burst - (PER_FLAG + 2) * (SST_RIG_SEGMENT_MAX + 5) || flags == FLAGS) {
            sender_ok = send(sender.fd, burst, bn, MSG_NOSIGNAL) == (ssize_t)bn;
            bn = 0;
            uint8_t b[1100]; size_t n;
            for (int t; (t = raw_read(&observer, b, sizeof b, &n, 1)) >= 0;)
                if (t == LEAVE && n == 2 && (b[0] | b[1] << 8) == idf) saw_leave = true;
                else if (t == SKEL) o.skel++;
                else if (t == FLAG) o.flags++;
        }
    }
    CHECK(sender_ok && flags == FLAGS);
    CHECK(barrier(&sender, 2));
    for (uint64_t until = sst_now_ms() + 5000; sst_now_ms() < until && (o.skel < skels || o.flags < flags);) {
        Seen more = drain(&observer, 50);
        o.skel += more.skel; o.flags += more.flags;
    }
    // Now the frozen reader catches up: every flag, far from every skeleton, still connected.
    Seen fz = {0};
    for (uint64_t until = sst_now_ms() + 8000; sst_now_ms() < until && fz.flags < flags;) {
        Seen more = drain(&frozen, 100);
        fz.skel += more.skel; fz.flags += more.flags;
    }
    fprintf(stderr, "  sent %u skeletons + %u flags; observer got %u/%u, stalled reader got %u/%u\n",
            skels, flags, o.skel, o.flags, fz.skel, fz.flags);
    CHECK(!saw_leave);
    CHECK(o.flags == flags && o.skel == skels);
    CHECK(fz.flags == flags);
    CHECK(fz.skel < skels);
    CHECK(barrier(&frozen, 9)); // the stalled reader was not released
    raw_close(&sender); raw_close(&frozen); raw_close(&observer);
    sst_host_stop();
}

// The client's own sender: once its socket backs up, skeletons are skipped while reliable
// frames still queue. A fake host completes the handshake and then never reads.
static void client_skel_yields_to_reliable(void) {
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    int small = 4096; setsockopt(listener, SOL_SOCKET, SO_RCVBUF, &small, sizeof small);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    CHECK(!bind(listener, (void *)&a, sizeof a) && !listen(listener, 1));
    socklen_t len = sizeof a; getsockname(listener, (void *)&a, &len);
    SstConfig c = {.port = ntohs(a.sin_port), .auto_reconnect = false};
    snprintf(c.host, sizeof c.host, "127.0.0.1"); snprintf(c.name, sizeof c.name, "tester"); snprintf(c.room, sizeof c.room, "room");
    sst_net_start(&c);
    RawPeer host = {0};
    host.fd = accept(listener, NULL, NULL);
    CHECK(host.fd >= 0);
    CHECK(raw_expect(&host, HELLO, NULL, 0, NULL, 2000) == HELLO);
    uint8_t welcome[3] = {7, 0, 0};
    CHECK(raw_send(&host, WELCOME, welcome, sizeof welcome));
    CHECK(WAIT_UNTIL(sst_net_status(NULL, 0) == SST_ONLINE, 2000));
    uint8_t body[SST_RIG_SEGMENT_MAX] = {2};
    // Fill the kernel buffers with skeletons until the client queue holds back.
    unsigned rounds = 0;
    for (uint64_t until = sst_now_ms() + 10000; sst_now_ms() < until; rounds++) {
        for (int k = 0; k < 256; k++) sst_net_send_skeleton(body, sizeof body);
        sleep_ms(20); // the network thread writes whatever the kernel still takes
        if (sst_net_stats().queued_bytes < 16 * 1024 - sizeof body) continue;
        sleep_ms(100); // settled only if it is still backed up afterwards
        if (sst_net_stats().queued_bytes >= 16 * 1024 - sizeof body) break;
    }
    uint64_t q0 = sst_net_stats().queued_bytes;
    fprintf(stderr, "  client queue backed up at %llu bytes after %u rounds\n", (unsigned long long)q0, rounds);
    CHECK(q0 >= 16 * 1024 - sizeof body - 5 && q0 < 16 * 1024 + sizeof body + 5);
    for (int k = 0; k < 200; k++) sst_net_send_skeleton(body, sizeof body);
    uint64_t q1 = sst_net_stats().queued_bytes;
    CHECK(q1 <= q0 + 64); // nothing but the client's own keepalive may queue
    for (int k = 0; k < 200; k++) sst_net_send_flag(3, (uint16_t)k, 1);
    uint64_t q2 = sst_net_stats().queued_bytes;
    CHECK(q2 >= q1 + 200 * 9); // reliable progress still queues past the skeleton threshold
    for (int k = 0; k < 200; k++) sst_net_send_skeleton(body, sizeof body);
    CHECK(sst_net_stats().queued_bytes <= q2 + 64);
    CHECK(sst_net_status(NULL, 0) == SST_ONLINE);
    sst_net_stop();
    raw_close(&host);
    close(listener);
}

int main(void) {
    setvbuf(stderr, NULL, _IONBF, 0);
    signal(SIGPIPE, SIG_IGN);
    setenv("SST_HOST_BIND", "127.0.0.1", 1);
    RUN(skel_follows_pose_scope);
    RUN(skel_dropped_before_reliable);
    RUN(client_skel_yields_to_reliable);
    TEST_EXIT();
}
