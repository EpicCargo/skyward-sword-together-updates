// Host send-queue bounds: a maximal WORLD_REQUEST replay against a slow reader, and the rate of
// budget-starved POSE spills to TCP. Link the ordinary client LIB except sst_host.c (included here).
#include "../src/sst_host.c"
#include <assert.h>

static const SstScene area = {.stage = "F001r", .room = 1, .layer = 1};
static void setup(Host *h) {
    memset(h, 0, sizeof *h);
    h->udp = SST_INVALID_SOCKET;
    for (unsigned i = 0; i < CONNECTIONS; i++) { h->peer[i].fd = SST_INVALID_SOCKET; }
    for (unsigned i = 0; i < 4; i++) {
        Peer *p = &h->peer[i];
        p->id = i + 1; p->fd = 1; p->scene = area; p->has_pose = true; p->last_pose = sst_now_ms();
        sst_udp_put32(p->pose, 100); p->pose[30] = p->pose[32] = 24; p->pose[34] = 0x20;
        snprintf(p->team, sizeof p->team, "team");
    }
}

typedef struct {
    uint8_t *flag_seen; // one byte per flag-cache key
    unsigned flags, chests, poses, pickups, done, done_cookie, other;
    uint8_t chest_seen[SST_CHESTS]; // copies of each chest index
    unsigned flag_repeats, chest_repeats; // keys/indices delivered more than once
} Seen;
// A slow reader: consume at most `bite` bytes of whole frames from the front of the send queue.
static void read_some(Peer *p, size_t bite, Seen *s) {
    size_t off = 0;
    while (p->tx_n - off >= 5) {
        uint32_t len = rd32(p->tx + off);
        assert(len >= 1 && len <= FRAME_MAX && p->tx_n - off >= 4 + len);
        if (off + 4 + len > bite) break;
        const uint8_t *body = p->tx + off + 5; size_t n = len - 1;
        switch (p->tx[off + 4]) {
        case FLAG: {
            assert(n == 6 && !rd16(body));
            unsigned k = (unsigned)body[2] << 16 | rd16(body + 3);
            assert(k < sizeof ((Host *)0)->flags && body[5] == (uint8_t)(k % 255 + 1));
            if (!s->flag_seen[k]) { s->flag_seen[k] = 1; s->flags++; } else s->flag_repeats++;
            break;
        }
        case CHEST: {
            assert(n == 6 && !rd16(body));
            unsigned i = rd16(body + 2);
            assert(i < SST_CHESTS);
            if (s->chest_seen[i]++) s->chest_repeats++; else s->chests++;
            break;
        }
        case POSE: s->poses++; break;
        case PICKUP: { SstPickupCommit c; assert(sst_pickup_commit_decode(body, n, &c) && c.snapshot); s->pickups++; break; }
        case WORLD_DONE: assert(n == 4); s->done++; s->done_cookie = rd32(body); break;
        default: s->other++; break;
        }
        off += 4 + len;
    }
    memmove(p->tx, p->tx + off, p->tx_n - off); p->tx_n -= off;
}
static void world_request(Host *h, Peer *p, uint32_t cookie) {
    uint8_t b[4]; sst_udp_put32(b, cookie);
    receive_frame(h, p, WORLD_REQUEST, b, sizeof b);
}

// Every flag key, every chest and a full area of pickup receipts: the largest state a host can hold.
// A second tagged request arrives in the middle of the flag replay (a recovery while catching up).
// Before, it queued every chest and receipt at once on top of a half-full queue: the host closed the
// joiner. Now the whole replay is paced by the queue, so nothing is dropped and nothing is lost.
static void maximal_catchup(void) {
    Host *h = calloc(1, sizeof *h); assert(h); setup(h);
    for (unsigned k = 0; k < sizeof h->flags; k++) h->flags[k] = (uint8_t)(k % 255 + 1);
    for (unsigned i = 0; i < SST_CHESTS; i++) h->chests[i] = 2;
    assert(sst_pickup_host_begin(&h->pickups, &area));
    for (unsigned i = 0; i < SST_PICKUPS_PER_AREA; i++) {
        SstPickup p = {.scene = area, .placed_id = (uint16_t)i, .params = 4 | (255u << 10), .item = 4, .sequence = i + 1};
        SstPickupCommit c; assert(sst_pickup_host_claim(&h->pickups, 2, &p, &c) == SST_PICKUP_CLAIM_NEW);
    }
    Peer *joiner = &h->peer[0];
    Seen s = {.flag_seen = calloc(sizeof h->flags, 1)}; assert(s.flag_seen);
    world_request(h, joiner, 1);
    bool second = false; size_t peak = 0;
    for (unsigned rounds = 0; rounds < 1000000 && !(second && s.done); rounds++) {
        assert(!joiner->closing && joiner->tx_n <= TX_MAX);
        if (joiner->tx_n > peak) peak = joiner->tx_n;
        read_some(joiner, 4096, &s);
        if (!second && s.flags > sizeof h->flags / 3) {
            assert(!s.done && s.chests == SST_CHESTS && s.pickups == SST_PICKUPS_PER_AREA && s.poses == 3);
            // Mid-replay recovery request, plus the untagged 1 s refresh that follows it.
            memset(s.flag_seen, 0, sizeof h->flags); memset(s.chest_seen, 0, sizeof s.chest_seen);
            s.flags = s.chests = s.poses = s.pickups = 0;
            world_request(h, joiner, 2);
            receive_frame(h, joiner, WORLD_REQUEST, NULL, 0);
            assert(!joiner->closing && joiner->tx_n <= TX_MAX);
            second = true;
        }
        catchup(h, joiner);
    }
    read_some(joiner, SIZE_MAX, &s);
    assert(!joiner->closing && second);
    assert(s.done == 1 && s.done_cookie == 2); // the superseded cookie is never acknowledged
    assert(s.flags == sizeof h->flags);         // every key after the second request, nothing lost
    assert(s.chests == SST_CHESTS && s.pickups == SST_PICKUPS_PER_AREA && s.poses >= 3);
    assert(peak <= TX_MAX / 2 + CATCHUP_SNAPSHOT_MAX + FRAME_MAX);
    fprintf(stderr, "  maximal replay: %u flags, %u chests, %u receipts; peak queue %zu of %d bytes\n",
            s.flags, s.chests, s.pickups, peak, TX_MAX);
    free(s.flag_seen); free(h);
}

// Valid frames that sit ahead of a replay, so a pass stalls `room` bytes below TX_MAX / 2.
static void fill_queue(Peer *p, size_t room) {
    uint8_t b[400] = {0};
    while (p->tx_n + 5 + sizeof b < TX_MAX / 2 - room) queue(p, PONG, b, sizeof b);
    while (p->tx_n + 5 < TX_MAX / 2 - room) queue(p, PONG, b, 0);
}
static void reset_seen(Seen *s) {
    memset(s->flag_seen, 0, sizeof ((Host *)0)->flags);
    uint8_t *keep = s->flag_seen; memset(s, 0, sizeof *s); s->flag_seen = keep;
}
// The engine drops CHEST/FLAG while it cannot apply them (loading, title) and asks again with an
// untagged WORLD_REQUEST 250 ms after progress resumes; a recovery asks with a tagged one. Either
// can land in the middle of a pass. Everything queued after the request must be the complete set,
// each chest index and flag key once: before, a pass in progress kept its cursor and the indices
// below it (already sent, then discarded by the game) were never replayed, yet WORLD_DONE came.
static void mid_pass_request(bool tagged, bool in_flags) {
    Host *h = calloc(1, sizeof *h); assert(h); setup(h);
    unsigned flag_n = 0;
    for (unsigned k = 0; k < sizeof h->flags; k += 97) { h->flags[k] = (uint8_t)(k % 255 + 1); flag_n++; }
    for (unsigned i = 0; i < SST_CHESTS; i++) h->chests[i] = 2;
    Peer *joiner = &h->peer[0];
    Seen s = {.flag_seen = calloc(sizeof h->flags, 1)}; assert(s.flag_seen);
    // Request 1 stalls part way: in the chest pass, or (with a full chest pass behind it) in the flags.
    fill_queue(joiner, in_flags ? 11 * SST_CHESTS + 400 * 12 : 11 * 100);
    world_request(h, joiner, 1);
    read_some(joiner, SIZE_MAX, &s);
    if (in_flags) {
        assert(s.chests == SST_CHESTS && s.flags > 0 && s.flags < flag_n && !s.done);
    } else {
        assert(s.chests > 1 && s.chests < SST_CHESTS && !s.flags && !s.done);
    }
    // The game discarded all of that. It asks again while the pass is still running.
    reset_seen(&s);
    if (tagged) world_request(h, joiner, 2); else receive_frame(h, joiner, WORLD_REQUEST, NULL, 0);
    for (unsigned rounds = 0; rounds < 100000 && !(s.done && !joiner->chest_left && !joiner->flag_left); rounds++) {
        read_some(joiner, 4096, &s);
        catchup(h, joiner);
    }
    read_some(joiner, SIZE_MAX, &s);
    assert(!joiner->closing && !joiner->chest_left && !joiner->flag_left);
    assert(s.chests == SST_CHESTS && !s.chest_repeats);
    assert(s.flags == flag_n && !s.flag_repeats);
    // Only a tagged request is acknowledged, and only with its own token; an untagged request
    // still lets request 1's marker through once its own flag pass is complete.
    assert(s.done == 1 && s.done_cookie == (tagged ? 2u : 1u));
    free(s.flag_seen); free(h);
}

static unsigned tcp_poses(Peer *to, uint16_t from) {
    unsigned n = 0;
    for (size_t off = 0; off + 5 <= to->tx_n; off += 4 + rd32(to->tx + off))
        if (to->tx[off + 4] == POSE && rd16(to->tx + off + 5) == from) n++;
    return n;
}
// A receiver whose UDP budget is starved gets at most one TCP POSE per sender per
// SST_UDP_POSE_SPILL_MS. Before, every starved UDP pose (30-60 Hz per sender) became a TCP frame.
static void pose_spill_rate(void) {
    Host *h = calloc(1, sizeof *h); assert(h); setup(h);
    uint64_t now = sst_now_ms();
    Peer *to = &h->peer[0];
    to->udp_ready = to->udp_scene_ready = true; to->udp_address.sin_port = htons(1); to->udp_at = now;
    to->udp_budget = (SstUdpBudget){.at = now, .credit = 0, .rate = 1}; // starved
    for (unsigned i = 1; i < 3; i++) h->peer[i].udp_scene_ready = true;
    uint8_t pose[36] = {0}; pose[30] = 24; pose[34] = 0x20;
    for (unsigned round = 0; round < 50; round++)
        for (unsigned i = 1; i < 3; i++) { sst_udp_put32(pose, 200 + round); forward(h, &h->peer[i], POSE, pose, sizeof pose); }
    assert(tcp_poses(to, 2) == 1 && tcp_poses(to, 3) == 1);
    // The reliable 10 Hz TCP copy is not a spill and is never limited here.
    forward_reliable = true; forward(h, &h->peer[1], POSE, pose, sizeof pose); forward_reliable = false;
    assert(tcp_poses(to, 2) == 2);
    usleep((SST_UDP_POSE_SPILL_MS + 20) * 1000);
    to->udp_at = sst_now_ms(); to->udp_budget.at = sst_now_ms();
    for (unsigned round = 0; round < 50; round++)
        for (unsigned i = 1; i < 3; i++) forward(h, &h->peer[i], POSE, pose, sizeof pose);
    assert(tcp_poses(to, 2) == 3 && tcp_poses(to, 3) == 2);
    free(h);
}

// Live FLAG forwards are paced like the replay. A joiner that stops reading with its queue held at
// half by a WORLD_REQUEST replay, while a teammate re-announces thousands of flags (after a host or
// relay restart), was closed for passing TX_MAX. Now the forwards are deferred and merged: the
// joiner stays and, once it reads again, gets every key with its merged value.
static void paced_flag_forwards(void) {
    Host *h = calloc(1, sizeof *h); assert(h); setup(h);
    enum { N = 8000, M = 12000 };
    for (unsigned k = 0; k < N; k++) h->flags[3 * 65536 + k] = (uint8_t)(1 + k % 200);
    Peer *joiner = &h->peer[0], *teammate = &h->peer[1];
    world_request(h, joiner, 7);
    for (unsigned i = 0; i < 4; i++) catchup(h, joiner);
    assert(joiner->tx_n >= TX_MAX / 2 && joiner->flag_left);
    for (unsigned i = 0; i < M; i++) {
        uint8_t b[4] = {4, (uint8_t)i, (uint8_t)(i >> 8), 1};
        receive_frame(h, teammate, FLAG, b, sizeof b);
    }
    uint8_t again[4] = {3, 5, 0, 0x80}; // new bits on a key the replay already sent
    receive_frame(h, teammate, FLAG, again, sizeof again);
    assert(!joiner->closing && joiner->tx_n <= TX_MAX);
    uint8_t *seen = calloc(sizeof h->flags, 1); assert(seen);
    unsigned keys = 0, done = 0;
    for (unsigned rounds = 0; rounds < 100000; rounds++) {
        size_t off = 0;
        while (joiner->tx_n - off >= 5) {
            uint32_t len = rd32(joiner->tx + off); const uint8_t *body = joiner->tx + off + 5;
            if (joiner->tx[off + 4] == FLAG) {
                unsigned k = (unsigned)body[2] << 16 | rd16(body + 3);
                if (!seen[k]) keys++;
                seen[k] = body[5];
            } else if (joiner->tx[off + 4] == WORLD_DONE) done++;
            off += 4 + len;
        }
        joiner->tx_n = 0;
        catchup(h, joiner);
        if (!joiner->tx_n) break;
    }
    assert(!joiner->closing && done == 1);
    assert(keys == N + M);
    assert(seen[3 * 65536 + 5] == (6 | 0x80));
    for (unsigned k = 0; k < sizeof h->flags; k++) assert(seen[k] == h->flags[k]);
    for (unsigned i = 2; i < 4; i++) assert(!h->peer[i].closing); // the other stalled teammates too
    fprintf(stderr, "  %u live FLAG forwards to a stalled reader mid-replay: deferred and merged\n", M);
    free(seen); free(h);
}

int main(void) {
    maximal_catchup();
    for (unsigned m = 0; m < 4; m++) mid_pass_request(m & 1, m & 2);
    pose_spill_rate();
    paced_flag_forwards();
    puts("host catch-up PASS: a maximal world replay with a mid-replay request stays within the send queue and loses nothing; a request mid-pass gets every chest and flag once; starved POSE spills are rate limited per sender");
    return 0;
}
