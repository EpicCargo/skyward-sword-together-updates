// SPDX-License-Identifier: MIT
// ENEMY_ANIM 0x35 client transport: receive queue, coalescing, malformed bodies and send framing.
// Deterministic, no sockets. Include net.c and link the client LIB excluding src/sst_net.c.
#include "../src/sst_net.c"
#include <assert.h>

static const SstScene area = {.stage = "D100", .room = 2, .layer = 0};
static uint64_t key;
static unsigned delivered;

static SstEnemyAnim sample(uint32_t sequence, float frame) {
    return (SstEnemyAnim){.scene = area, .key = key, .sequence = sequence, .profile = 0x16d,
                          .state = 0x51, .clip = 0x1000, .state_serial = 1, .clip_serial = 2,
                          .frame = frame, .length = 60, .speed = 30, .rate = 1.07f};
}
static void setup(void) {
    memset(players, 0, sizeof players);
    anim_n = motion_n = 0; presence_serial = 7; status = SST_ONLINE;
    players[0] = (SstPlayer){.active = true, .id = 2, .presence_generation = 7, .scene = area};
    players[1] = (SstPlayer){.active = true, .id = 3, .presence_generation = 6, .scene = area};
    key = sst_world_enemy_key(0x16d, 15, 123);
    delivered = 0;
}
static void incoming(uint16_t from, const SstEnemyAnim *a) {
    uint8_t b[2 + SST_ANIM_WIRE_MAX];
    b[0] = (uint8_t)from; b[1] = (uint8_t)(from >> 8);
    size_t n = sst_anim_encode(a, b + 2, sizeof b - 2);
    assert(n);
    on_frame(T_ANIM, b, n + 2);
}
static void consume(const SstEnemyAnim *a, void *user) {
    (void)user;
    delivered++;
    assert(a->key == key && sst_world_same_area(&a->scene, &area) && a->received_ms && a->rate == 1.07f);
    if (a->from == 2) assert(a->presence_generation == 7 && a->sequence == 6 && a->frame == 6);
    else assert(a->from == 3 && a->presence_generation == 6 && a->sequence == 1);
}

int main(void) {
    setup();
    SstEnemyAnim a = sample(5, 5);
    incoming(2, &a);
    a = sample(4, 4); incoming(2, &a);       // older: ignored
    a = sample(6, 6); incoming(2, &a);       // newer: replaces the pending sample
    a = sample(1, 1); incoming(3, &a);       // another sender keeps its own slot
    assert(anim_n == 2 && in_anim[0].sequence == 6 && in_anim[0].frame == 6);
    // Malformed or unknown-size bodies are ignored without affecting the session.
    uint8_t junk[] = {2, 0, 4, 'D', '1', '0', '0', 2, 0};
    on_frame(T_ANIM, junk, sizeof junk);
    on_frame(T_ANIM, junk, 1);
    a = sample(9, 9); a.profile = 0x1f0; // invalid: not a regular enemy, encode refuses
    assert(!sst_anim_encode(&a, junk, sizeof junk));
    assert(anim_n == 2 && status == SST_ONLINE);
    sst_net_poll_anim(consume, NULL);
    assert(delivered == 2 && anim_n == 0);
    sst_net_poll_anim(consume, NULL);
    assert(delivered == 2);

    // Reconnect generation replaces a pending sample even with a lower sequence.
    setup();
    a = sample(50, 5); incoming(2, &a);
    players[0].presence_generation = 8;
    a = sample(1, 1); incoming(2, &a);
    assert(anim_n == 1 && in_anim[0].presence_generation == 8 && in_anim[0].sequence == 1);

    // Sending: one TCP frame of type 0x35 with the exact encoded body; nothing while offline.
    setup();
    send_len = 0; sock = (SstSocket)1;
    a = sample(3, 3);
    sst_net_send_anim(&a);
    uint8_t expect[SST_ANIM_WIRE_MAX];
    size_t n = sst_anim_encode(&a, expect, sizeof expect);
    uint32_t len; memcpy(&len, sendbuf, 4);
    assert(send_len == n + 5 && len == n + 1 && sendbuf[4] == SST_ANIM_TYPE && !memcmp(sendbuf + 5, expect, n));
    a.rate = 0.1f; sst_net_send_anim(&a);
    assert(send_len == n + 5);                // out-of-range native rate: invalid, never sent
    a.rate = 1.07f; a.frame = NAN; sst_net_send_anim(&a);
    assert(send_len == n + 5);                // invalid samples are never sent
    status = SST_OFFLINE; a.frame = 3; sst_net_send_anim(&a);
    assert(send_len == n + 5);                // never queued offline
    status = SST_ONLINE; send_len = 40 * 1024; sst_net_send_anim(&a);
    assert(send_len == 40 * 1024);            // dropped under backpressure
    send_len = 0; sock = SST_INVALID_SOCKET;
    puts("anim net PASS: 0x35 decode/coalesce/generation, malformed ignored, framed send, offline/backpressure drop");
    return 0;
}
