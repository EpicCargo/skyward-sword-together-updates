// Client transport checks for optional0x36 lifecycle frames, without sockets.
// Build with the ordinary client LIB except src/sst_net.c (included here).
#include "../src/sst_net.c"
#include <assert.h>

static unsigned checks;
#define CHECK(x) do { assert(x); checks++; } while (0)
static const SstScene area = {.stage = "F001r", .room = 1, .layer = 1, .entrance = 5};
static SstProp sample(unsigned key, uint32_t sequence, SstPropPhase phase) {
    SstProp p = {.scene = area, .key = {.placed_id = (uint16_t)key, .profile = SST_PROP_BARREL_PROFILE,
        .params = 0xffffff80u, .room = 1, .layer = 1}, .sequence = sequence, .pose_tick = 100, .phase = phase,
        .matrix = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}};
    if (phase == SST_PROP_THROW) p.velocity[1] = 300;
    if (phase == SST_PROP_REVOKE) p.holder = 4;
    return p;
}
static void source(void) {
    memset(players, 0, sizeof players);
    players[0] = (SstPlayer){.active = true, .id = 2, .presence_generation = 7, .scene = area, .has_pose = true,
        .pose = {.tick = 100, .health = 24, .max_health = 24}, .pose_time_ms = sst_now_ms()};
    snprintf(players[0].team, sizeof players[0].team, "team");
    my_scene = area; have_scene = true; status = SST_ONLINE; my_id = 1;
    snprintf(cfg.team, sizeof cfg.team, "team");
    prop_n = prop_event_n = 0;
}
static void incoming(const SstProp *p, uint16_t from) {
    Buf b = {0}; put16(&b, from);
    size_t n = sst_prop_event_encode(p, b.b + b.n, sizeof b.b - b.n); assert(n);
    b.n += n; on_frame(T_PROP_EVENT, b.b, b.n);
}
static unsigned deliveries, legacy;
static SstProp delivered[PROP_EVENT_QUEUE];
static void consume(const SstProp *p, void *user) { (void)user; delivered[deliveries++] = *p; }
static void consume_legacy(const SstProp *p, void *user) { (void)user; (void)p; legacy++; }

int main(void) {
    // Peer THROW/BREAK/DROP and host REVOKE/PLACE/BREAK enter only the event queue.
    source();
    SstProp t = sample(9, 1, SST_PROP_THROW); incoming(&t, 2);
    SstProp r = sample(9, 4, SST_PROP_REVOKE); incoming(&r, 0);
    SstProp s = sample(11, 1, SST_PROP_PLACE); incoming(&s, 0);
    SstProp k = sample(12, 1, SST_PROP_BREAK); incoming(&k, 0);
    CHECK(prop_event_n == 4 && !prop_n);
    legacy = 0; sst_net_poll_props(consume_legacy, NULL); CHECK(!legacy); // legacy bridges never see them
    deliveries = 0; sst_net_poll_prop_events(consume, NULL);
    CHECK(deliveries == 4 && delivered[0].from == 2 && delivered[0].presence_generation == 7 &&
          delivered[0].velocity[1] == 300 && delivered[0].received_ms);
    CHECK(delivered[1].from == 0 && delivered[1].phase == SST_PROP_REVOKE && delivered[1].holder == 4);
    CHECK(!prop_event_n);

    // Forgery/direction: peers cannot send REVOKE/PLACE on0x36; the host cannot send THROW/DROP.
    source();
    incoming(&r, 2); incoming(&s, 2);
    SstProp d = sample(9, 2, SST_PROP_DROP); incoming(&d, 0); incoming(&t, 0);
    CHECK(!prop_event_n);
    // Unknown sender, other team/area, dead or stale source: dropped at arrival.
    incoming(&t, 99); CHECK(!prop_event_n);
    SstProp away = t; away.scene.room = away.key.room = 2; incoming(&away, 2); CHECK(!prop_event_n);
    away = r; away.scene.room = away.key.room = 2; incoming(&away, 0); CHECK(!prop_event_n);
    snprintf(players[0].team, sizeof players[0].team, "other"); incoming(&t, 2); CHECK(!prop_event_n);
    source(); players[0].pose.health = 0; incoming(&t, 2); CHECK(!prop_event_n);
    source(); players[0].pose.equip_flags = 0x40; incoming(&t, 2); CHECK(!prop_event_n);
    // Defeat while carrying (engine 0092): the holder's DROP is sent the tick health reaches 0,
    // inside the death event, so its health-0/event POSE may arrive first. The release still lands.
    for (unsigned flags = 0; flags < 2; flags++) {
        source(); players[0].pose.health = 0; players[0].pose.equip_flags = flags ? 0x40 : 0;
        incoming(&d, 2); CHECK(prop_event_n == 1 && in_prop_events[0].phase == SST_PROP_DROP);
    }
    // A BREAK from a breaker that dies or enters an event the same tick lands the same way.
    for (unsigned c = 0; c < 3; c++) {
        source(); players[0].pose.health = c < 2 ? 0 : 24; players[0].pose.equip_flags = c ? 0x40 : 0;
        incoming(&k, 2); CHECK(prop_event_n == 1 && in_prop_events[0].phase == SST_PROP_BREAK);
    }
    // ...but never from a boss-flagged, stale or different-incarnation source.
    source(); players[0].pose.equip_flags = 0x80; incoming(&d, 2); incoming(&k, 2); CHECK(!prop_event_n);
    source(); players[0].pose.health = 0; players[0].pose_time_ms = sst_now_ms() - SST_PROP_FRESH_MS - 1;
    incoming(&k, 2); CHECK(!prop_event_n);
    source(); players[0].pose.health = 0; players[0].pose_time_ms = sst_now_ms() - SST_PROP_FRESH_MS - 1;
    incoming(&d, 2); CHECK(!prop_event_n);
    // Truncated or oversized frames are ignored (never fatal on the client).
    source(); { Buf b = {0}; put16(&b, 2); b.n += sst_prop_event_encode(&t, b.b + b.n, sizeof b.b - b.n);
        on_frame(T_PROP_EVENT, b.b, b.n - 1); on_frame(T_PROP_EVENT, b.b, 1); CHECK(!prop_event_n); }

    // Coalescing: a newer sample replaces a pending one; a terminal DROP/BREAK is never replaced
    // by a later THROW; older samples are ignored; host phases coalesce per phase.
    source();
    incoming(&t, 2); t.sequence = 2; incoming(&t, 2); CHECK(prop_event_n == 1 && in_prop_events[0].sequence == 2);
    t.sequence = 1; incoming(&t, 2); CHECK(prop_event_n == 1 && in_prop_events[0].sequence == 2);
    SstProp b3 = sample(9, 3, SST_PROP_BREAK); incoming(&b3, 2);
    CHECK(prop_event_n == 1 && in_prop_events[0].phase == SST_PROP_BREAK);
    t.sequence = 4; incoming(&t, 2); CHECK(in_prop_events[0].phase == SST_PROP_BREAK);
    incoming(&r, 0); SstProp r2 = r; r2.sequence = 5; incoming(&r2, 0);
    SstProp k9 = sample(9, 1, SST_PROP_BREAK); incoming(&k9, 0);
    CHECK(prop_event_n == 3);
    source(); for (unsigned i = 0; i < PROP_EVENT_QUEUE + 5; i++) { SstProp q = sample(100 + i, 1, SST_PROP_THROW); incoming(&q, 2); }
    CHECK(prop_event_n == PROP_EVENT_QUEUE);

    // Room change: the carrier's DROP (sent just before its SCENE) survives that SCENE,
    // its LEAVE and a reconnect JOIN; a THROW stream from it does not.
    source();
    SstProp fly = sample(20, 1, SST_PROP_THROW); incoming(&fly, 2);
    d = sample(9, 2, SST_PROP_DROP); incoming(&d, 2);
    CHECK(prop_event_n == 2);
    Buf f = {0}; put16(&f, 2); SstScene next = area; next.room = 2; put_scene(&f, &next); on_frame(T_SCENE, f.b, f.n);
    CHECK(prop_event_n == 1 && in_prop_events[0].phase == SST_PROP_DROP);
    f.n = 0; put16(&f, 2); on_frame(T_PLAYER_LEAVE, f.b, f.n); CHECK(prop_event_n == 1);
    deliveries = 0; sst_net_poll_prop_events(consume, NULL);
    CHECK(deliveries == 1 && delivered[0].phase == SST_PROP_DROP && delivered[0].presence_generation == 7);
    // The receiver applies it with the generation that authenticated it.
    SstPropState view = {0}; sst_props_begin(&view, &area, 1);
    SstProp lift = sample(9, 1, SST_PROP_CARRY); lift.received_ms = sst_now_ms();
    CHECK(sst_props_update(&view, 2, 7, &lift, sst_now_ms()));
    CHECK(sst_props_update(&view, 2, 7, &delivered[0], sst_now_ms()));
    // Our own scene change, reconnect or WELCOME clears everything pending.
    source(); incoming(&d, 2); sst_net_send_scene(&area); CHECK(!prop_event_n);
    source(); incoming(&r, 0); f.n = 0; put16(&f, 1); put8(&f, 0); on_frame(T_WELCOME, f.b, f.n); CHECK(!prop_event_n);
    // Leaving our area before draining: pending events for the old area are not delivered.
    source(); incoming(&k, 0); my_scene.room = 3; deliveries = 0; sst_net_poll_prop_events(consume, NULL); CHECK(!deliveries);

    // Sending: optional0x36 frames, own area only, shared bounded allowances; legacy send unchanged.
    source(); sock = 1; udp_active = false; send_len = 0;
    prop_rate_at = sst_now_ms(); prop_carries = prop_places = 0;
    SstProp mine = sample(30, 1, SST_PROP_THROW);
    CHECK(sst_net_send_prop_event(&mine) && sendbuf[4] == T_PROP_EVENT && send_len == 5 + 103 + 5 + 12);
    CHECK(sendbuf[0] == 1 + 103 + 5 + 12 && !sendbuf[1] && !sendbuf[2] && !sendbuf[3]);
    SstProp bad = sample(30, 2, SST_PROP_REVOKE); CHECK(!sst_net_send_prop_event(&bad));
    bad = sample(30, 2, SST_PROP_PLACE); CHECK(!sst_net_send_prop_event(&bad));
    bad = sample(30, 2, SST_PROP_CARRY); CHECK(!sst_net_send_prop_event(&bad));
    bad = sample(30, 2, SST_PROP_DROP); bad.scene.room = bad.key.room = 4; CHECK(!sst_net_send_prop_event(&bad));
    for (unsigned i = 0; i < 29; i++) { mine.sequence++; CHECK(sst_net_send_prop_event(&mine)); }
    mine.sequence++; CHECK(!sst_net_send_prop_event(&mine)); // 30/s carry allowance shared with THROW
    SstProp dr = sample(30, 99, SST_PROP_DROP); CHECK(sst_net_send_prop_event(&dr)); // placement reserve intact
    for (unsigned i = 0; i < 15; i++) { dr.sequence++; CHECK(sst_net_send_prop_event(&dr)); }
    dr.sequence++; CHECK(!sst_net_send_prop_event(&dr));
    send_len = 0; status = SST_OFFLINE; prop_rate_at = 0; CHECK(!sst_net_send_prop_event(&dr) && !send_len);
    sock = SST_INVALID_SOCKET; free(sendbuf); sendbuf = NULL; send_cap = 0;
    printf("prop event transport PASS (%u checks): optional0x36 queue apart from legacy props, direction/forgery gates, "
           "coalescing with terminal precedence, DROP survives carrier SCENE/LEAVE, bounded send allowances\n", checks);
    return 0;
}
