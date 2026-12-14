// Embedded-host checks for optional0x36 lifecycle frames and carry arbitration,
// without sockets. Build with the ordinary client LIB except src/sst_host.c.
#include "../src/sst_host.c"
#include <assert.h>

static unsigned checks;
#define CHECK(x) do { assert(x); checks++; } while (0)
static const SstScene area = {.stage = "F001r", .room = 1, .layer = 1, .entrance = 5};
static SstProp sample(SstPropPhase phase, uint32_t sequence) {
    SstProp p = {.scene = area, .key = {.placed_id = 9, .profile = SST_PROP_BIG_PROFILE, .room = 1, .layer = 1},
        .sequence = sequence, .pose_tick = 100, .phase = phase, .matrix = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}};
    if (phase == SST_PROP_THROW) p.velocity[0] = 400;
    return p;
}
static void setup(Host *h) {
    memset(h, 0, sizeof *h);
    for (unsigned i = 0; i < CONNECTIONS; i++) h->peer[i].fd = SST_INVALID_SOCKET;
    for (unsigned i = 0; i < 4; i++) {
        Peer *p = &h->peer[i]; p->fd = 1; p->id = i + 1; p->scene = area; p->has_pose = true;
        p->last_pose = sst_now_ms(); sst_udp_put32(p->pose, 100); p->pose[30] = p->pose[32] = 24;
        snprintf(p->team, sizeof p->team, "team");
    }
}
static void clear(Host *h) { for (unsigned i = 0; i < CONNECTIONS; i++) h->peer[i].tx_n = 0; }
// Find the n-th frame of `type` queued for a peer; returns its body (after the type byte).
static const uint8_t *frame(const Peer *p, unsigned type, unsigned nth, size_t *size) {
    size_t at = 0;
    while (at + 5 <= p->tx_n) {
        uint32_t len = rd32(p->tx + at);
        assert(len >= 1 && at + 4 + len <= p->tx_n && len <= FRAME_MAX);
        if (p->tx[at + 4] == type && !nth--) { *size = len - 1; return p->tx + at + 5; }
        at += 4 + len;
    }
    return NULL;
}
static unsigned count(const Peer *p, unsigned type) {
    unsigned n = 0; size_t size;
    while (frame(p, type, n, &size)) n++;
    return n;
}
static void send_event(Host *h, unsigned from, const SstProp *p) {
    uint8_t b[SST_PROP_EVENT_WIRE_MAX]; size_t n = sst_prop_event_encode(p, b, sizeof b); assert(n);
    receive_frame(h, &h->peer[from], PROP_EVENT, b, n);
}
static void send_all(Host *h, unsigned from, const SstProp *p) {
    uint8_t b[SST_PROP_WIRE_MAX]; size_t n = sst_prop_encode(p, b, sizeof b); assert(n);
    receive_frame(h, &h->peer[from], PROPS_ALL, b, n);
}
static SstProp event_body(const uint8_t *b, size_t n, uint16_t *from) {
    SstProp out; *from = rd16(b);
    assert(sst_prop_event_decode(b + 2, n - 2, &out));
    return out;
}

int main(void) {
    Host *h = malloc(sizeof *h); assert(h);
    size_t n; uint16_t from; SstProp out;

    // Forwarding: same area/team only, authenticated sender prefix, never to the sender.
    setup(h); h->peer[2].scene.room = 2; snprintf(h->peer[3].team, sizeof h->peer[3].team, "other");
    SstProp c = sample(SST_PROP_CARRY, 1); send_all(h, 0, &c);
    SstProp t = sample(SST_PROP_THROW, 2); send_event(h, 0, &t);
    const uint8_t *b = frame(&h->peer[1], PROP_EVENT, 0, &n);
    CHECK(b && n == 2 + 103 + 5 + 12 && 5 + n <= FRAME_MAX);
    out = event_body(b, n, &from); CHECK(from == 1 && out.phase == SST_PROP_THROW && out.velocity[0] == 400);
    CHECK(!count(&h->peer[0], PROP_EVENT) && !count(&h->peer[2], PROP_EVENT) && !count(&h->peer[3], PROP_EVENT));
    SstProp brk = sample(SST_PROP_BREAK, 3); send_event(h, 0, &brk);
    CHECK(count(&h->peer[1], PROP_EVENT) == 2 && !h->peer[0].closing);
    for (unsigned i = 0; i < sizeof h->flags; i++) assert(!h->flags[i]); // never world-cached

    // Tombstone: later carries of the broken object are not relayed.
    clear(h); c.sequence = 9; send_all(h, 1, &c); CHECK(!count(&h->peer[0], PROPS_ALL));

    // Compatibility: a malformed/future 0x36 is ignored like an unknown type (never fatal,
    // never relayed); peer-forged host phases are ignored too.
    setup(h); uint8_t junk[3] = {1, 2, 3}; receive_frame(h, &h->peer[0], PROP_EVENT, junk, sizeof junk);
    CHECK(!h->peer[0].closing && !h->peer[1].tx_n);
    setup(h); SstProp forged = sample(SST_PROP_REVOKE, 1); forged.holder = 3; send_event(h, 0, &forged);
    CHECK(!h->peer[0].closing && !h->peer[1].tx_n);
    SstProp snapshot = sample(SST_PROP_PLACE, 1); send_event(h, 0, &snapshot);
    CHECK(!h->peer[0].closing && !h->peer[1].tx_n);
    // A lifecycle phase on the legacy0x34 path still closes the sender (unchanged strictness).
    setup(h); { uint8_t e[SST_PROP_EVENT_WIRE_MAX]; size_t en = sst_prop_event_encode(&brk, e, sizeof e);
        receive_frame(h, &h->peer[0], PROPS_ALL, e, en); CHECK(h->peer[0].closing); }

    // Live gates apply to0x36 exactly like CARRY/PLACE.
    setup(h); h->peer[0].pose[34] = 0x40; send_event(h, 0, &t); CHECK(!h->peer[1].tx_n);
    setup(h); h->peer[0].last_pose = sst_now_ms() - SST_PROP_FRESH_MS - 1; send_event(h, 0, &t); CHECK(!h->peer[1].tx_n);
    setup(h); t.pose_tick = 200; send_event(h, 0, &t); CHECK(!h->peer[1].tx_n); t.pose_tick = 100;
    // THROW shares the30/s carry allowance; DROP/BREAK the16/s placement allowance.
    setup(h); for (unsigned i = 0; i < 30; i++) { t.sequence = 10 + i; send_event(h, 0, &t); }
    CHECK(count(&h->peer[1], PROP_EVENT) == 30);
    t.sequence = 99; send_event(h, 0, &t); CHECK(count(&h->peer[1], PROP_EVENT) == 30);

    // Contention: peer3 lifts, peer2 lifts within the window -> peer2 wins, peer3 gets a
    // host-originated REVOKE (sender0) naming peer2; peers1/4 see only consistent carries.
    setup(h);
    SstProp a3 = sample(SST_PROP_CARRY, 5), a2 = sample(SST_PROP_CARRY, 7);
    send_all(h, 2, &a3); send_all(h, 1, &a2);
    b = frame(&h->peer[2], PROP_EVENT, 0, &n); CHECK(b);
    out = event_body(b, n, &from);
    CHECK(from == 0 && out.phase == SST_PROP_REVOKE && out.holder == 2 && out.sequence == 5);
    CHECK(!count(&h->peer[1], PROP_EVENT));
    clear(h); a3.sequence = 6; send_all(h, 2, &a3); // loser keeps streaming (e.g. an old client)
    CHECK(!count(&h->peer[0], PROPS_ALL) && !count(&h->peer[3], PROPS_ALL)); // suppressed
    a2.sequence = 8; send_all(h, 1, &a2); CHECK(count(&h->peer[0], PROPS_ALL) == 1 && count(&h->peer[2], PROPS_ALL) == 1);
    // The loser's putdown cannot move the winner's object.
    clear(h); SstProp put3 = sample(SST_PROP_PLACE, 9); send_all(h, 2, &put3); CHECK(!count(&h->peer[0], PROPS_ALL));

    // Room change while carrying: DROP before SCENE reaches the old area; the host releases
    // the hold at once, and the arrival in the old room receives the settled snapshot.
    setup(h);
    SstProp placed = sample(SST_PROP_PLACE, 1); send_all(h, 0, &placed);
    SstProp lift = sample(SST_PROP_CARRY, 2); send_all(h, 2, &lift);
    clear(h); SstProp dropped = sample(SST_PROP_DROP, 3); send_event(h, 2, &dropped);
    b = frame(&h->peer[0], PROP_EVENT, 0, &n); CHECK(b); out = event_body(b, n, &from);
    CHECK(from == 3 && out.phase == SST_PROP_DROP);
    uint8_t scene[16]; size_t sn = 0; scene[sn++] = 5; memcpy(scene + sn, "F001r", 5); sn += 5;
    scene[sn++] = 2; scene[sn++] = 1; scene[sn++] = 0;
    receive_frame(h, &h->peer[2], SCENE, scene, sn);
    clear(h); SstProp take = sample(SST_PROP_CARRY, 1); send_all(h, 3, &take);
    CHECK(count(&h->peer[0], PROPS_ALL) == 1 && !count(&h->peer[3], PROP_EVENT)); // no 1.5s wait, no revoke
    // Defeat while carrying (engine 0092): the DROP is sent the tick health reaches 0, inside the
    // death event, so the health-0/event POSE can reach the host first. The holder's own release
    // must still be relayed and free the object; dead/event senders still cannot THROW.
    for (unsigned order = 0; order < 2; order++) {
        setup(h); send_all(h, 2, &lift);
        h->peer[2].pose[30] = 0; h->peer[2].pose[34] = order ? 0x40 : 0;
        clear(h); SstProp dead_throw = sample(SST_PROP_THROW, 3); send_event(h, 2, &dead_throw);
        CHECK(!count(&h->peer[0], PROP_EVENT));
        SstProp defeat = sample(SST_PROP_DROP, 3); send_event(h, 2, &defeat);
        b = frame(&h->peer[0], PROP_EVENT, 0, &n); CHECK(b); out = event_body(b, n, &from);
        CHECK(from == 3 && out.phase == SST_PROP_DROP && !h->peer[2].closing);
        clear(h); send_all(h, 3, &take); CHECK(count(&h->peer[0], PROPS_ALL) == 1 && !count(&h->peer[3], PROP_EVENT));
    }
    // BREAK ends the object like DROP ends the hold: a breaker that dies or enters an event the
    // same tick (dead, dead in event, alive in event) is still relayed, and the tombstone holds.
    for (unsigned order = 0; order < 3; order++) {
        setup(h); send_all(h, 2, &lift);
        h->peer[2].pose[30] = order < 2 ? 0 : 24; h->peer[2].pose[34] = order ? 0x40 : 0;
        clear(h); SstProp last_break = sample(SST_PROP_BREAK, 3); send_event(h, 2, &last_break);
        b = frame(&h->peer[0], PROP_EVENT, 0, &n); CHECK(b); out = event_body(b, n, &from);
        CHECK(from == 3 && out.phase == SST_PROP_BREAK && !h->peer[2].closing);
        clear(h); send_all(h, 3, &take); CHECK(!count(&h->peer[0], PROPS_ALL)); // broken: no lift
    }
    { // ...but not from a boss-flagged or stale breaker.
        SstProp last_break = sample(SST_PROP_BREAK, 3);
        setup(h); send_all(h, 2, &lift); h->peer[2].pose[34] = 0x80;
        clear(h); send_event(h, 2, &last_break); CHECK(!count(&h->peer[0], PROP_EVENT));
        setup(h); send_all(h, 2, &lift); h->peer[2].pose[30] = 0; h->peer[2].last_pose = sst_now_ms() - SST_PROP_FRESH_MS - 1;
        clear(h); send_event(h, 2, &last_break); CHECK(!count(&h->peer[0], PROP_EVENT));
    }
    // A boss-flagged, stale or far-tick sender is still refused, even for DROP.
    setup(h); send_all(h, 2, &lift); h->peer[2].pose[34] = 0x80;
    clear(h); send_event(h, 2, &dropped); CHECK(!count(&h->peer[0], PROP_EVENT));
    setup(h); send_all(h, 2, &lift); h->peer[2].pose[30] = 0; h->peer[2].last_pose = sst_now_ms() - SST_PROP_FRESH_MS - 1;
    clear(h); send_event(h, 2, &dropped); CHECK(!count(&h->peer[0], PROP_EVENT));
    // Without a DROP (older client), SCENE alone still releases the hold.
    setup(h); send_all(h, 2, &lift); receive_frame(h, &h->peer[2], SCENE, scene, sn);
    clear(h); send_all(h, 3, &take); CHECK(count(&h->peer[0], PROPS_ALL) == 1 && !count(&h->peer[3], PROP_EVENT));
    // Same for an abrupt disconnect.
    setup(h); send_all(h, 2, &lift); h->peer[2].fd = dup(1); drop(h, &h->peer[2]);
    clear(h); send_all(h, 3, &take); CHECK(count(&h->peer[0], PROPS_ALL) == 1 && !count(&h->peer[3], PROP_EVENT));

    // Arrival snapshots: settled placement and tombstones, sender0, area/team scoped.
    setup(h);
    SstProp p1 = sample(SST_PROP_PLACE, 1); send_all(h, 0, &p1);
    SstProp other = sample(SST_PROP_BREAK, 1); other.key.placed_id = 10; send_event(h, 0, &other);
    h->peer[3].scene.room = 2; clear(h);
    uint8_t back[16]; size_t bn = 0; back[bn++] = 5; memcpy(back + bn, "F001r", 5); bn += 5;
    back[bn++] = 1; back[bn++] = 1; back[bn++] = 6;
    receive_frame(h, &h->peer[3], SCENE, back, bn);
    CHECK(count(&h->peer[3], PROP_EVENT) == 2);
    unsigned places = 0, breaks = 0;
    for (unsigned i = 0; i < 2; i++) {
        b = frame(&h->peer[3], PROP_EVENT, i, &n); out = event_body(b, n, &from);
        CHECK(from == 0); places += out.phase == SST_PROP_PLACE; breaks += out.phase == SST_PROP_BREAK;
    }
    CHECK(places == 1 && breaks == 1);
    // Everyone leaves: native objects respawn, so the host forgets them.
    for (unsigned i = 0; i < 4; i++) receive_frame(h, &h->peer[i], SCENE, scene, sn);
    clear(h); receive_frame(h, &h->peer[0], SCENE, back, bn); CHECK(!count(&h->peer[0], PROP_EVENT));
    free(h);
    printf("prop event host PASS (%u checks): optional0x36 relay/gates/rates, forged host phases ignored, "
           "REVOKE arbitration, loser suppression, DROP/SCENE/disconnect release, arrival snapshots, prune\n", checks);
    return 0;
}
