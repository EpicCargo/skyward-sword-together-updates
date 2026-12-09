// A peer that stops reading (frozen game, stalled link) overflows its bounded host send queue.
// The host releases that connection: LEAVE reaches the others, the frozen peer finds an orderly
// close after its buffered frames, and the slot admits a new player. Loopback only. On loopback
// the kernel absorbs the pending queue, so this does not cover a link whose kernel buffers stay
// full; there the host still waits for its 30 s receive timeout.
#include "sst_test.h"
#include "../src/sst_host.h"
#include <netinet/tcp.h>

static size_t put_scene(uint8_t *b, const char *stage, uint8_t room, uint8_t layer) {
    size_t n = put_str(b, stage); b[n++] = room; b[n++] = layer; b[n++] = 0; return n;
}
static bool join(RawPeer *p, uint16_t port, uint8_t session, int rcvbuf, uint16_t *id) {
    memset(p, 0, sizeof *p);
    p->fd = socket(AF_INET, SOCK_STREAM, 0);
    if (rcvbuf) setsockopt(p->fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof rcvbuf);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port)};
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(p->fd, (void *)&a, sizeof a)) return false;
    if (!raw_hello(p, SST_PROTO, "p", "room", "", session)) return false;
    uint8_t body[64]; size_t n = 0;
    if (raw_expect(p, 0x02, body, sizeof body, &n, 2000) != 0x02) return false;
    *id = (uint16_t)(body[0] | body[1] << 8);
    return true;
}
static void drain(RawPeer *p, uint16_t left, bool *saw_leave) {
    uint8_t body[1100]; size_t n;
    int t;
    while ((t = raw_read(p, body, sizeof body, &n, 1)) >= 0)
        if (t == 0x04 && n == 2 && (body[0] | body[1] << 8) == left) *saw_leave = true;
}

static void stalled_reader_is_released(void) {
    char why[160];
    CHECK(sst_host_start(0, "room", why, sizeof why));
    uint16_t port = sst_host_port();
    RawPeer frozen, spammer, observer; uint16_t frozen_id = 0, spammer_id = 0, observer_id = 0;
    CHECK(join(&frozen, port, 1, 4096, &frozen_id));
    CHECK(join(&spammer, port, 2, 0, &spammer_id));
    CHECK(join(&observer, port, 3, 0, &observer_id));
    uint8_t b[64]; size_t n = put_scene(b, "F001r", 1, 1);
    CHECK(raw_send(&frozen, 0x10, b, n));
    CHECK(raw_send(&spammer, 0x10, b, n));
    n = put_scene(b, "F000", 0, 0); // the observer is elsewhere: it sees LEAVE, not the burst
    CHECK(raw_send(&observer, 0x10, b, n));
    sleep_ms(100);
    // Regular-enemy events are live, area-scoped and uncached: the host forwards each one.
    uint8_t e[64]; size_t en = put_str(e, "F001r"); e[en++] = 1; e[en++] = 1;
    size_t fixed = en; uint8_t burst[1 << 16]; size_t bn = 0; unsigned sent = 0;
    uint64_t start = sst_now_ms(); bool released = false, saw_leave = false;
    while (!saw_leave && sst_now_ms() - start < 8000) {
        en = fixed; memset(e + en, 0, 19); uint32_t seq = ++sent; memcpy(e + en + 8, &seq, 4);
        e[en + 12] = 0x7e; e[en + 13] = 0x01; e[en + 16] = 10; en += 19;
        uint32_t len = (uint32_t)en + 1;
        memcpy(burst + bn, &len, 4); burst[bn + 4] = 0x30; memcpy(burst + bn + 5, e, en); bn += en + 5;
        if (bn > sizeof burst - 64) {
            if (send(spammer.fd, burst, bn, MSG_NOSIGNAL) != (ssize_t)bn) break;
            bn = 0;
            drain(&observer, frozen_id, &saw_leave);
            RawPeer *s = &spammer; uint8_t junk[4096]; while (recv(s->fd, junk, sizeof junk, MSG_DONTWAIT) > 0) {}
        }
    }
    uint64_t took = sst_now_ms() - start;
    fprintf(stderr, "  frozen peer released after %u events, %llu ms\n", sent, (unsigned long long)took);
    released = saw_leave;
    CHECK(released);
    CHECK(took < 5000);
    // The frozen peer finds the host's closure after its buffered frames.
    size_t got = 0; uint8_t junk[65536]; bool eof = false; int last_type = -1;
    for (uint64_t until = sst_now_ms() + 3000; sst_now_ms() < until;) {
        SstPoll pf = {frozen.fd, POLLIN, 0};
        if (sst_socket_poll(&pf, 1, 100) <= 0) continue;
        ssize_t r = recv(frozen.fd, junk, sizeof junk, 0);
        if (r <= 0) { eof = true; break; }
        if (r > 5) last_type = junk[4];
        got += (size_t)r;
    }
    fprintf(stderr, "  frozen peer drained %zu bytes, closed %d\n", got, eof);
    (void)last_type;
    CHECK(eof);
    // The freed slot admits a new player immediately (session would otherwise stay full).
    RawPeer late; uint16_t late_id = 0;
    CHECK(join(&late, port, 4, 0, &late_id) && late_id && late_id != frozen_id);
    raw_close(&late);
    raw_close(&frozen); raw_close(&spammer); raw_close(&observer);
    sst_host_stop();
}

int main(void) {
    setvbuf(stderr, NULL, _IONBF, 0);
    setenv("SST_HOST_BIND", "127.0.0.1", 1);
    RUN(stalled_reader_is_released);
    TEST_EXIT();
}
