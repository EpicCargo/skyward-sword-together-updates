// COOP-REMAINING item 5: what the carrier's ledger, the host arbiter and every receiver end with
// when a carry ends some way other than an ordinary put-down. Public CPU state only; a tiny
// in-process "network" applies the host verdicts to every receiver (as prop_contention_test).
#include "../src/sst_props.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned checks;
#define CHECK(x) do { assert(x); checks++; } while (0)
static const SstScene hall = {.stage = "F001r", .room = 0, .layer = 1, .entrance = 2};
static const uint16_t profiles[] = {SST_PROP_PROFILE, SST_PROP_BIG_PROFILE, SST_PROP_BARREL_PROFILE};

static SstProp ev(uint16_t profile, SstPropPhase phase, uint32_t sequence) {
    SstProp p = {.scene = hall, .key = {.placed_id = 12, .profile = profile, .params = 0xffffff8fu,
        .room = 0, .layer = 1}, .sequence = sequence, .pose_tick = 10, .phase = phase,
        .matrix = {1, 0, 0, 5, 0, 1, 0, 100, 0, 0, 1, 5}, .pos = {5, 100, 5}};
    if (phase == SST_PROP_THROW) p.velocity[2] = 500;
    return p;
}
typedef struct {
    SstPropArbiter host;
    SstPropState view[5];
    SstPropLocal local[5];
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
// Host verdict for an already approved event, applied to every other receiver.
static bool deliver(World *w, uint16_t from, const SstProp *p, uint64_t now) {
    SstPropVerdict v = sst_prop_arbitrate(&w->host, "team", from, p, now);
    if (v.revoke && sst_prop_local_revoke(&w->local[v.revoke_to], &v.revoke_event, v.revoke_to))
        w->release[v.revoke_to] = true;
    if (!v.forward) return false;
    w->forwarded++;
    for (uint16_t to = 1; to <= 4; to++) if (to != from) {
        SstProp copy = *p; copy.received_ms = now;
        (void)sst_props_update(&w->view[to], from, 1, &copy, now);
    }
    return true;
}
static bool emit(World *w, uint16_t from, const SstProp *p, uint64_t now) {
    return sst_prop_local_outgoing(&w->local[from], p) && deliver(w, from, p, now);
}
// What `viewer` presents for the object: 0 = nothing (native rest), else the phase; *from = sender.
static unsigned shown(const World *w, uint16_t viewer, const SstProp *p, uint64_t now, uint16_t *from) {
    SstProp out;
    if (!sst_props_get_any(&w->view[viewer], &p->key, now, &out)) return 0;
    if (from) *from = out.from;
    return out.phase;
}
static unsigned snaps; static SstProp snap;
static void collect(const SstProp *p, void *user) { (void)user; snaps++; snap = *p; }
static unsigned snapshots(World *w) {
    snaps = 0; sst_prop_arbiter_snapshots(&w->host, "team", &hall, collect, NULL); return snaps;
}
static bool ledger_holds(const World *w, uint16_t id) {
    for (unsigned i = 0; i < SST_PROP_LOCAL; i++) if (w->local[id].tracks[i].used) return true;
    return false;
}

// The carrier's bridge is paused (cutscene/event, item pouch, map, pause menu): its CARRY stream
// just stops. Expiry is the only mechanism here; nothing is sent.
static void paused_carrier(uint16_t profile) {
    World w; world(&w); uint16_t from = 0;
    SstProp carry = ev(profile, SST_PROP_CARRY, 1);
    CHECK(emit(&w, 2, &carry, 1000));
    carry.sequence = 2; CHECK(emit(&w, 2, &carry, 1033));
    // Still presented inside the freshness window, parked right after it, on every receiver.
    for (uint16_t to = 1; to <= 4; to++) if (to != 2) {
        CHECK(shown(&w, to, &carry, 1033 + SST_PROP_FRESH_MS, &from) == SST_PROP_CARRY && from == 2);
        CHECK(!shown(&w, to, &carry, 1034 + SST_PROP_FRESH_MS, NULL));
    }
    CHECK(!snapshots(&w)); // a late arrival sees the native rest too
    // Resume still holding, nobody touched it: the same acquisition simply continues.
    World kept = w; carry.sequence = 3;
    CHECK(emit(&kept, 2, &carry, 9000) && !kept.release[2]);
    for (uint16_t to = 1; to <= 4; to++) if (to != 2)
        CHECK(shown(&kept, to, &carry, 9000, &from) == SST_PROP_CARRY && from == 2);
    // A teammate lifts the parked object during the pause: no contest window, no revoke for them.
    SstProp take = ev(profile, SST_PROP_CARRY, 1);
    CHECK(emit(&w, 4, &take, 5000) && !w.release[4] && !w.release[2]);
    // The paused carrier resumes later (past the 250 ms contest window), still holding natively:
    // the host suppresses and revokes it, even
    // though it has the lower ID, and it must put the object down natively.
    take.sequence = 2; CHECK(emit(&w, 4, &take, 5390));
    carry.sequence = 3;
    unsigned forwarded = w.forwarded;
    CHECK(!emit(&w, 2, &carry, 5400) && w.release[2] && w.forwarded == forwarded);
    for (uint16_t to = 1; to <= 3; to += 2)
        CHECK(shown(&w, to, &carry, 5400, &from) == SST_PROP_CARRY && from == 4);
    // Its revoked put-down, DROP on leaving, or BREAK never reaches anyone.
    SstProp place = ev(profile, SST_PROP_PLACE, 4);
    CHECK(!sst_prop_local_outgoing(&w.local[2], &place) && !ledger_holds(&w, 2));
    SstScene next = hall; next.room = 1; SstProp drops[SST_PROP_LOCAL];
    CHECK(sst_prop_local_leave(&w.local[2], &next, drops, SST_PROP_LOCAL) == 0);
}

// Natural releases while playing (bomb blast, damage knockback, ledge grab, water): the object
// is put down, flung, or shatters in Link's hands. Each shape ends the hold everywhere at once.
static void native_releases(uint16_t profile) {
    uint16_t from = 0;
    { // put down / dropped in place
        World w; world(&w);
        SstProp carry = ev(profile, SST_PROP_CARRY, 1), place = ev(profile, SST_PROP_PLACE, 2);
        place.pos[1] = place.matrix[7] = 0;
        CHECK(emit(&w, 2, &carry, 1000) && emit(&w, 2, &place, 1040) && !ledger_holds(&w, 2));
        for (uint16_t to = 1; to <= 4; to++) if (to != 2)
            CHECK(shown(&w, to, &carry, 60000, &from) == SST_PROP_PLACE && from == 2);
        CHECK(snapshots(&w) == 1 && snap.phase == SST_PROP_PLACE && snap.pos[1] == 0);
        SstProp take = ev(profile, SST_PROP_CARRY, 1); CHECK(emit(&w, 3, &take, 1041) && !w.release[3]);
    }
    { // flung, then comes to rest
        World w; world(&w);
        SstProp carry = ev(profile, SST_PROP_CARRY, 1), fly = ev(profile, SST_PROP_THROW, 2);
        SstProp land = ev(profile, SST_PROP_PLACE, 4); land.pos[0] = land.matrix[3] = 300; land.pos[1] = land.matrix[7] = 0;
        CHECK(emit(&w, 2, &carry, 1000) && emit(&w, 2, &fly, 1040));
        SstProp grab = ev(profile, SST_PROP_CARRY, 1);
        CHECK(!emit(&w, 3, &grab, 1050) && w.release[3]); // nobody lifts it out of the air
        fly.sequence = 3; CHECK(emit(&w, 2, &fly, 1073) && emit(&w, 2, &land, 1500) && !ledger_holds(&w, 2));
        for (uint16_t to = 1; to <= 4; to++) if (to != 2)
            CHECK(shown(&w, to, &carry, 60000, &from) == SST_PROP_PLACE && from == 2);
        CHECK(snapshots(&w) == 1 && snap.pos[0] == 300);
    }
    { // shatters while held: a tombstone until the area reloads
        World w; world(&w);
        SstProp carry = ev(profile, SST_PROP_CARRY, 1), brk = ev(profile, SST_PROP_BREAK, 2);
        CHECK(emit(&w, 2, &carry, 1000) && emit(&w, 2, &brk, 1040) && !ledger_holds(&w, 2));
        for (uint16_t to = 1; to <= 4; to++) if (to != 2)
            CHECK(shown(&w, to, &carry, 60000, NULL) == SST_PROP_BREAK);
        SstProp take = ev(profile, SST_PROP_CARRY, 1);
        unsigned forwarded = w.forwarded;
        (void)emit(&w, 3, &take, 1041); CHECK(w.forwarded == forwarded);
        CHECK(snapshots(&w) == 1 && snap.phase == SST_PROP_BREAK);
    }
}

// The thrower disconnects, or walks through a loading zone, while the object is in the air.
static void orphaned_throw(uint16_t profile) {
    uint16_t from = 0;
    for (unsigned leave = 0; leave < 2; leave++) {
        World w; world(&w);
        SstProp carry = ev(profile, SST_PROP_CARRY, 1), fly = ev(profile, SST_PROP_THROW, 2);
        CHECK(emit(&w, 2, &carry, 1000) && emit(&w, 2, &fly, 1040));
        for (uint16_t to = 1; to <= 4; to++) if (to != 2)
            CHECK(shown(&w, to, &carry, 1040, &from) == SST_PROP_THROW && from == 2);
        if (leave) {
            // Loading zone: the ledger's DROP goes out before SCENE.
            SstScene next = hall; next.room = 1; SstProp drops[SST_PROP_LOCAL];
            CHECK(sst_prop_local_leave(&w.local[2], &next, drops, SST_PROP_LOCAL) == 1);
            CHECK(drops[0].phase == SST_PROP_DROP && drops[0].sequence == 3 && drops[0].velocity[2] == 0);
            CHECK(deliver(&w, 2, &drops[0], 1060));
            for (uint16_t to = 1; to <= 4; to++) if (to != 2)
                CHECK(shown(&w, to, &carry, 1060, &from) == SST_PROP_DROP && from == 2);
        } else {
            // Disconnect: no event at all. The host releases; receivers retire the sender.
            sst_prop_arbiter_release(&w.host, 2);
            SstPropPresence live[3] = {{1, 1}, {3, 1}, {4, 1}};
            for (uint16_t to = 1; to <= 4; to++) if (to != 2) {
                CHECK(sst_props_roster(&w.view[to], live, 3));
                CHECK(!shown(&w, to, &carry, 1060, NULL));
                // A late sample of the old stream cannot bring the flight back.
                SstProp late = fly; late.sequence = 9; late.received_ms = 1061;
                CHECK(!sst_props_update(&w.view[to], 2, 1, &late, 1061));
            }
        }
        // Either way the area's authority is the native rest, and the object is free at once.
        CHECK(!snapshots(&w));
        SstProp take = ev(profile, SST_PROP_CARRY, 1);
        CHECK(emit(&w, 3, &take, 1061) && !w.release[3]);
        CHECK(shown(&w, 1, &carry, 1061, &from) == SST_PROP_CARRY && from == 3);
    }
}

// A carrier whose claim went stale (bridge paused or bindings wiped) and who later releases or
// leaves: its late PLACE/DROP must not move an object a teammate has since taken or placed.
static void stale_claim(uint16_t profile) {
    uint16_t from = 0;
    World w; world(&w);
    SstProp carry = ev(profile, SST_PROP_CARRY, 1);
    CHECK(emit(&w, 2, &carry, 1000));
    SstProp take = ev(profile, SST_PROP_CARRY, 1), put = ev(profile, SST_PROP_PLACE, 2);
    put.pos[0] = put.matrix[3] = 80; put.pos[1] = put.matrix[7] = 0;
    CHECK(emit(&w, 4, &take, 5000));
    // While the teammate holds it: suppressed at the host.
    SstProp drops[SST_PROP_LOCAL]; World held = w;
    CHECK(sst_prop_local_release(&held.local[2], drops, SST_PROP_LOCAL) == 1);
    CHECK(!deliver(&held, 2, &drops[0], 5010));
    CHECK(shown(&held, 1, &carry, 5010, &from) == SST_PROP_CARRY && from == 4);
    // After the teammate put it down somewhere else: forwarded, refused by every receiver, and
    // the host keeps the teammate's placement for late arrivals.
    CHECK(emit(&w, 4, &put, 5040));
    CHECK(sst_prop_local_release(&w.local[2], drops, SST_PROP_LOCAL) == 1 && !ledger_holds(&w, 2));
    (void)deliver(&w, 2, &drops[0], 5050);
    SstProp late = ev(profile, SST_PROP_PLACE, 9);
    (void)emit(&w, 2, &late, 5060);
    for (uint16_t to = 1; to <= 3; to += 2)
        CHECK(shown(&w, to, &carry, 5060, &from) == SST_PROP_PLACE && from == 4);
    CHECK(snapshots(&w) == 1 && snap.phase == SST_PROP_PLACE && snap.pos[0] == 80);
}

int main(void) {
    for (unsigned c = 0; c < 3; c++) {
        paused_carrier(profiles[c]); native_releases(profiles[c]); orphaned_throw(profiles[c]); stale_claim(profiles[c]);
    }
    printf("carry events PASS (%u checks): paused carrier expiry/resume/takeover, native release shapes, "
           "orphaned throw (disconnect and loading zone), stale claims, for small/big/barrel\n", checks);
    return 0;
}
