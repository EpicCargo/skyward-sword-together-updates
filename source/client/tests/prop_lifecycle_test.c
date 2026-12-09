// Throw / break / room-change drop / host snapshot receiver state. Public state only:
// no actor addresses, sockets, game or graphics.
#include "../src/sst_props.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static const uint16_t profiles[] = {SST_PROP_PROFILE, SST_PROP_BIG_PROFILE, SST_PROP_BARREL_PROFILE};
static unsigned checks;
#define CHECK(x) do { assert(x); checks++; } while (0)

static SstProp object(uint16_t profile, unsigned id, SstPropPhase phase, uint32_t sequence) {
    SstProp p = {.scene = {.stage = "F001r", .room = 1, .layer = 1, .entrance = 2},
        .key = {.placed_id = (uint16_t)id, .profile = profile, .params = 0xffffff80u, .room = 1, .layer = 1},
        .sequence = sequence, .pose_tick = 50, .phase = phase,
        .origin = {0, 0, 0}, .matrix = {1, 0, 0, 10, 0, 1, 0, 120, 0, 0, 1, 30}, .pos = {10, 120, 30}};
    return p;
}
static SstProp thrown(uint16_t profile, unsigned id, uint32_t sequence, float x) {
    SstProp p = object(profile, id, SST_PROP_THROW, sequence);
    p.matrix[3] = p.pos[0] = x; p.velocity[0] = 600; p.velocity[1] = 200;
    return p;
}

static void codec(void) {
    for (unsigned c = 0; c < 3; c++) {
        SstProp p = thrown(profiles[c], 5, 9, 400), out, sentinel = object(profiles[c], 1, SST_PROP_BREAK, 1), keep;
        uint8_t b[SST_PROP_EVENT_WIRE_MAX + 1], legacy[SST_PROP_WIRE_MAX];
        size_t n = sst_prop_event_encode(&p, b, sizeof b);
        CHECK(n == 103 + 5 + 12 && b[23] == SST_PROP_THROW);
        CHECK(sst_prop_event_decode(b, n, &out) && out.velocity[0] == 600 && out.velocity[1] == 200 && !out.holder);
        CHECK(!sst_prop_decode(b, n, &out));      // legacy decoder never accepts a lifecycle phase
        CHECK(!sst_prop_encode(&p, legacy, sizeof legacy)); // and the legacy encoder never emits one
        keep = sentinel;
        for (size_t i = 0; i < n; i++) CHECK(!sst_prop_event_decode(b, i, &sentinel) && !memcmp(&keep, &sentinel, sizeof keep));
        CHECK(!sst_prop_event_decode(b, n + 1, &sentinel));
        CHECK(!sst_prop_event_encode(&p, b, n - 1));
        SstProp q = object(profiles[c], 5, SST_PROP_BREAK, 3);
        n = sst_prop_event_encode(&q, b, sizeof b); CHECK(n == 108 && sst_prop_event_decode(b, n, &out) && out.phase == SST_PROP_BREAK);
        q.phase = SST_PROP_DROP; n = sst_prop_event_encode(&q, b, sizeof b); CHECK(n == 108 && sst_prop_event_decode(b, n, &out));
        q.phase = SST_PROP_PLACE; n = sst_prop_event_encode(&q, b, sizeof b); CHECK(n == 108 && sst_prop_event_decode(b, n, &out));
        q.phase = SST_PROP_REVOKE; q.holder = 7; n = sst_prop_event_encode(&q, b, sizeof b);
        CHECK(n == 110 && sst_prop_event_decode(b, n, &out) && out.holder == 7);
        q.holder = 0; CHECK(!sst_prop_event_valid(&q));
        q = object(profiles[c], 5, SST_PROP_BREAK, 3); q.holder = 2; CHECK(!sst_prop_event_valid(&q));
        q = object(profiles[c], 5, SST_PROP_BREAK, 3); q.velocity[2] = 1; CHECK(!sst_prop_event_valid(&q));
        q = object(profiles[c], 5, SST_PROP_CARRY, 3); CHECK(!sst_prop_event_valid(&q)); // CARRY stays on0x34
        q = p; q.velocity[0] = NAN; CHECK(!sst_prop_event_valid(&q));
        q = p; q.velocity[0] = 3001; q.velocity[1] = 0; CHECK(!sst_prop_event_valid(&q));
        q = p; q.matrix[3] = q.pos[0] = 3001; CHECK(!sst_prop_event_valid(&q)); // beyond throw reach
        q = p; q.matrix[3] = q.pos[0] = 2000; CHECK(sst_prop_event_valid(&q) && !sst_prop_valid(&(SstProp){0}));
        SstPropAdapter a; CHECK(sst_prop_adapter(profiles[c], p.key.params, &a) && a.profile == profiles[c]);
        CHECK(a.hold_reach == 512 && a.throw_reach >= 2000 && a.throw_speed > 0);
    }
    // Excluded barrel subtypes/quest modes and other families have no adapter.
    CHECK(!sst_prop_adapter(SST_PROP_BARREL_PROFILE, 0xffffff01u, NULL));
    CHECK(!sst_prop_adapter(SST_PROP_BARREL_PROFILE, 0xffffff40u, NULL));
    CHECK(!sst_prop_adapter(0x1b8, 0, NULL));
    // Largest event body stays far below the512-byte host frame, with host sender prefix.
    SstProp big = thrown(SST_PROP_PROFILE, 1, 1, 10); strcpy(big.scene.stage, "F123456");
    uint8_t b[SST_PROP_EVENT_WIRE_MAX];
    CHECK(sst_prop_event_encode(&big, b, sizeof b) == SST_PROP_EVENT_WIRE_MAX && 5 + 2 + SST_PROP_EVENT_WIRE_MAX <= 512);
}

static void throw_and_land(uint16_t profile) {
    SstPropState s = {0}; SstProp p = object(profile, 8, SST_PROP_CARRY, 1), out;
    sst_props_begin(&s, &p.scene, 1);
    CHECK(sst_props_update(&s, 3, 1, &p, 1000));
    SstProp t = thrown(profile, 8, 2, 100);
    CHECK(sst_props_update(&s, 3, 1, &t, 1100));
    CHECK(!sst_props_get(&s, &p.key, 1100, &out));            // legacy consumers never see flight
    CHECK(sst_props_get_any(&s, &p.key, 1100, &out) && out.phase == SST_PROP_THROW && out.velocity[0] == 600);
    float at[3];
    CHECK(sst_prop_flight_position(&out, 1150, 0, at) && fabsf(at[0] - 130) < 0.01f); // 50ms linear
    CHECK(sst_prop_flight_position(&out, 5000, 0, at) && fabsf(at[0] - 160) < 0.01f); // clamped to100ms
    CHECK(sst_prop_flight_position(&out, 1200, 1000, at) && fabsf(at[1] - (120 + 20 - 5)) < 0.01f);
    CHECK(!sst_prop_flight_position(&p, 1200, 0, at));
    // Nobody can grab a pot out of the air, not even a lower ID; no other thrower either.
    SstProp grab = object(profile, 8, SST_PROP_CARRY, 1);
    CHECK(!sst_props_update(&s, 1, 1, &grab, 1150));
    SstProp other = thrown(profile, 8, 1, 50); CHECK(!sst_props_update(&s, 2, 1, &other, 1150));
    SstProp breaker = object(profile, 8, SST_PROP_BREAK, 1); CHECK(!sst_props_update(&s, 2, 1, &breaker, 1150));
    // Further samples, then landing as an ordinary PLACE from the thrower.
    t = thrown(profile, 8, 3, 160); CHECK(sst_props_update(&s, 3, 1, &t, 1200));
    t.sequence = 2; CHECK(!sst_props_update(&s, 3, 1, &t, 1210)); // replay
    SstProp land = object(profile, 8, SST_PROP_PLACE, 4); land.matrix[3] = land.pos[0] = 300; land.matrix[7] = land.pos[1] = 0;
    CHECK(sst_props_update(&s, 3, 1, &land, 1300));
    CHECK(sst_props_get(&s, &p.key, 99999, &out) && out.phase == SST_PROP_PLACE && out.pos[0] == 300);
    // Landed object is ordinary again: another player may pick it up.
    grab.sequence = 2; CHECK(sst_props_update(&s, 1, 1, &grab, 1400));
    // A lost landing leaves a stale flight: it expires like carry, and long flights end too.
    SstPropState f = {0}; sst_props_begin(&f, &p.scene, 1);
    t = thrown(profile, 8, 1, 100); CHECK(sst_props_update(&f, 3, 1, &t, 1000));
    CHECK(sst_props_get_any(&f, &p.key, 2500, &out) && !sst_props_get_any(&f, &p.key, 2501, &out));
    for (uint32_t i = 2; i < 6; i++) { t.sequence = i; CHECK(sst_props_update(&f, 3, 1, &t, 1000 + (i - 1) * 1000)); }
    CHECK(!sst_props_get_any(&f, &p.key, 1000 + SST_PROP_FLIGHT_MAX_MS + 1, &out));
    // After a stale flight another player may lift it.
    grab.sequence = 9; CHECK(sst_props_update(&f, 1, 1, &grab, 1000 + SST_PROP_FLIGHT_MAX_MS + 1));
}

static void breaking(uint16_t profile) {
    SstPropState s = {0}; SstProp p = object(profile, 4, SST_PROP_CARRY, 1), out;
    SstPropPresence live[3] = {{1, 1}, {2, 1}, {3, 1}};
    sst_props_begin(&s, &p.scene, 1); CHECK(sst_props_roster(&s, live, 3));
    CHECK(sst_props_update(&s, 3, 1, &p, 1000));
    SstProp b = object(profile, 4, SST_PROP_BREAK, 1);
    CHECK(!sst_props_update(&s, 2, 1, &b, 1100)); // cannot break another player's held object
    SstProp t = thrown(profile, 4, 2, 200); CHECK(sst_props_update(&s, 3, 1, &t, 1100));
    b.sequence = 3; CHECK(sst_props_update(&s, 3, 1, &b, 1200)); // thrower's object shatters on impact
    CHECK(!sst_props_get(&s, &p.key, 1200, &out));
    CHECK(sst_props_get_any(&s, &p.key, 999999, &out) && out.phase == SST_PROP_BREAK && out.from == 3);
    // Tombstone: no stale/new stream revives it in this area load.
    SstProp again = object(profile, 4, SST_PROP_CARRY, 50);
    CHECK(!sst_props_update(&s, 1, 1, &again, 1300));
    again.phase = SST_PROP_PLACE; CHECK(!sst_props_update(&s, 3, 1, &again, 1300));
    SstProp drop = object(profile, 4, SST_PROP_DROP, 60); CHECK(!sst_props_update(&s, 3, 1, &drop, 1300));
    // Survives breaker's departure, forget and retirement.
    sst_props_forget(&s, 3, 1);
    CHECK(sst_props_get_any(&s, &p.key, 1400, &out) && out.phase == SST_PROP_BREAK);
    SstPropPresence two[2] = {{1, 1}, {2, 1}}; CHECK(sst_props_roster(&s, two, 2));
    CHECK(sst_props_get_any(&s, &p.key, 1400, &out) && out.phase == SST_PROP_BREAK);
    // A room reload (new generation) respawns the native object and clears the tombstone.
    sst_props_begin(&s, &p.scene, 2); CHECK(!sst_props_get_any(&s, &p.key, 1500, &out));
    // Any player may break a resting (placed or never-moved) object.
    SstPropState r = {0}; sst_props_begin(&r, &p.scene, 1);
    SstProp rest = object(profile, 6, SST_PROP_PLACE, 1); CHECK(sst_props_update(&r, 3, 1, &rest, 1000));
    SstProp hit = object(profile, 6, SST_PROP_BREAK, 1); CHECK(sst_props_update(&r, 2, 1, &hit, 1001));
    SstProp fresh = object(profile, 7, SST_PROP_BREAK, 1); CHECK(sst_props_update(&r, 2, 1, &fresh, 1001));
    CHECK(sst_props_get_any(&r, &fresh.key, 1002, &out) && out.phase == SST_PROP_BREAK);
}

static void room_drop(uint16_t profile) {
    SstPropState s = {0}; SstProp p = object(profile, 3, SST_PROP_CARRY, 1), out;
    sst_props_begin(&s, &p.scene, 1);
    SstProp d = object(profile, 3, SST_PROP_DROP, 1);
    CHECK(!sst_props_update(&s, 3, 1, &d, 900)); // nothing held: nothing to restore
    SstProp placed = object(profile, 3, SST_PROP_PLACE, 1); CHECK(sst_props_update(&s, 3, 1, &placed, 950));
    d.sequence = 2; CHECK(!sst_props_update(&s, 3, 1, &d, 960)); // a placed object is not dropped
    p.sequence = 3; CHECK(sst_props_update(&s, 3, 1, &p, 1000));
    d.sequence = 4; CHECK(!sst_props_update(&s, 2, 1, &d, 1001)); // only the holder may drop it
    CHECK(sst_props_update(&s, 3, 1, &d, 1002));
    CHECK(!sst_props_get(&s, &p.key, 1003, &out));                 // legacy: restore native rest pose
    CHECK(sst_props_get_any(&s, &p.key, 99999, &out) && out.phase == SST_PROP_DROP && out.from == 3);
    SstProp late = object(profile, 3, SST_PROP_PLACE, 5); CHECK(!sst_props_update(&s, 2, 1, &late, 1004));
    SstProp lift = object(profile, 3, SST_PROP_CARRY, 6); CHECK(sst_props_update(&s, 2, 1, &lift, 1005));
    // Thrown and still in flight when the thrower leaves: also dropped.
    SstPropState f = {0}; sst_props_begin(&f, &p.scene, 1);
    SstProp t = thrown(profile, 3, 1, 50); CHECK(sst_props_update(&f, 3, 1, &t, 1000));
    d.sequence = 2; CHECK(sst_props_update(&f, 3, 1, &d, 1010));
}

static void snapshots(void) {
    SstPropState s = {0}; SstProp p = object(SST_PROP_PROFILE, 2, SST_PROP_PLACE, 7), out;
    CHECK(!sst_props_snapshot(&s, &p, 1000)); // before begin
    sst_props_begin(&s, &p.scene, 1);
    SstProp wrong = p; wrong.scene.room = 2; wrong.key.room = 2; CHECK(!sst_props_snapshot(&s, &wrong, 1000));
    SstProp carry = object(SST_PROP_PROFILE, 2, SST_PROP_CARRY, 7); CHECK(!sst_props_snapshot(&s, &carry, 1000));
    CHECK(sst_props_snapshot(&s, &p, 1000));
    CHECK(sst_props_get(&s, &p.key, 99999, &out) && out.from == 0 && out.phase == SST_PROP_PLACE);
    SstProp later = p; later.pos[0] = later.matrix[3] = 50; CHECK(!sst_props_snapshot(&s, &later, 1001)); // fills only
    // A live peer stream supersedes host data; a later snapshot never overrides active carry.
    carry.sequence = 1; CHECK(sst_props_update(&s, 4, 1, &carry, 1100));
    SstProp brk = object(SST_PROP_PROFILE, 2, SST_PROP_BREAK, 1);
    CHECK(!sst_props_snapshot(&s, &brk, 1200));
    CHECK(sst_props_snapshot(&s, &brk, 2601)); // once the carry is stale, destruction wins
    CHECK(sst_props_get_any(&s, &p.key, 2602, &out) && out.phase == SST_PROP_BREAK && out.from == 0);
    CHECK(!sst_props_snapshot(&s, &p, 2603));
    // Snapshot breaks also apply to keys never seen; capacity is never evicted.
    SstProp other = object(SST_PROP_BARREL_PROFILE, 30, SST_PROP_BREAK, 1);
    CHECK(sst_props_snapshot(&s, &other, 2604));
    SstPropState full = {0}; sst_props_begin(&full, &p.scene, 1);
    for (unsigned i = 0; i < SST_PROPS; i++) { SstProp q = object(SST_PROP_PROFILE, 100 + i, SST_PROP_PLACE, 1); CHECK(sst_props_snapshot(&full, &q, 1)); }
    CHECK(!sst_props_snapshot(&full, &other, 2));
}

int main(void) {
    codec();
    for (unsigned c = 0; c < 3; c++) { throw_and_land(profiles[c]); breaking(profiles[c]); room_drop(profiles[c]); }
    snapshots();
    printf("prop lifecycle PASS (%u checks): 0x36 codec/bounds, small/big/barrel throw-land, tombstones, room-change DROP, host snapshots\n", checks);
    return 0;
}
