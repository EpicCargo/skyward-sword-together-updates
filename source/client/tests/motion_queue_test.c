// Deterministic receive-queue regression; no sockets or game thread.
// Include net.c and link the ordinary client LIB excluding src/sst_net.c.
#include "../src/sst_net.c"
#include <assert.h>

static const SstScene area = {.stage = "D100", .room = 2, .layer = 0};
static uint64_t key;
static unsigned delivered;

static void setup(void) {
    memset(players, 0, sizeof players);
    motion_n = 0; presence_serial = 7; status = SST_ONLINE;
    players[0] = (SstPlayer){.active = true, .id = 2, .presence_generation = 7, .scene = area};
    players[1] = (SstPlayer){.active = true, .id = 3, .presence_generation = 6, .scene = area};
    key = sst_world_enemy_key(0x16d, 15, 123);
    delivered = 0;
}

static void incoming(uint16_t from, uint32_t sequence, float x) {
    Buf b = {0};
    put16(&b, from); putstr(&b, area.stage); put8(&b, area.room); put8(&b, area.layer);
    put32(&b, (uint32_t)key); put32(&b, (uint32_t)(key >> 32));
    put32(&b, sequence); put16(&b, 0x16d);
    putf(&b, x); putf(&b, 10); putf(&b, -5);
    for (unsigned i = 0; i < 3; i++) put16(&b, 0);
    for (unsigned i = 0; i < 3; i++) putf(&b, 0);
    on_frame(T_MOTION, b.b, b.n);
}

static void consume(const SstEnemyMotion *m, void *user) {
    (void)user;
    delivered++;
    assert(m->key == key && sst_world_same_area(&m->scene, &area));
    if (m->from == 2) {
        assert(m->presence_generation == players[0].presence_generation);
        assert(m->sequence == 1 && m->pos[0] == 20);
    } else {
        assert(m->from == 3 && m->presence_generation == 6);
        assert(m->sequence == 9 && m->pos[0] == 30);
    }
}

int main(void) {
    setup();
    incoming(2, 50, 10);
    incoming(3, 9, 30);
    assert(motion_n == 2 && in_motion[0].presence_generation == 7);
    // JOIN keeps the ID but starts a new authenticated presence before polling.
    // Existing unrelated prop and committed-pickup retention must stay intact.
    prop_n = 1; in_props[0] = (SstProp){.from = 3, .sequence = 17};
    pickup_n = 1; in_pickups[0] = (SstPickupCommit){.from = 2, .epoch = 23};
    Buf join = {0}; put16(&join, 2); putstr(&join, "Returned"); putstr(&join, "team");
    on_frame(T_PLAYER_JOIN, join.b, join.n);
    assert(players[0].presence_generation == 8);
    incoming(2, 1, 20);
    assert(motion_n == 2 && in_motion[0].presence_generation == 8);
    assert(in_motion[0].sequence == 1 && in_motion[0].pos[0] == 20);
    assert(prop_n == 1 && in_props[0].from == 3 && in_props[0].sequence == 17);
    assert(pickup_n == 1 && in_pickups[0].from == 2 && in_pickups[0].epoch == 23);
    sst_net_poll_motion(consume, NULL);
    assert(delivered == 2 && motion_n == 0); // no old-generation packet returned

    setup();
    incoming(2, 50, 10);
    incoming(2, 49, 11); incoming(2, 50, 12);
    assert(motion_n == 1 && in_motion[0].sequence == 50 && in_motion[0].pos[0] == 10);
    incoming(2, 51, 13);
    assert(motion_n == 1 && in_motion[0].sequence == 51 && in_motion[0].pos[0] == 13);
    // Even a larger sequence cannot replace a newer pending incarnation.
    players[0].presence_generation = 6;
    incoming(2, 999, 14);
    assert(in_motion[0].presence_generation == 7 && in_motion[0].sequence == 51);
    players[0].presence_generation = 8;
    incoming(2, 1, 20);
    assert(motion_n == 1 && in_motion[0].presence_generation == 8 && in_motion[0].sequence == 1);
    sst_net_poll_motion(consume, NULL);
    assert(delivered == 1 && motion_n == 0);

    setup();
    incoming(2, UINT32_MAX, 10); incoming(2, 0, 11);
    assert(motion_n == 1 && in_motion[0].sequence == 0 && in_motion[0].pos[0] == 11);

    // Sticky incumbency ends with the incumbent's SCENE (a same-area reload), as on the host and
    // relay: once its new pose is fresh again the lowest ID (this client) owns, not the old incumbent.
    setup();
    my_id = 1; snprintf(cfg.team, sizeof cfg.team, "team");
    uint64_t now = sst_now_ms();
    motion_eligible_since = now > 5000 ? now - 5000 : 1; motion_eligible_scene = area; // not listening
    SstPlayer *two = &players[0];
    snprintf(two->team, sizeof two->team, "team");
    two->has_pose = true; two->pose.equip_flags = SST_MOTION_CAPABLE; two->pose.health = 12; two->pose_time_ms = now;
    players[1].active = false;
    incoming(2, 1, 10);
    assert(sst_net_motion_owner(&area, true) == 2); // incumbent keeps it
    Buf scene = {0};
    put16(&scene, 2); putstr(&scene, area.stage); put8(&scene, area.room); put8(&scene, area.layer); put8(&scene, 0);
    on_frame(T_SCENE, scene.b, scene.n);
    assert(!two->has_pose);
    two->has_pose = true; two->pose_time_ms = sst_now_ms(); // its post-reload pose arrives
    assert(sst_net_motion_owner(&area, true) == 1);
    motion_n = 0;

    // Self-ownership follows the host's evidence, not our own sends: a relayed MOTION from player 2
    // (the host accepted 2, so it drops ours) followed by one of our sends in the same tick must leave
    // 2 the incumbent. Before, the send re-marked this client (id 3) and it kept electing itself.
    setup();
    my_id = 3; snprintf(cfg.team, sizeof cfg.team, "team");
    now = sst_now_ms();
    motion_eligible_since = now > 5000 ? now - 5000 : 1; motion_eligible_scene = area;
    snprintf(players[0].team, sizeof players[0].team, "team");
    players[0].has_pose = true; players[0].pose.equip_flags = SST_MOTION_CAPABLE; players[0].pose.health = 12;
    players[0].pose_time_ms = now; players[1].active = false;
    sock = 1; udp_active = false; send_len = 0;
    SstEnemyMotion mine = {.scene = area, .key = key, .profile = 0x16d, .sequence = 1, .pos = {1, 2, 3}};
    note_motion_incumbent(3, &area, now);              // we owned the area until now
    assert(sst_net_motion_owner(&area, true) == 3);
    incoming(2, 1, 10);                                // the host relays 2's movement: 2 is accepted
    sst_net_send_motion(&mine);                        // our send from the election that just ran
    assert(motion_incumbent == 2);
    assert(sst_net_motion_owner(&area, true) == 2);    // defer to the accepted owner
    // Our own accepted incumbency (no other evidence) stays sticky against a lower eligible ID.
    note_motion_incumbent(3, &area, sst_now_ms());
    sst_net_send_motion(&mine);
    assert(motion_incumbent == 3 && sst_net_motion_owner(&area, true) == 3);
    // An incumbent that is not eligible (paused, in an event) does not hold the area: we take over and
    // mark ourselves, so its return does not stall both clients while the host keeps accepting us.
    incoming(2, 2, 11); assert(motion_incumbent == 2);
    players[0].pose.equip_flags = SST_MOTION_CAPABLE | 0x40;
    assert(sst_net_motion_owner(&area, true) == 3);
    sst_net_send_motion(&mine);
    players[0].pose.equip_flags = SST_MOTION_CAPABLE;
    assert(motion_incumbent == 3 && sst_net_motion_owner(&area, true) == 3);
    // Once the other player's window lapses (and it is not eligible), our sends mark us again.
    note_motion_incumbent(2, &area, sst_now_ms() - SST_MOTION_INCUMBENT_MS - 50);
    players[0].pose.health = 0;
    sst_net_send_motion(&mine);
    assert(motion_incumbent == 3 && motion_incumbent_at >= sst_now_ms() - 50);
    players[0].pose.health = 12;
    // A lower eligible ID with no incumbent: the host would elect it, so our send does not mark us.
    motion_incumbent_at = 0; sst_net_send_motion(&mine); assert(!motion_incumbent_at);
    sock = SST_INVALID_SOCKET; free(sendbuf); sendbuf = NULL; send_len = send_cap = 0;
    motion_n = 0;

    // Session start through the network election: a just-eligible client whose same-area teammate
    // has not posed yet does not claim inside its join window; truly alone it claims at once.
    setup();
    my_id = 4; snprintf(cfg.team, sizeof cfg.team, "team");
    motion_incumbent_at = 0; motion_eligible_since = 0;
    snprintf(players[0].team, sizeof players[0].team, "team"); // id 2, in the area, no pose yet
    assert(sst_net_motion_owner(&area, true) == 0);
    players[0].active = false;                                 // gone: id 3 is another team's
    assert(sst_net_motion_owner(&area, true) == 4);
    my_id = 0; cfg.team[0] = 0;
    puts("motion queue PASS: reconnect generation replaces pending old stream, same-generation ordering and unrelated queues preserved; own sends never overwrite a relayed owner");
    return 0;
}
