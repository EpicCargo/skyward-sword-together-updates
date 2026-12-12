#include "../src/sst_enemy_motion.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

// Four players, each electing from its own view (itself plus the other three): every client
// must name the same owner, as the host does, through incumbency, an ineligible owner and the
// owner leaving with three or two players left.
static uint16_t elect_from(uint16_t self, const uint16_t *ids, const bool *present, const bool *eligible, int n,
                           const SstScene *area, uint16_t incumbent) {
    SstPlayer others[4] = {0}; int count = 0; bool mine_ok = false;
    for (int i = 0; i < n; i++) {
        if (!present[i]) continue;
        if (ids[i] == self) { mine_ok = eligible[i]; continue; }
        others[count] = (SstPlayer){.active = true, .id = ids[i], .has_pose = true, .scene = *area,
            .pose_time_ms = 1000, .pose = {.health = 24, .equip_flags = eligible[i] ? SST_MOTION_CAPABLE : 0x40}};
        strcpy(others[count].team, "coop"); count++;
    }
    return sst_motion_owner_sticky(self, mine_ok, area, "coop", others, count, 1100, incumbent);
}
static uint16_t agreed_owner(const uint16_t *ids, const bool *present, const bool *eligible, int n,
                             const SstScene *area, uint16_t incumbent) {
    uint16_t owner = 0xffff;
    for (int i = 0; i < n; i++) {
        if (!present[i]) continue;
        uint16_t o = elect_from(ids[i], ids, present, eligible, n, area, incumbent);
        if (owner == 0xffff) owner = o;
        assert(o == owner); // every perspective agrees
    }
    return owner;
}
static void four_player_agreement(void) {
    SstScene area = {.stage = "D100", .room = 2};
    const uint16_t ids[4] = {7, 3, 12, 5}; // join order differs from id order
    bool present[4] = {true, true, true, true}, eligible[4] = {true, true, true, true};
    assert(agreed_owner(ids, present, eligible, 4, &area, 0) == 3);   // lowest id
    assert(agreed_owner(ids, present, eligible, 4, &area, 12) == 12); // sticky incumbent
    eligible[2] = false;                                               // incumbent in a cutscene
    assert(agreed_owner(ids, present, eligible, 4, &area, 12) == 3);
    eligible[2] = true; present[1] = false;                            // owner 3 leaves: three remain
    assert(agreed_owner(ids, present, eligible, 4, &area, 3) == 5);
    present[3] = false;                                                // then 5 leaves: two remain
    assert(agreed_owner(ids, present, eligible, 4, &area, 5) == 7);
    eligible[0] = false;                                               // 7 ineligible: 12 alone
    assert(agreed_owner(ids, present, eligible, 4, &area, 7) == 12);
}

// Session start: three clients enter one area together. Each runs the client election (join
// window + sst_motion_join_owner) from its own roster view on a shared fake clock; a client that
// elects itself "sends" MOTION, which every viewer notes as the incumbent (as the relay forwards it).
// The highest ID's first pose reaches everyone first. Returns the owner all views agree on at the end
// and whether any client other than the lowest ID ever elected itself.
#define JOIN_N 3
static uint16_t join_together(bool legacy, bool *wrong_claim) {
    const SstScene area = {.stage = "D100", .room = 2};
    const uint16_t ids[JOIN_N] = {3, 1, 2};
    const uint64_t posed_at[JOIN_N] = {1000, 1400, 1050}; // when each one's first pose is visible
    uint64_t since[JOIN_N] = {0}; SstScene since_area[JOIN_N] = {0};
    uint16_t incumbent[JOIN_N] = {0}; uint64_t incumbent_at[JOIN_N] = {0};
    uint16_t last[JOIN_N] = {0};
    *wrong_claim = false;
    for (uint64_t t = 1000; t <= 5000; t += 50) {
        bool sent[JOIN_N] = {false};
        for (int c = 0; c < JOIN_N; c++) {
            SstPlayer roster[JOIN_N - 1] = {0}; int n = 0;
            for (int o = 0; o < JOIN_N; o++) {
                if (o == c) continue;
                bool posed = t >= posed_at[o];
                roster[n] = (SstPlayer){.active = true, .id = ids[o], .scene = area, .has_pose = posed,
                    .pose_time_ms = posed ? t : 0, .pose = {.health = 24, .equip_flags = SST_MOTION_CAPABLE}};
                strcpy(roster[n].team, "coop"); n++;
            }
            bool eligible = t >= posed_at[c];
            uint16_t inc = incumbent_at[c] && t - incumbent_at[c] <= SST_MOTION_INCUMBENT_MS ? incumbent[c] : 0;
            bool listening = sst_motion_join_listening(&since[c], &since_area[c], ids[c], eligible, &area, t, inc);
            uint16_t owner;
            if (legacy) { // the old rule: with nobody else eligible, a listening client owns at once
                owner = sst_motion_owner_sticky(ids[c], eligible && !listening, &area, "coop", roster, n, t, inc);
                if (eligible && listening && !owner)
                    owner = sst_motion_owner_sticky(ids[c], true, &area, "coop", roster, n, t, inc);
            } else {
                owner = sst_motion_join_owner(ids[c], eligible, listening, &area, "coop", roster, n, t, inc);
            }
            last[c] = owner;
            if (owner == ids[c]) {
                sent[c] = true;
                if (ids[c] != 1) *wrong_claim = true;
            }
        }
        for (int c = 0; c < JOIN_N; c++)
            if (sent[c])
                for (int v = 0; v < JOIN_N; v++) { incumbent[v] = ids[c]; incumbent_at[v] = t; }
    }
    for (int c = 1; c < JOIN_N; c++) assert(last[c] == last[0]);
    return last[0];
}
static void join_window(void) {
    // The lowest ID wins when all join together, and no higher ID ever claims meanwhile.
    bool wrong;
    assert(join_together(false, &wrong) == 1 && !wrong);
    // The old rule let the first to pose (ID 3) claim and keep the area through incumbency.
    assert(join_together(true, &wrong) == 3 && wrong);

    // A truly alone player claims immediately, inside its join window.
    SstScene area = {.stage = "D200", .room = 1};
    uint64_t since = 0; SstScene since_area = {0};
    assert(sst_motion_join_listening(&since, &since_area, 5, true, &area, 7000, 0));
    assert(sst_motion_join_owner(5, true, true, &area, "coop", NULL, 0, 7000, 0) == 5);
    SstPlayer mate = {.active = true, .id = 2, .scene = area, .has_pose = false};
    strcpy(mate.team, "coop");
    mate.scene.room = 3; // a teammate elsewhere does not delay the claim
    assert(sst_motion_join_owner(5, true, true, &area, "coop", &mate, 1, 7000, 0) == 5);
    mate.scene = area; strcpy(mate.team, "other"); // nor does another team's player in this area
    assert(sst_motion_join_owner(5, true, true, &area, "coop", &mate, 1, 7000, 0) == 5);
    strcpy(mate.team, "coop"); mate.active = false; // nor a departed one
    assert(sst_motion_join_owner(5, true, true, &area, "coop", &mate, 1, 7000, 0) == 5);
    mate.active = true; mate.has_pose = true; mate.pose_time_ms = 7000; // posed but in a cutscene: as before
    mate.pose = (SstPose){.health = 24, .equip_flags = SST_MOTION_CAPABLE | 0x40};
    assert(sst_motion_join_owner(5, true, true, &area, "coop", &mate, 1, 7000, 0) == 5);
    // An unposed teammate in the area: wait out the window, then own as usual if it never poses.
    mate.has_pose = false;
    assert(sst_motion_area_pending(5, &area, "coop", &mate, 1));
    assert(!sst_motion_join_owner(5, true, true, &area, "coop", &mate, 1, 7000, 0));
    assert(sst_motion_join_listening(&since, &since_area, 5, true, &area, 7000 + SST_MOTION_JOIN_MS - 1, 0));
    assert(!sst_motion_join_listening(&since, &since_area, 5, true, &area, 7000 + SST_MOTION_JOIN_MS, 0));
    assert(sst_motion_join_owner(5, true, false, &area, "coop", &mate, 1, 8200, 0) == 5);
    assert(!sst_motion_join_owner(5, false, true, &area, "coop", NULL, 0, 7000, 0)); // ineligible never owns
    // Becoming ineligible or changing area re-arms the window.
    assert(!sst_motion_join_listening(&since, &since_area, 5, false, &area, 9000, 0) && !since);
    assert(sst_motion_join_listening(&since, &since_area, 5, true, &area, 9100, 0) && since == 9100);
    SstScene next = area; next.room = 4;
    assert(sst_motion_join_listening(&since, &since_area, 5, true, &next, 9200, 0) && since == 9200);

    // Sticky incumbency is unchanged: our own live incumbency never listens, and a higher-ID eligible
    // incumbent keeps the area against a lower ID that joins (during and after its window).
    since = 0;
    assert(!sst_motion_join_listening(&since, &since_area, 5, true, &area, 10000, 5));
    assert(sst_motion_join_owner(5, true, false, &area, "coop", &mate, 1, 10000, 5) == 5);
    SstPlayer high = {.active = true, .id = 9, .scene = area, .has_pose = true, .pose_time_ms = 10000,
                      .pose = {.health = 24, .equip_flags = SST_MOTION_CAPABLE}};
    strcpy(high.team, "coop");
    since = 0;
    assert(sst_motion_join_listening(&since, &since_area, 1, true, &area, 10000, 9));
    assert(sst_motion_join_owner(1, true, true, &area, "coop", &high, 1, 10000, 9) == 9);
    high.pose_time_ms = 11500;
    assert(!sst_motion_join_listening(&since, &since_area, 1, true, &area, 11500, 9));
    assert(sst_motion_join_owner(1, true, false, &area, "coop", &high, 1, 11500, 9) == 9);
    assert(sst_motion_join_owner(1, true, false, &area, "coop", &high, 1, 11500, 0) == 1); // no incumbent: lowest
}

int main(void) {
    four_player_agreement();
    join_window();
    SstScene area = {.stage = "D000"};
    SstPlayer ps[3] = {0};
    for (int i = 0; i < 3; i++) {
        ps[i] = (SstPlayer){.active = true, .id = i + 1, .has_pose = true, .scene = area,
            .pose_time_ms = 1000, .pose = {.health = 24, .equip_flags = SST_MOTION_CAPABLE}};
        strcpy(ps[i].team, "coop");
    }
    assert(sst_motion_owner(4, true, &area, "coop", ps, 3, 1100) == 1);
    ps[0].pose.equip_flags |= 0x80; // boss
    assert(sst_motion_owner(4, true, &area, "coop", ps, 3, 1100) == 2);
    ps[1].pose.equip_flags |= 0x40; // cutscene
    assert(sst_motion_owner(4, true, &area, "coop", ps, 3, 1100) == 3);
    ps[2].scene.room = 1;
    assert(sst_motion_owner(4, true, &area, "coop", ps, 3, 1100) == 4);
    assert(!sst_motion_owner(4, false, &area, "coop", ps, 3, 1100));
    ps[0].pose.equip_flags = SST_MOTION_CAPABLE;
    assert(sst_motion_owner(4, true, &area, "other", ps, 3, 1100) == 4);
    assert(sst_motion_owner(4, true, &area, "coop", ps, 3, 2501) == 4); // stale source
    ps[0].active = false;
    assert(sst_motion_owner(4, true, &area, "coop", ps, 3, 1100) == 4); // disconnected
    ps[0].active = true; ps[0].pose.equip_flags = 0;
    assert(sst_motion_owner(4, true, &area, "coop", ps, 3, 1100) == 4); // opted out
    ps[0].pose.equip_flags = SST_MOTION_CAPABLE; ps[0].pose.health = 0;
    assert(sst_motion_owner(4, true, &area, "coop", ps, 3, 1100) == 4); // dead player
    ps[0].pose.health = 24;
    // Sticky ownership: a lower ID returning from a pause/cutscene/room does not take over from
    // an eligible incumbent; an ineligible or absent incumbent falls back to the lowest ID.
    ps[1].pose.equip_flags = SST_MOTION_CAPABLE; ps[2].scene.room = 0;
    assert(sst_motion_owner_sticky(4, true, &area, "coop", ps, 3, 1100, 0) == 1);
    assert(sst_motion_owner_sticky(4, true, &area, "coop", ps, 3, 1100, 3) == 3);
    assert(sst_motion_owner_sticky(4, true, &area, "coop", ps, 3, 1100, 4) == 4); // self incumbent
    assert(sst_motion_owner_sticky(4, false, &area, "coop", ps, 3, 1100, 4) == 1); // self ineligible
    ps[2].pose.equip_flags |= 0x40; // incumbent enters a cutscene
    assert(sst_motion_owner_sticky(4, true, &area, "coop", ps, 3, 1100, 3) == 1);
    ps[2].pose.equip_flags = SST_MOTION_CAPABLE; ps[2].scene.room = 2; // incumbent left
    assert(sst_motion_owner_sticky(4, true, &area, "coop", ps, 3, 1100, 3) == 1);
    assert(sst_motion_owner_sticky(4, true, &area, "coop", ps, 3, 1100, 9) == 1); // unknown id
    ps[2].scene.room = 0;

    uint64_t key = sst_world_enemy_key(0x16d, 15, 123);
    SstEnemyMotion m = {.scene = area, .key = key, .profile = 0x16d, .from = 2,
        .sequence = 1, .received_ms = 1000, .pos = {100, 200, 300}, .velocity = {1, 2, 3}};
    assert(sst_motion_valid(&m));
    m.pos[0] = NAN; assert(!sst_motion_valid(&m)); m.pos[0] = 100;
    m.velocity[1] = INFINITY; assert(!sst_motion_valid(&m)); m.velocity[1] = 2;
    m.velocity[0] = 1001; assert(!sst_motion_valid(&m)); m.velocity[0] = 1;
    m.pos[1] = 1000001; assert(!sst_motion_valid(&m)); m.pos[1] = 200;
    m.profile = 0x193; assert(!sst_motion_valid(&m)); m.profile = 0x16d;
    m.key = sst_world_enemy_key(0x193, 15, 123); assert(!sst_motion_valid(&m)); m.key = key;
    strcpy(m.scene.stage, "B100"); assert(!sst_motion_valid(&m)); m.scene = area;
    m.key = sst_world_enemy_key(0x16d, 0xffff, 123); assert(!sst_motion_valid(&m)); m.key = key;

    SstMotionState s = {0}; sst_motion_begin_at(&s, &area, 100, 2, 1000);
    assert(!sst_motion_receive(&s, &m, 1000)); // no active matching instance
    sst_motion_observe(&s, key, 17, 0x16d);
    m.from = 3; assert(!sst_motion_receive(&s, &m, 1000)); m.from = 2;
    m.scene.layer = 1; assert(!sst_motion_receive(&s, &m, 1000)); m.scene.layer = 0;
    assert(!sst_motion_receive(&s, &m, 1501)); // queued during a load; too old
    assert(sst_motion_receive(&s, &m, 1000));
    assert(!sst_motion_receive(&s, &m, 1000));
    float p[3], v[3]; int16_t r[3];
    assert(sst_motion_sample(&s, key, 17, 1000, p, r, v));
    assert(p[0] == 100 && v[2] == 3);
    m.sequence = 2; m.received_ms = 1100; m.pos[0] = 200; m.rot[1] = 16384;
    assert(sst_motion_receive(&s, &m, 1100));
    assert(sst_motion_sample(&s, key, 17, 1150, p, r, v));
    assert(p[0] > 139 && p[0] < 141 && r[1] > 6500 && r[1] < 6600); // adaptive125ms interpolation
    assert(sst_motion_sample(&s, key, 17, 1225, p, r, v) && p[0] == 200);
    assert(!sst_motion_sample(&s, key, 17, 1601, p, r, v)); // no indefinite freeze
    assert(!sst_motion_sample(&s, key, 18, 1200, p, r, v));

    sst_motion_begin_at(&s, &area, 100, 3, 1200); // handoff retains a bounded old-owner track
    assert(sst_motion_sample(&s, key, 17, 1200, p, r, v));
    assert(!sst_motion_receive(&s, &m, 1200)); // duplicate old-owner sequence still rejected
    m.sequence = 3; m.received_ms = 1201; m.pos[0] = 220;
    assert(sst_motion_receive(&s, &m, 1201)); // old in-flight packet within400ms grace
    m.from = 3; m.sequence = 1; m.received_ms = 1250; m.pos[0] = 230;
    assert(sst_motion_receive(&s, &m, 1250));
    m.from = 2; m.sequence = 4; m.received_ms = 1260;
    assert(!sst_motion_receive(&s, &m, 1260)); // new owner has taken over this track

    memset(&s, 0, sizeof s); sst_motion_begin_at(&s, &area, 100, 3, 2000);
    sst_motion_observe(&s, key, 17, 0x16d);
    m.from = 3; m.sequence = 1; m.received_ms = 2000; m.rot[1] = 32760;
    assert(sst_motion_receive(&s, &m, 2000));
    m.sequence = 2; m.received_ms = 2133; m.rot[1] = -32760;
    assert(sst_motion_receive(&s, &m, 2133));
    assert(sst_motion_sample(&s, key, 17, 2199, p, r, v) && r[1] == -32768);
    sst_motion_observe(&s, key, 18, 0x16d); // respawn cannot reuse a dead actor's target
    assert(!sst_motion_sample(&s, key, 18, 2200, p, r, v));
    sst_motion_begin_at(&s, &area, 101, 3, 2200); // even reloading the same area starts afresh
    assert(!sst_motion_receive(&s, &m, 2200));
    sst_motion_observe(&s, key, 19, 0x16d);
    m.presence_generation=1; m.sequence=50; m.received_ms=2300; m.pos[0]=100;
    assert(sst_motion_receive(&s, &m, 2300));
    m.presence_generation=2; m.sequence=1; m.received_ms=2400; m.pos[0]=250;
    assert(sst_motion_receive(&s, &m, 2400)); // same owner ID, restarted movement stream
    assert(sst_motion_sample(&s, key, 19, 2400, p, r, v) && p[0]==250);
    m.presence_generation=1; m.sequence=999; m.received_ms=2500; m.pos[0]=900;
    assert(!sst_motion_receive(&s, &m, 2500));
    assert(sst_motion_sample(&s, key, 19, 2500, p, r, v) && p[0]==250);
    m.presence_generation=2; m.sequence=3; m.received_ms=2600+SST_MOTION_FUTURE_MS+1;
    assert(!sst_motion_receive(&s, &m, 2600)); // bounded future network stamps
    sst_motion_configure(false); assert(!sst_motion_enabled()); sst_motion_configure(true);
    puts("enemy motion: owner election, handoff, stale data, validation, interpolation, angles, respawns and bosses PASS");
}
