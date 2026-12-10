// SPDX-License-Identifier: MIT
// Embedded-host forwarding of optional ENEMY_ANIM 0x35, without listeners or sockets.
// Build with the ordinary client LIB except src/sst_host.c (included here).
#include "../src/sst_host.c"
#include <assert.h>

static const SstScene area = {.stage = "D100", .room = 2, .layer = 0, .entrance = 1};
static SstEnemyAnim sample(void) {
    return (SstEnemyAnim){.scene = area, .key = sst_world_enemy_key(0x16d, 15, 123), .sequence = 1,
                          .profile = 0x16d, .state = 0x51, .clip = 0x1000, .frame = 3, .length = 60, .speed = 30,
                          .rate = 1.07f};
}
static void setup(Host *h) {
    memset(h, 0, sizeof *h);
    for (unsigned i = 0; i < CONNECTIONS; i++) h->peer[i].fd = SST_INVALID_SOCKET;
    for (unsigned i = 0; i < 4; i++) {
        Peer *p = &h->peer[i]; p->fd = 1; p->id = i + 1; p->scene = area; p->has_pose = true;
        p->last_pose = sst_now_ms(); sst_udp_put32(p->pose, 100); p->pose[30] = 24; p->pose[32] = 24;
        p->pose[34] = SST_MOTION_CAPABLE;
        snprintf(p->team, sizeof p->team, "team");
    }
    h->peer[2].scene.room = 3;
    snprintf(h->peer[3].team, sizeof h->peer[3].team, "other");
}
static void send_from(Host *h, unsigned peer, const SstEnemyAnim *a) {
    uint8_t body[SST_ANIM_WIRE_MAX]; size_t n = sst_anim_encode(a, body, sizeof body); assert(n);
    receive_frame(h, &h->peer[peer], ANIM, body, n);
}
int main(void) {
    Host *h = malloc(sizeof *h); assert(h);
    SstEnemyAnim a = sample(), d;
    setup(h); send_from(h, 0, &a);
    Peer *to = &h->peer[1];
    assert(to->tx_n && to->tx[4] == SST_ANIM_TYPE && rd16(to->tx + 5) == 1);
    assert(sst_anim_decode(to->tx + 7, to->tx_n - 7, &d) && d.clip == 0x1000 && d.frame == 3 && d.rate == 1.07f);
    assert(!h->peer[2].tx_n && !h->peer[3].tx_n);          // exact area and team only
    assert(!h->peer[0].closing);
    // Only the elected motion owner (lowest eligible ID) may stream.
    setup(h); send_from(h, 1, &a); assert(!h->peer[0].tx_n && !h->peer[2].tx_n);
    setup(h); h->peer[0].pose[34] = 0x40; send_from(h, 1, &a); assert(h->peer[0].tx_n); // owner in an event
    setup(h); h->peer[0].pose[34] = 0x40; send_from(h, 0, &a); assert(!h->peer[1].tx_n);
    setup(h); h->peer[0].last_pose = sst_now_ms() - 5000; send_from(h, 0, &a); assert(!h->peer[1].tx_n);
    // The sample must describe the sender's own area.
    setup(h); a.scene.room = 3; send_from(h, 0, &a); assert(!h->peer[1].tx_n && !h->peer[2].tx_n); a = sample();
    // Malformed optional bodies are ignored, never a disconnect.
    setup(h); uint8_t bad[] = {4, 'D', '1', '0', '0', 2, 0, 1};
    receive_frame(h, &h->peer[0], ANIM, bad, sizeof bad);
    assert(!h->peer[0].closing && !h->peer[1].tx_n);
    { // native rate outside 0 or 0.25..4, and the pre-rate (37-byte suffix) body: ignored
        uint8_t body[SST_ANIM_WIRE_MAX]; size_t bn = sst_anim_encode(&a, body, sizeof body); assert(bn);
        float r = 5; memcpy(body + bn - 4, &r, 4);
        setup(h); receive_frame(h, &h->peer[0], ANIM, body, bn); assert(!h->peer[0].closing && !h->peer[1].tx_n);
        setup(h); receive_frame(h, &h->peer[0], ANIM, body, bn - 4); assert(!h->peer[0].closing && !h->peer[1].tx_n);
    }
    // Backpressure: droppable.
    setup(h); h->peer[1].tx_n = TX_MAX / 2; send_from(h, 0, &a); assert(h->peer[1].tx_n == TX_MAX / 2);
    free(h);
    puts("anim host PASS: owner-only, same area/team forwarding, malformed ignored, backpressure drop");
    return 0;
}
