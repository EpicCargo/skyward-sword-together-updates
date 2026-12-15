// Host arbitration, loser ledger and room-change drop. Public CPU state only:
// a tiny in-process "network" applies the host verdicts to every receiver.
#include "../src/sst_props.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned checks;
#define CHECK(x) do { assert(x); checks++; } while (0)
static const SstScene hall = {.stage = "F001r", .room = 0, .layer = 1, .entrance = 2};
static const uint16_t profiles[] = {SST_PROP_PROFILE, SST_PROP_BIG_PROFILE, SST_PROP_BARREL_PROFILE};

static SstProp ev(uint16_t profile, unsigned id, SstPropPhase phase, uint32_t sequence) {
    SstProp p = {.scene = hall, .key = {.placed_id = (uint16_t)id, .profile = profile, .params = 0xffffff8fu,
        .room = 0, .layer = 1}, .sequence = sequence, .pose_tick = 10, .phase = phase,
        .matrix = {1, 0, 0, 5, 0, 1, 0, 100, 0, 0, 1, 5}, .pos = {5, 100, 5}};
    if (phase == SST_PROP_THROW) p.velocity[2] = 500;
    return p;
}

// Four players. Each has a receiver state and its own sender ledger.
typedef struct {
    SstPropArbiter host;
    SstPropState view[5];
    SstPropLocal local[5];
    unsigned revokes[5];
    bool release[5];
    unsigned forwarded;
} World;
static void world(World *w) {
    memset(w, 0, sizeof *w);
    SstPropPresence live[4] = {{1, 1}, {2, 1}, {3, 1}, {4, 1}};
    for (unsigned i = 1; i <= 4; i++) {
        sst_props_begin(&w->view[i], &hall, 1);
        assert(sst_props_roster(&w->view[i], live, 4));
    }
}
// Player `from` emits; ledger -> host -> forwarded to everyone else / revoke to the loser.
static bool emit(World *w, uint16_t from, const SstProp *p, uint64_t now) {
    if (!sst_prop_local_outgoing(&w->local[from], p)) return false;
    SstPropVerdict v = sst_prop_arbitrate(&w->host, "team", from, p, now);
    if (v.revoke) {
        assert(v.revoke_event.phase == SST_PROP_REVOKE && v.revoke_event.holder);
        uint8_t b[SST_PROP_EVENT_WIRE_MAX]; SstProp r;
        size_t n = sst_prop_event_encode(&v.revoke_event, b, sizeof b);
        assert(n && sst_prop_event_decode(b, n, &r)); // the revoke survives the wire
        w->revokes[v.revoke_to]++;
        if (sst_prop_local_revoke(&w->local[v.revoke_to], &r, v.revoke_to)) w->release[v.revoke_to] = true;
    }
    if (!v.forward) return true;
    w->forwarded++;
    for (uint16_t to = 1; to <= 4; to++) if (to != from) {
        SstProp copy = *p; copy.received_ms = now;
        (void)sst_props_update(&w->view[to], from, 1, &copy, now);
    }
    return true;
}
static uint16_t seen_holder(const World *w, uint16_t viewer, const SstPropKey *key, uint64_t now) {
    SstProp out;
    return sst_props_get_any(&w->view[viewer], key, now, &out) && out.phase == SST_PROP_CARRY ? out.from : 0;
}

// Two players press A on the same object in the same moment, in both arrival orders.
static void simultaneous(uint16_t profile) {
    for (unsigned order = 0; order < 2; order++) {
        World w; world(&w);
        uint16_t first = order ? 2 : 3, second = order ? 3 : 2;
        SstProp a = ev(profile, 40, SST_PROP_CARRY, 10), b = ev(profile, 40, SST_PROP_CARRY, 20);
        CHECK(emit(&w, first, first == 3 ? &a : &b, 1000));
        CHECK(emit(&w, second, second == 3 ? &a : &b, 1100)); // within the contest window
        // Deterministic: lowest ID wins whichever packet the host saw first.
        CHECK(w.release[3] && !w.release[2] && w.revokes[3] == 1 && !w.revokes[2]);
        for (uint16_t v = 1; v <= 4; v++) if (v != 2) CHECK(seen_holder(&w, v, &a.key, 1100) == 2);
        // The loser's ledger now suppresses its native stream until release, including putdown.
        SstProp more = ev(profile, 40, SST_PROP_CARRY, 11);
        CHECK(!emit(&w, 3, &more, 1150));
        SstProp put = ev(profile, 40, SST_PROP_PLACE, 12);
        CHECK(!emit(&w, 3, &put, 1200)); // loser's native release must not move the winner's object
        for (uint16_t v = 1; v <= 4; v++) if (v != 2) CHECK(seen_holder(&w, v, &a.key, 1200) == 2);
        // Winner continues, throws, it lands; then the former loser may lift it legitimately.
        SstProp c = ev(profile, 40, SST_PROP_CARRY, 21); CHECK(emit(&w, 2, &c, 1300));
        SstProp t = ev(profile, 40, SST_PROP_THROW, 22); CHECK(emit(&w, 2, &t, 1400));
        SstProp land = ev(profile, 40, SST_PROP_PLACE, 23); CHECK(emit(&w, 2, &land, 1500));
        SstProp out;
        for (uint16_t v = 1; v <= 4; v++) if (v != 2) CHECK(sst_props_get(&w.view[v], &a.key, 9999, &out) && out.from == 2 && out.phase == SST_PROP_PLACE);
        w.release[3] = false;
        SstProp again = ev(profile, 40, SST_PROP_CARRY, 30); CHECK(emit(&w, 3, &again, 1600));
        CHECK(!w.release[3] && seen_holder(&w, 1, &a.key, 1600) == 3 && seen_holder(&w, 2, &a.key, 1600) == 3);
        // A delayed revoke for the earlier acquisition cannot cancel this new lift.
        SstProp stale = ev(profile, 40, SST_PROP_REVOKE, 10); stale.holder = 2;
        CHECK(!sst_prop_local_revoke(&w.local[3], &stale, 3));
    }
}

// Outside the window the first holder keeps it, even against a lower ID.
static void late_contender(void) {
    World w; world(&w);
    SstProp held = ev(SST_PROP_PROFILE, 7, SST_PROP_CARRY, 1);
    CHECK(emit(&w, 4, &held, 1000));
    SstProp grab = ev(SST_PROP_PROFILE, 7, SST_PROP_CARRY, 1);
    CHECK(emit(&w, 1, &grab, 1000 + SST_PROP_CONTEST_MS + 1));
    CHECK(w.release[1] && !w.release[4] && w.revokes[1] == 1);
    for (uint16_t v = 1; v <= 3; v++) CHECK(seen_holder(&w, v, &held.key, 1300) == 4);
    // Resent revokes are spaced; repeated suppressed carries from an old client do not flood.
    SstPropVerdict v;
    for (unsigned i = 0; i < 5; i++) {
        SstProp spam = ev(SST_PROP_PROFILE, 7, SST_PROP_CARRY, 2 + i);
        v = sst_prop_arbitrate(&w.host, "team", 1, &spam, 1300 + i);
        CHECK(!v.forward && !v.revoke);
    }
    SstProp spam = ev(SST_PROP_PROFILE, 7, SST_PROP_CARRY, 9);
    v = sst_prop_arbitrate(&w.host, "team", 1, &spam, 1300 + SST_PROP_REVOKE_MS);
    CHECK(!v.forward && v.revoke && v.revoke_to == 1 && v.revoke_event.holder == 4 && v.revoke_event.sequence == 9);
    // Non-holders cannot place, throw, drop or break the held object.
    SstProp other = ev(SST_PROP_PROFILE, 7, SST_PROP_PLACE, 10);
    CHECK(!sst_prop_arbitrate(&w.host, "team", 2, &other, 1400).forward);
    other.phase = SST_PROP_BREAK; CHECK(!sst_prop_arbitrate(&w.host, "team", 2, &other, 1400).forward);
    other.phase = SST_PROP_DROP; CHECK(!sst_prop_arbitrate(&w.host, "team", 2, &other, 1400).forward);
    other = ev(SST_PROP_PROFILE, 7, SST_PROP_THROW, 11); v = sst_prop_arbitrate(&w.host, "team", 2, &other, 1400);
    CHECK(!v.forward && v.revoke && v.revoke_to == 2);
    // Another team in the same room is a different game world.
    SstProp mine = ev(SST_PROP_PROFILE, 7, SST_PROP_CARRY, 1);
    CHECK(sst_prop_arbitrate(&w.host, "other", 2, &mine, 1400).forward);
    // A stale holder (no refresh for1.5s) no longer blocks.
    grab.sequence = 50; v = sst_prop_arbitrate(&w.host, "team", 1, &grab, 1000 + SST_PROP_FRESH_MS + 1);
    CHECK(v.forward && !v.revoke);
    // Holder departure releases immediately.
    SstPropArbiter a = {0}; SstProp p = ev(SST_PROP_PROFILE, 8, SST_PROP_CARRY, 1);
    CHECK(sst_prop_arbitrate(&a, "team", 4, &p, 1000).forward);
    CHECK(!sst_prop_arbitrate(&a, "team", 3, &p, 1500).forward);
    sst_prop_arbiter_release(&a, 4);
    CHECK(sst_prop_arbitrate(&a, "team", 3, &p, 1501).forward);
}

static unsigned snaps; static SstProp snap;
static void collect(const SstProp *p, void *user) { (void)user; snaps++; snap = *p; }

static void settled_and_broken(void) {
    SstPropArbiter a = {0};
    SstProp c = ev(SST_PROP_BARREL_PROFILE, 9, SST_PROP_CARRY, 1);
    CHECK(sst_prop_arbitrate(&a, "team", 2, &c, 1000).forward);
    SstProp pl = ev(SST_PROP_BARREL_PROFILE, 9, SST_PROP_PLACE, 2); pl.pos[0] = pl.matrix[3] = 77;
    CHECK(sst_prop_arbitrate(&a, "team", 2, &pl, 1100).forward);
    snaps = 0; sst_prop_arbiter_snapshots(&a, "team", &hall, collect, NULL);
    CHECK(snaps == 1 && snap.phase == SST_PROP_PLACE && snap.pos[0] == 77 && !snap.from);
    snaps = 0; sst_prop_arbiter_snapshots(&a, "other", &hall, collect, NULL); CHECK(!snaps);
    // A bystander's stale announcement is relayed (receivers reject it) but never becomes host truth.
    SstProp stale = ev(SST_PROP_BARREL_PROFILE, 9, SST_PROP_PLACE, 1);
    CHECK(sst_prop_arbitrate(&a, "team", 4, &stale, 1150).forward);
    snaps = 0; sst_prop_arbiter_snapshots(&a, "team", &hall, collect, NULL);
    CHECK(snaps == 1 && snap.pos[0] == 77);
    SstProp again = pl; again.sequence = 3; again.pos[0] = again.matrix[3] = 78; // the placer's own update
    CHECK(sst_prop_arbitrate(&a, "team", 2, &again, 1160).forward);
    snaps = 0; sst_prop_arbiter_snapshots(&a, "team", &hall, collect, NULL); CHECK(snaps == 1 && snap.pos[0] == 78);
    // Snapshot reaches a late arrival and is accepted by its fresh receiver state.
    SstPropState late = {0}; sst_props_begin(&late, &hall, 5);
    sst_prop_arbiter_snapshots(&a, "team", &hall, collect, NULL);
    CHECK(sst_props_snapshot(&late, &snap, 2000));
    // Any player breaks the resting barrel; tombstone drops everything afterwards.
    SstProp br = ev(SST_PROP_BARREL_PROFILE, 9, SST_PROP_BREAK, 1);
    CHECK(sst_prop_arbitrate(&a, "team", 3, &br, 1200).forward);
    CHECK(!sst_prop_arbitrate(&a, "team", 3, &br, 1201).forward); // duplicate
    c.sequence = 5; CHECK(!sst_prop_arbitrate(&a, "team", 1, &c, 1202).forward);
    pl.sequence = 6; CHECK(!sst_prop_arbitrate(&a, "team", 2, &pl, 1203).forward);
    snaps = 0; sst_prop_arbiter_snapshots(&a, "team", &hall, collect, NULL);
    CHECK(snaps == 1 && snap.phase == SST_PROP_BREAK);
    CHECK(sst_props_snapshot(&late, &snap, 2001));
    // Tombstones survive a breaker's departure but not the area emptying (native respawn).
    sst_prop_arbiter_release(&a, 3);
    snaps = 0; sst_prop_arbiter_snapshots(&a, "team", &hall, collect, NULL); CHECK(snaps == 1);
    SstPropSeat seat = {.team = "team", .scene = hall}; seat.scene.entrance = 9; // entrance is not identity
    sst_prop_arbiter_prune(&a, &seat, 1);
    snaps = 0; sst_prop_arbiter_snapshots(&a, "team", &hall, collect, NULL); CHECK(snaps == 1);
    sst_prop_arbiter_prune(&a, NULL, 0);
    snaps = 0; sst_prop_arbiter_snapshots(&a, "team", &hall, collect, NULL); CHECK(!snaps);
    CHECK(sst_prop_arbitrate(&a, "team", 1, &c, 3000).forward);
    // Capacity: never evicts, fails open to the legacy receiver rule.
    sst_prop_arbiter_reset(&a);
    for (unsigned i = 0; i < SST_PROP_HOLDS; i++) {
        SstProp q = ev(SST_PROP_PROFILE, 1000 + i, SST_PROP_PLACE, 1); CHECK(sst_prop_arbitrate(&a, "team", 1, &q, 1).forward);
    }
    SstProp extra = ev(SST_PROP_PROFILE, 5000, SST_PROP_CARRY, 1);
    CHECK(sst_prop_arbitrate(&a, "team", 1, &extra, 2).forward);
    CHECK(sst_prop_arbitrate(&a, "team", 2, &extra, 2).forward); // untracked: receivers resolve it
    // Invalid input never mutates.
    SstPropVerdict v = sst_prop_arbitrate(&a, "team", 0, &extra, 2); CHECK(!v.forward && !v.revoke);
    SstProp rv = ev(SST_PROP_PROFILE, 1, SST_PROP_REVOKE, 1); rv.holder = 2;
    v = sst_prop_arbitrate(&a, "team", 1, &rv, 2); CHECK(!v.forward);
}

// Carrying through a loading zone: both sides end in the same state.
static void room_change(uint16_t profile) {
    World w; world(&w);
    SstProp placed = ev(profile, 12, SST_PROP_PLACE, 1); placed.pos[0] = placed.matrix[3] = 40;
    CHECK(emit(&w, 1, &placed, 900));
    SstProp lift = ev(profile, 12, SST_PROP_CARRY, 5);
    CHECK(emit(&w, 3, &lift, 1000));
    SstProp other = ev(profile, 13, SST_PROP_PLACE, 6); CHECK(emit(&w, 3, &other, 1000)); // settled: never dropped
    SstScene next = hall; next.room = 1;
    SstProp drops[SST_PROP_LOCAL];
    SstScene same = hall; same.entrance = 7;
    CHECK(sst_prop_local_leave(&w.local[3], &same, drops, SST_PROP_LOCAL) == 0); // same area: no drop
    size_t n = sst_prop_local_leave(&w.local[3], &next, drops, SST_PROP_LOCAL);
    CHECK(n == 1 && drops[0].phase == SST_PROP_DROP && drops[0].sequence == 6 &&
          sst_prop_key_equal(&drops[0].key, &lift.key));
    uint8_t b[SST_PROP_EVENT_WIRE_MAX]; SstProp wire;
    size_t len = sst_prop_event_encode(&drops[0], b, sizeof b); CHECK(len && sst_prop_event_decode(b, len, &wire));
    // DROP is sent in the old area, before the SCENE frame (ledger already adopted next).
    SstPropVerdict v = sst_prop_arbitrate(&w.host, "team", 3, &wire, 1100); CHECK(v.forward && !v.revoke);
    SstProp out;
    for (uint16_t to = 1; to <= 4; to++) if (to != 3) {
        SstProp copy = wire; copy.received_ms = 1100;
        CHECK(sst_props_update(&w.view[to], 3, 1, &copy, 1100));
        CHECK(!sst_props_get(&w.view[to], &lift.key, 1100, &out)); // legacy bridge: restore rest pose
        CHECK(sst_props_get_any(&w.view[to], &lift.key, 1100, &out) && out.phase == SST_PROP_DROP);
    }
    // No 1.5s wait: someone else can take it right away, everywhere.
    SstProp take = ev(profile, 12, SST_PROP_CARRY, 1); CHECK(emit(&w, 4, &take, 1101));
    CHECK(!w.release[4] && seen_holder(&w, 1, &take.key, 1101) == 4 && seen_holder(&w, 2, &take.key, 1101) == 4);
    // A late arrival (or the carrier coming back) gets the area's settled placement, as stayers see it.
    snaps = 0; sst_prop_arbiter_snapshots(&w.host, "team", &hall, collect, NULL);
    CHECK(snaps == 2);
    // The returning carrier's ledger has nothing stale: a delayed revoke cannot apply.
    SstProp stale = ev(profile, 12, SST_PROP_REVOKE, 5); stale.holder = 1;
    CHECK(!sst_prop_local_revoke(&w.local[3], &stale, 3));
    // Revoked holds never produce a DROP; nor does leaving with no next scene beyond the drops.
    World r; world(&r);
    SstProp x = ev(profile, 20, SST_PROP_CARRY, 1), y = ev(profile, 20, SST_PROP_CARRY, 1);
    CHECK(emit(&r, 2, &x, 1000)); CHECK(emit(&r, 1, &y, 1050));
    CHECK(r.release[2]);
    CHECK(sst_prop_local_leave(&r.local[2], &next, drops, SST_PROP_LOCAL) == 0);
    CHECK(sst_prop_local_leave(&r.local[1], NULL, drops, SST_PROP_LOCAL) == 1); // disconnect / title
    CHECK(!r.local[1].initialized);
    // Thrown and still airborne at the loading zone: dropped too.
    SstPropLocal l = {0}; SstProp t = ev(profile, 21, SST_PROP_THROW, 4);
    CHECK(sst_prop_local_outgoing(&l, &t));
    CHECK(sst_prop_local_leave(&l, &next, drops, 1) == 1 && drops[0].sequence == 5 &&
          drops[0].velocity[2] == 0 && sst_prop_event_valid(&drops[0]));
}

// What the bridge does with an own sample (prop_send): ledger, then the sender's own receiver
// state, then the wire. A CARRY its own state refuses because a teammate's hold is active never
// reaches the host, so no REVOKE can come: the ledger yields instead (release[from], the native
// put-down) exactly as a REVOKE would have made it.
static bool own(World *w, uint16_t from, const SstProp *p, uint64_t now) {
    SstPropLocal approved = w->local[from];
    if (!sst_prop_local_outgoing(&w->local[from], p)) return false;
    if (!sst_props_update(&w->view[from], from, 1, p, now)) {
        SstProp owner;
        if (p->phase == SST_PROP_CARRY && sst_props_get_any(&w->view[from], &p->key, now, &owner) &&
            sst_prop_local_yield(&w->local[from], p, &owner, from)) { w->release[from] = true; return false; }
        w->local[from] = approved; return false;
    }
    return emit(w, from, p, now); // asks the ledger again: the same answer for an approved sample
}
// A paused carrier resumes after a teammate lifted the parked object.
static void resumed_carrier(uint16_t profile) {
    for (unsigned higher = 0; higher < 2; higher++) {
        World w; world(&w); uint16_t paused = higher ? 4 : 2, taker = higher ? 2 : 4;
        SstProp carry = ev(profile, 30, SST_PROP_CARRY, 1);
        CHECK(own(&w, paused, &carry, 1000)); carry.sequence = 2; CHECK(own(&w, paused, &carry, 1033));
        SstProp take = ev(profile, 30, SST_PROP_CARRY, 1);
        CHECK(own(&w, taker, &take, 5000) && !w.release[taker] && !w.release[paused]);
        take.sequence = 2; CHECK(own(&w, taker, &take, 5390));
        unsigned forwarded = w.forwarded; carry.sequence = 3;
        // Higher ID: refused locally, nothing reached the host. Lower ID: sent, and the host revoked it.
        CHECK(own(&w, paused, &carry, 5400) == !higher && w.release[paused]);
        CHECK(w.forwarded == forwarded && w.revokes[paused] == (higher ? 0u : 1u) && !w.revokes[taker]);
        for (uint16_t to = 1; to <= 4; to++)
            if (higher || to != paused) CHECK(seen_holder(&w, to, &carry.key, 5400) == taker);
        // Either way the loser is silent from here: CARRY, the put-down PLACE, then nothing to drop.
        carry.sequence = 4; CHECK(!own(&w, paused, &carry, 5433) && w.forwarded == forwarded);
        SstProp revoke = carry; revoke.phase = SST_PROP_REVOKE; revoke.holder = taker;
        CHECK(!sst_prop_local_revoke(&w.local[paused], &revoke, paused)); // a late REVOKE: no second put-down
        SstProp place = ev(profile, 30, SST_PROP_PLACE, 5);
        CHECK(!own(&w, paused, &place, 5600) && w.forwarded == forwarded);
        SstScene next = hall; next.room = 1; SstProp drops[SST_PROP_LOCAL];
        CHECK(sst_prop_local_leave(&w.local[paused], &next, drops, SST_PROP_LOCAL) == 0);
        CHECK(seen_holder(&w, 1, &carry.key, 5600) == taker);
    }
    // A fresh lift while a teammate's THROW is in flight is only refused (as before the yield):
    // no put-down, and the lift starts once the flight has landed.
    for (unsigned higher = 0; higher < 2; higher++) {
        World w; world(&w); uint16_t lifter = higher ? 4 : 1, thrower = 2;
        SstProp hold = ev(profile, 33, SST_PROP_CARRY, 1), fly = ev(profile, 33, SST_PROP_THROW, 2);
        CHECK(own(&w, thrower, &hold, 1000) && own(&w, thrower, &fly, 1100));
        SstProp lift = ev(profile, 33, SST_PROP_CARRY, 1);
        CHECK(!own(&w, lifter, &lift, 1110) && !w.release[lifter]);
        lift.sequence = 2; CHECK(!own(&w, lifter, &lift, 1143) && !w.release[lifter]);
        SstProp land = ev(profile, 33, SST_PROP_PLACE, 3);
        CHECK(own(&w, thrower, &land, 1300));
        unsigned forwarded = w.forwarded; lift.sequence = 3;
        CHECK(own(&w, lifter, &lift, 1310) && w.forwarded == forwarded + 1 && !w.release[lifter]);
        CHECK(seen_holder(&w, thrower, &lift.key, 1310) == lifter);
    }
    // A fresh lift of an object a teammate is carrying now: the lowest ID wins. With the lower ID
    // the lift goes out and the host revokes the carrier. With the higher ID the lifter's own state
    // refuses it, nothing reaches the host and no REVOKE comes: it yields at once (native put-down,
    // as in 0132) instead of keeping a second copy in hand, and its put-down stays off the wire.
    for (unsigned higher = 0; higher < 2; higher++) {
        World w; world(&w); uint16_t lifter = higher ? 4 : 1, carrier = 2;
        SstProp hold = ev(profile, 35, SST_PROP_CARRY, 1);
        CHECK(own(&w, carrier, &hold, 1000)); hold.sequence = 2; CHECK(own(&w, carrier, &hold, 1033));
        unsigned forwarded = w.forwarded;
        SstProp lift = ev(profile, 35, SST_PROP_CARRY, 1);
        if (!higher) {
            CHECK(own(&w, lifter, &lift, 1040) && w.release[carrier] && !w.release[lifter]);
            CHECK(seen_holder(&w, 3, &hold.key, 1040) == lifter);
            continue;
        }
        CHECK(!own(&w, lifter, &lift, 1040) && w.release[lifter] && !w.release[carrier] && w.forwarded == forwarded);
        lift.sequence = 2; CHECK(!own(&w, lifter, &lift, 1073) && w.forwarded == forwarded);
        SstProp place = ev(profile, 35, SST_PROP_PLACE, 3);
        CHECK(!own(&w, lifter, &place, 1100) && w.forwarded == forwarded);
        CHECK(seen_holder(&w, 3, &hold.key, 1100) == carrier);
        // The next lift is a new acquisition; the teammate has put the object down by then.
        hold.sequence = 3; hold.phase = SST_PROP_PLACE; CHECK(own(&w, carrier, &hold, 1200));
        w.release[lifter] = false; lift.sequence = 4;
        CHECK(own(&w, lifter, &lift, 1300) && !w.release[lifter] && seen_holder(&w, 3, &hold.key, 1300) == lifter);
    }
    // A paused carrier whose pot a teammate broke meanwhile: its resumed CARRY meets the tombstone.
    // It yields (native put-down; the BREAK then deletes the copy) and stays silent.
    for (unsigned higher = 0; higher < 2; higher++) {
        World w; world(&w); uint16_t paused = higher ? 4 : 1, breaker = 2;
        SstProp carry = ev(profile, 34, SST_PROP_CARRY, 1);
        CHECK(own(&w, paused, &carry, 1000)); carry.sequence = 2; CHECK(own(&w, paused, &carry, 1033));
        SstProp brk = ev(profile, 34, SST_PROP_BREAK, 1);
        CHECK(own(&w, breaker, &brk, 5000));
        unsigned forwarded = w.forwarded; carry.sequence = 3;
        CHECK(!own(&w, paused, &carry, 5010) && w.release[paused] && w.forwarded == forwarded);
        carry.sequence = 4; CHECK(!own(&w, paused, &carry, 5043) && w.forwarded == forwarded);
        SstProp place = ev(profile, 34, SST_PROP_PLACE, 5);
        CHECK(!own(&w, paused, &place, 5200) && w.forwarded == forwarded);
    }
    // Yield needs a held, unrevoked claim: nothing to yield for an unknown key or a second time.
    SstPropLocal l; sst_prop_local_reset(&l);
    SstProp carry = ev(profile, 31, SST_PROP_CARRY, 1), other = ev(profile, 32, SST_PROP_CARRY, 2);
    SstProp taken = ev(profile, 31, SST_PROP_CARRY, 9); taken.from = 2;
    CHECK(!sst_prop_local_yield(&l, &carry, &taken, 3) && !sst_prop_local_yield(NULL, &carry, &taken, 3));
    SstProp flying = taken; flying.phase = SST_PROP_THROW;
    SstProp broken = taken; broken.phase = SST_PROP_BREAK;
    CHECK(sst_prop_local_outgoing(&l, &carry) && !sst_prop_local_yield(&l, &carry, &flying, 3) &&
          !sst_prop_local_yield(&l, &carry, &broken, 3)); // a fresh lift yields only to a live CARRY
    carry.sequence = 2; CHECK(sst_prop_local_outgoing(&l, &carry));
    CHECK(!sst_prop_local_yield(&l, &other, &taken, 3) && !sst_prop_local_yield(&l, &carry, NULL, 3));
    CHECK(!sst_prop_local_yield(&l, &carry, &taken, 2));                 // my own hold is no teammate's
    SstProp settled = taken; settled.phase = SST_PROP_PLACE;
    CHECK(!sst_prop_local_yield(&l, &carry, &settled, 3));               // a resting object: no yield
    SstProp snapshot = taken; snapshot.from = 0;
    CHECK(!sst_prop_local_yield(&l, &carry, &snapshot, 3));              // a sender0 CARRY is not a hold
    CHECK(sst_prop_local_yield(&l, &carry, &taken, 3) && !sst_prop_local_yield(&l, &carry, &taken, 3));
    CHECK(!sst_prop_local_outgoing(&l, &carry));
}

static void ledger_bounds(void) {
    SstPropLocal l = {0}; SstProp drops[SST_PROP_LOCAL + 2];
    for (unsigned i = 0; i < SST_PROP_LOCAL + 2; i++) {
        SstProp p = ev(SST_PROP_PROFILE, 200 + i, SST_PROP_CARRY, 1);
        CHECK(sst_prop_local_outgoing(&l, &p)); // fail open beyond capacity
    }
    SstScene next = hall; next.layer = 2;
    CHECK(sst_prop_local_leave(&l, &next, drops, SST_PROP_LOCAL + 2) == SST_PROP_LOCAL);
    CHECK(sst_prop_local_leave(&l, &hall, drops, 0) == 0);
    SstProp p = ev(SST_PROP_PROFILE, 1, SST_PROP_CARRY, 1);
    CHECK(sst_prop_local_outgoing(&l, &p));
    SstProp rv = ev(SST_PROP_PROFILE, 1, SST_PROP_REVOKE, 1); rv.holder = 5;
    CHECK(!sst_prop_local_revoke(&l, &rv, 5));  // naming myself as winner is not a revoke
    rv.holder = 0; CHECK(!sst_prop_local_revoke(&l, &rv, 5));
    rv.holder = 2; rv.scene.room = 3; rv.key.room = 3; CHECK(!sst_prop_local_revoke(&l, &rv, 5));
    rv = ev(SST_PROP_PROFILE, 1, SST_PROP_REVOKE, 1); rv.holder = 2;
    CHECK(sst_prop_local_revoke(&l, &rv, 5) && !sst_prop_local_revoke(&l, &rv, 5));
    SstProp brk = ev(SST_PROP_PROFILE, 1, SST_PROP_BREAK, 2);
    CHECK(!sst_prop_local_outgoing(&l, &brk)); // loser cannot destroy the winner's object
    CHECK(sst_prop_local_outgoing(&l, &brk));  // its revoked acquisition ended; a later break is ordinary
    CHECK(!sst_prop_local_outgoing(&l, &rv));
}

int main(void) {
    for (unsigned c = 0; c < 3; c++) { simultaneous(profiles[c]); room_change(profiles[c]); resumed_carrier(profiles[c]); }
    late_contender(); settled_and_broken(); ledger_bounds();
    printf("prop contention PASS (%u checks): deterministic host arbitration both orders, loser release/suppression, "
           "late contender, tombstones/snapshots/prune, room-change DROP and resumed-carrier yield for small/big/barrel\n", checks);
    return 0;
}
