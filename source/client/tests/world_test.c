#include "../src/sst_world.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../src/sst_chest.h"
#include "../src/sst_story_policy.inc"

// docs/story-sync-policy.tsv must not list a reward-reserved ID as shared: those are refused
// at runtime and travel through personal reward transactions (policy reserved-reward instead).
static void check_story_policy_truthful(void) {
    unsigned shared = 0;
    for (unsigned flag = 0; flag < sizeof story_policy * 8; flag++) {
        if (!(story_policy[flag / 8] & (1u << (flag % 8)))) continue;
        shared++;
        if (sst_chest_quest_reserved(flag) || sst_chest_trial_reserved(flag)) {
            fprintf(stderr, "story flag %u is shared in the policy TSV but reserved in sst_chest.c\n", flag);
            assert(0);
        }
    }
    assert(shared > 0);
    // Sky Keep room-entry flags (694-699, 701) travel alike: 696 (Fire Sanctuary room), which did
    // not arrive in the 2026-12-11 live run, has no mod-side gate its neighbours lack.
    for (unsigned flag = 694; flag <= 701; flag++) {
        if (flag == 700) continue; // no TSV row
        assert(sst_world_flag_allowed(SST_WORLD_STORY, flag) && !sst_world_quest_release(flag, 0));
    }
}

static SstEnemyEvent sent[64];
static int count;
static void send_event(const SstEnemyEvent *e, void *u) { (void)u; assert(count < 64); sent[count++] = *e; }
static SstEnemies held_actors;
static unsigned held_calls, held_mutations;
static void held_event(const SstEnemyEvent *e, uint32_t instance, void *u) {
    (void)u; held_calls++;
    // The bridge must also bind delayed events to the actor that existed on arrival.
    for (unsigned i = 0; i < SST_ENEMIES; i++)
        if (held_actors.actors[i].used && held_actors.actors[i].key == e->key &&
            held_actors.actors[i].instance == instance) {
            if (sst_enemies_receive(&held_actors, e)) held_mutations++;
            break;
        }
}
static uint16_t held_health(uint64_t key) {
    for (unsigned i=0;i<SST_ENEMIES;i++)
        if (held_actors.actors[i].used && held_actors.actors[i].key==key) return held_actors.actors[i].health;
    assert(!"missing held actor"); return 0;
}
static void check_inbox(void) {
    SstScene scene = {.stage="F100", .room=0, .layer=0};
    SstEnemyInbox q = {0};
    uint64_t key = sst_world_enemy_key(0x16d, 12, 0x1234);
    SstEnemyEvent hit = {.scene=scene, .key=key, .from=2, .sequence=1,
        .profile=0x16d, .damage=3, .health=17};
    sst_enemy_inbox_begin(&q, &scene, 10);
    sst_enemies_begin(&held_actors, &scene, 10);
    sst_enemies_observe(&held_actors, key, 100, 0x16d, 20, send_event, NULL);
    assert(sst_enemy_inbox_push(&q, &hit, 100));
    assert(!sst_enemy_inbox_push(&q, &hit, 100)); // duplicate during a long menu
    hit.from=3; hit.sequence=1; hit.damage=4; hit.health=16;
    assert(sst_enemy_inbox_push(&q, &hit, 100));
    sst_enemy_inbox_begin(&q, &scene, 10); assert(q.count==2); // menu/event tick
    assert(held_health(key)==20); // untouched until resume
    assert(!sst_enemy_inbox_flush(&q, held_event, NULL));
    assert(q.count==0 && held_calls==2 && held_mutations==2);
    assert(held_health(key)==13); // both simultaneous hits count
    hit.from=2;hit.sequence=2;hit.damage=0;hit.health=0;hit.snapshot=true;
    assert(sst_enemy_inbox_push(&q,&hit,100));
    assert(!sst_enemy_inbox_flush(&q,held_event,NULL));
    assert(held_health(key)==0 && held_mutations==3);
    // A native respawn during an event cannot inherit delayed damage for its predecessor.
    hit.sequence=3;hit.snapshot=false;hit.damage=2;hit.health=18;
    assert(sst_enemy_inbox_push(&q,&hit,100));
    sst_enemies_observe(&held_actors,key,101,0x16d,20,send_event,NULL);
    assert(!sst_enemy_inbox_flush(&q,held_event,NULL));
    assert(held_health(key)==20 && held_mutations==3);
    assert(sst_enemy_inbox_push(&q,&hit,101));
    sst_enemy_inbox_begin(&q,&scene,11); assert(!q.count); // same-room reload
    assert(sst_enemy_inbox_push(&q,&hit,101));
    scene.room=1;sst_enemy_inbox_begin(&q,&scene,11);assert(!q.count);
    assert(!sst_enemy_inbox_push(&q,&hit,101));
    scene.room=0;scene.layer=1;sst_enemy_inbox_begin(&q,&scene,11);
    assert(!sst_enemy_inbox_push(&q,&hit,101));
    scene.layer=0;sst_enemy_inbox_begin(&q,&scene,11);
    hit.profile=0x193;assert(!sst_enemy_inbox_push(&q,&hit,101));hit.profile=0x16d;
    hit.key++;assert(sst_enemy_inbox_push(&q,&hit,101)); // another placed enemy
    q.count=0;hit.key=key ^ (1ull<<16);assert(!sst_enemy_inbox_push(&q,&hit,101));
    hit.key=sst_world_enemy_key(0x16d,0xffff,0x1234);assert(!sst_enemy_inbox_push(&q,&hit,101));hit.key=key;
    hit.health=1001;assert(!sst_enemy_inbox_push(&q,&hit,101));hit.health=18;
    hit.damage=1001;assert(!sst_enemy_inbox_push(&q,&hit,101));hit.damage=2;
    hit.snapshot=true;assert(!sst_enemy_inbox_push(&q,&hit,101));hit.snapshot=false;
    hit.from=0;assert(!sst_enemy_inbox_push(&q,&hit,101));hit.from=2;
    assert(!sst_enemy_inbox_push(&q,&hit,0));
    for (unsigned i=0;i<SST_ENEMY_PENDING;i++) {hit.sequence=10+i;assert(sst_enemy_inbox_push(&q,&hit,101));}
    hit.sequence++;assert(!sst_enemy_inbox_push(&q,&hit,101));assert(q.overflow);
    assert(sst_enemy_inbox_flush(&q,held_event,NULL));assert(!q.count && !q.overflow);
    assert(!sst_enemy_inbox_flush(&q,held_event,NULL));
    strcpy(scene.stage,"S000");hit.scene=scene;sst_enemy_inbox_begin(&q,&scene,12);
    assert(!sst_enemy_inbox_push(&q,&hit,101));
    strcpy(scene.stage,"B100");hit.scene=scene;sst_enemy_inbox_begin(&q,&scene,12);
    assert(!sst_enemy_inbox_push(&q,&hit,101));
}
static void check_rejoined_sender(void) {
    SstScene scene = {.stage="F100"};
    uint64_t key = sst_world_enemy_key(0x16d, 12, 0x1234);
    SstEnemyInbox inbox = {0}; memset(&held_actors, 0, sizeof held_actors);
    sst_enemies_begin(&held_actors, &scene, 100);
    sst_enemies_observe(&held_actors, key, 100, 0x16d, 20, send_event, NULL);
    sst_enemy_inbox_begin(&inbox, &scene, 100);
    SstEnemyEvent hit = {.scene=scene, .key=key, .from=2, .sequence=1,
        .profile=0x16d, .damage=2, .health=18, .presence_generation=1};
    assert(sst_enemy_inbox_push(&inbox, &hit, 100));
    hit.presence_generation=2; // reconnect while our native map is still open
    assert(sst_enemy_inbox_push(&inbox, &hit, 100)); // same sequence is a distinct hit
    assert(!sst_enemy_inbox_push(&inbox, &hit, 100)); // duplicate in the new stream
    assert(!sst_enemy_inbox_flush(&inbox, held_event, NULL));
    assert(held_health(key)==16); // both pre- and post-rejoin damage survived
    hit.presence_generation=1; hit.sequence=999;
    assert(!sst_enemies_receive(&held_actors, &hit)); // delayed old stream cannot replace the new one
    assert(held_health(key)==16);
}
static void check_file_epoch(void) {
    SstScene title={.stage="F000",.room=0,.layer=28,.entrance=48}, title2={.stage="F000",.room=0,.layer=26,.entrance=55};
    SstScene skyloft={.stage="F000",.room=0,.layer=0,.entrance=0}, near={.stage="F000",.room=1,.layer=28,.entrance=48};
    assert(sst_world_title_scene(&title) && sst_world_title_scene(&title2));
    assert(!sst_world_title_scene(&skyloft) && !sst_world_title_scene(&near) && !sst_world_title_scene(NULL));
    title2.entrance=48; assert(!sst_world_title_scene(&title2));
    // File A in play -> title -> file select (still title) -> load B -> ready in B.
    SstFileEpoch e={0};
    assert(sst_world_file_epoch(&e,false,true)==SST_FILE_KEEP && !e.latched); // never latched: nothing to release
    assert(sst_world_file_epoch(&e,true,false)==SST_FILE_TITLE && e.latched);  // clear A's proof once
    assert(sst_world_file_epoch(&e,true,true)==SST_FILE_KEEP && e.latched);    // title Link is not gameplay
    assert(sst_world_file_epoch(&e,false,false)==SST_FILE_KEEP && e.latched);  // loading B: FileMgr may be stale
    assert(sst_world_file_epoch(&e,false,true)==SST_FILE_RELEASED && !e.latched); // clear again, observe B
    assert(sst_world_file_epoch(&e,false,true)==SST_FILE_KEEP);
    // Ordinary loads (shop exit, stage change) never pass through title and keep held proof.
    // Scene sampling: room-only changes keep the primed sample; stage/layer/instance restart it.
    SstScene a={.stage="D100",.room=1,.layer=0}, b=a; b.room=2;
    assert(!sst_world_scene_reprime(&a,7,&b,7));
    b.entrance=3; assert(!sst_world_scene_reprime(&a,7,&b,7));
    assert(sst_world_scene_reprime(&a,7,&b,8));
    b=a; b.layer=1; assert(sst_world_scene_reprime(&a,7,&b,7));
    b=a; memcpy(b.stage,"D101",5); assert(sst_world_scene_reprime(&a,7,&b,7));
    SstScene none={0}; assert(sst_world_scene_reprime(&none,0,&a,7)); // first sample
}
// Offline scene catch-up (COOP-REMAINING 7): drives the helper the way the bridge does.
static unsigned catchup_sent[16], catchup_count;
static void catchup_send(unsigned bit, void *u) { (void)u; assert(catchup_count < 16); catchup_sent[catchup_count++] = bit; }
static void set_bit(uint16_t t[26][8], unsigned id) { t[id / 128][(id % 128) / 16] |= (uint16_t)(1u << (id % 16)); }
static void clear_bit(uint16_t t[26][8], unsigned id) { t[id / 128][(id % 128) / 16] &= (uint16_t)~(1u << (id % 16)); }
static unsigned allowed_scene(unsigned from) {
    while (from < SST_WORLD_BITS && !sst_world_flag_allowed(SST_WORLD_SCENE, from)) from++;
    assert(from < SST_WORLD_BITS); return from;
}
static void check_scene_catchup(void) {
    // Shared rise filter: only primed, non-encounter rises.
    assert(sst_world_scene_rose(0x0001, 0x0003, true, false) == 0x0002);
    assert(!sst_world_scene_rose(0x0001, 0x0003, false, false));
    assert(!sst_world_scene_rose(0x0001, 0x0003, true, true));
    assert(!sst_world_scene_rose(0x0003, 0x0001, true, false)); // clears never travel
    static SstWorld w; static SstSceneCatchup c; static uint16_t base[26][8], now[26][8];
    memset(&w, 0, sizeof w); sst_scene_catchup_reset(&c);
    unsigned saved = allowed_scene(5), gate = allowed_scene(saved + 1), boss = allowed_scene(3 * 128),
        receipt = allowed_scene(boss + 1), reloaded = allowed_scene(receipt + 1), later = allowed_scene(7 * 128);
    // Solo play before the first connection is never queued, even across primed samples.
    set_bit(now, saved);
    assert(!sst_scene_catchup_observe(&c, base, false, (const uint16_t (*)[8])now, false));
    set_bit(now, gate);
    assert(!sst_scene_catchup_observe(&c, base, true, (const uint16_t (*)[8])now, false));
    assert(!sst_scene_catchup_pending(&c));
    // Online pass arms the epoch; going offline keeps the same primed baseline.
    sst_scene_catchup_arm(&c); clear_bit(now, gate); memcpy(base, now, sizeof base);
    // First unprimed sample (e.g. after a stage load) only primes: saved state is never queued.
    assert(!sst_scene_catchup_observe(&c, base, false, (const uint16_t (*)[8])now, false));
    set_bit(now, gate);
    assert(sst_scene_catchup_observe(&c, base, true, (const uint16_t (*)[8])now, false) == 1);
    assert(!sst_scene_catchup_observe(&c, base, true, (const uint16_t (*)[8])now, false)); // once only
    // A boss-room bit rising during an encounter is absorbed and never appears later.
    set_bit(now, boss);
    assert(!sst_scene_catchup_observe(&c, base, true, (const uint16_t (*)[8])now, true));
    assert(!sst_scene_catchup_observe(&c, base, true, (const uint16_t (*)[8])now, false));
    // A chest receipt rises outside an encounter, but its live chest protects it before flush.
    set_bit(now, receipt); set_bit(now, reloaded);
    assert(sst_scene_catchup_observe(&c, base, true, (const uint16_t (*)[8])now, false) == 2);
    sst_world_protect_scene(&w, receipt);
    // A baseline reset (stage change, loading) keeps the queue.
    assert(!sst_scene_catchup_observe(&c, base, false, (const uint16_t (*)[8])now, false));
    assert(sst_scene_catchup_pending(&c));
    // Reloading without saving cleared one switch before reconnect: it is dropped.
    clear_bit(now, reloaded);
    catchup_count = 0;
    assert(sst_scene_catchup_flush(&c, &w, (const uint16_t (*)[8])now, catchup_send, NULL) == 1);
    assert(catchup_count == 1 && catchup_sent[0] == gate && sst_world_pending(&w, SST_WORLD_SCENE, gate) == false);
    assert(w.known[SST_WORLD_SCENE][gate / 8] & (1u << (gate % 8)));
    assert(!(w.known[SST_WORLD_SCENE][saved / 8] & (1u << (saved % 8))));
    assert(!(w.known[SST_WORLD_SCENE][boss / 8] & (1u << (boss % 8))));
    assert(!sst_scene_catchup_pending(&c));
    assert(!sst_scene_catchup_flush(&c, &w, (const uint16_t (*)[8])now, catchup_send, NULL));
    // Already-known team progress is not re-queued as a new announcement.
    clear_bit(now, gate); memcpy(base, now, sizeof base); set_bit(now, gate);
    sst_scene_catchup_observe(&c, base, true, (const uint16_t (*)[8])now, false);
    assert(!sst_scene_catchup_flush(&c, &w, (const uint16_t (*)[8])now, catchup_send, NULL) && catchup_count == 1);
    // Title-screen file switch: queue and arming are cleared; file B is not sent A's offline work.
    set_bit(now, later);
    assert(sst_scene_catchup_observe(&c, base, true, (const uint16_t (*)[8])now, false) == 1);
    sst_scene_catchup_reset(&c);
    assert(!sst_scene_catchup_pending(&c) && !c.armed);
    clear_bit(now, later); memcpy(base, now, sizeof base); set_bit(now, later);
    assert(!sst_scene_catchup_observe(&c, base, true, (const uint16_t (*)[8])now, false));
    assert(!sst_scene_catchup_flush(&c, &w, (const uint16_t (*)[8])now, catchup_send, NULL));
}
// The send callback is optional (rejoin_test passes NULL); a damage observation must not call it.
static void check_observe_without_sender(void) {
    SstScene scene = {.stage="F100", .room=0, .layer=0};
    uint64_t key = sst_world_enemy_key(0x16d, 13, 0x1234);
    sst_enemies_begin(&held_actors, &scene, 11);
    sst_enemies_observe(&held_actors, key, 100, 0x16d, 20, NULL, NULL);
    sst_enemies_observe(&held_actors, key, 100, 0x16d, 18, NULL, NULL); // 2 damage: used to call NULL
    assert(held_health(key) == 18);
}
// Permanent equipment is the only boolean item ownership besides songs and tool gifts.
static void check_item_allow_list(void) {
    static const unsigned equipment[] = {9,10,11,12,13,14,15,16,56,68,95,96,97,98,99,112,138,177,178,179};
    for (unsigned item = 0; item < 520; item++) {
        bool listed = false;
        for (unsigned i = 0; i < sizeof equipment / sizeof *equipment; i++) listed |= equipment[i] == item;
        bool expected = item < 510 && (listed || sst_world_song(item) || sst_chest_tool_gift((uint16_t)item));
        assert(sst_world_flag_allowed(SST_WORLD_ITEM, item) == expected);
    }
    static SstWorld w; memset(&w, 0, sizeof w);
    assert(sst_world_learn(&w, SST_WORLD_ITEM, 56) && !sst_world_learn(&w, SST_WORLD_ITEM, 56));
    assert(sst_world_receive(&w, SST_WORLD_ITEM, 178, 1) && sst_world_pending(&w, SST_WORLD_ITEM, 178));
    assert(!sst_world_learn(&w, SST_WORLD_ITEM, 510) && !sst_world_receive(&w, SST_WORLD_ITEM, 600, 1));
    assert(!sst_world_flag_allowed(SST_WORLD_KINDS, 0) && !sst_world_receive(&w, SST_WORLD_KINDS, 0, 1));
}
// Catch-up admission: malformed areas, bad IDs, health bounds and the status text table.
static void check_catchup_edges(void) {
    SstPlayer p = {.active=true, .id=7, .team="team", .has_pose=true, .pose_time_ms=1000,
        .scene={.stage="D100"}, .pose={.health=24, .max_health=24, .action=0}};
    assert(sst_world_catchup_status(&p, "team", 1000) == SST_CATCHUP_READY);
    p.pose.action = 3; assert(sst_world_catchup_status(&p, "team", 1000) == SST_CATCHUP_READY);
    p.pose.action = 1; assert(sst_world_catchup_status(&p, "team", 1000) == SST_CATCHUP_BUSY);
    p.pose.action = 0;
    const char *bad_areas[] = {"F", "F0-1", "D10 ", "X100", "F403", "F406", "F0\xc3\xa4"};
    for (unsigned i = 0; i < sizeof bad_areas / sizeof *bad_areas; i++) {
        SstPlayer q = p; snprintf(q.scene.stage, sizeof q.scene.stage, "%s", bad_areas[i]);
        assert(!sst_world_catchup_request_allowed(&q, "team"));
        SstCatchupStatus s = sst_world_catchup_status(&q, "team", 1000);
        assert(s == (i >= 4 && i <= 5 ? SST_CATCHUP_BOSS : SST_CATCHUP_NO_AREA));
    }
    SstPlayer q = p; q.id = 0;
    assert(sst_world_catchup_status(&q, "team", 1000) == SST_CATCHUP_UNAVAILABLE && !sst_world_catchup_request_allowed(&q, "team"));
    assert(sst_world_catchup_status(&p, NULL, 1000) == SST_CATCHUP_UNAVAILABLE && !sst_world_catchup_request_allowed(&p, NULL));
    q = p; q.pose.health = 25; assert(sst_world_catchup_status(&q, "team", 1000) == SST_CATCHUP_INVALID_HEALTH);
    q = p; q.pose.health = q.pose.max_health = 84; assert(sst_world_catchup_status(&q, "team", 1000) == SST_CATCHUP_INVALID_HEALTH);
    q = p; q.pose.health = q.pose.max_health = 80; assert(sst_world_catchup_status(&q, "team", 1000) == SST_CATCHUP_READY);
    const char *seen[16] = {0};
    for (unsigned s = SST_CATCHUP_READY; s <= SST_CATCHUP_TRIAL; s++) {
        seen[s] = sst_world_catchup_text((SstCatchupStatus)s);
        assert(seen[s] && *seen[s]);
        for (unsigned t = 0; t < s; t++) assert(strcmp(seen[s], seen[t])); // every state reads differently
    }
    assert(!strcmp(sst_world_catchup_text((SstCatchupStatus)99), sst_world_catchup_text(SST_CATCHUP_UNAVAILABLE)));
}
// Remote enemy events and native defeat flags outside ordinary D/F areas, or with keys whose
// profile/ID halves disagree, never touch an actor.
static SstEnemyTrack *track_of(SstEnemies *e, uint64_t key) {
    for (unsigned i = 0; i < SST_ENEMIES; i++) if (e->actors[i].used && e->actors[i].key == key) return &e->actors[i];
    return NULL;
}
static void check_enemy_gates(void) {
    static SstEnemies e; memset(&e, 0, sizeof e);
    SstScene scene = {.stage="D100"};
    uint64_t key = sst_world_enemy_key(0x16d, 12, 0x1234);
    sst_enemies_begin(&e, &scene, 1);
    count = 0;
    sst_enemies_observe(&e, key, 50, 0x16d, 20, send_event, NULL);
    SstEnemyEvent hit = {.scene=scene, .key=key, .from=2, .sequence=1, .profile=0x16d, .damage=2, .health=18};
    SstEnemyEvent bad = hit; bad.key = sst_world_enemy_key(0x16e, 12, 0x1234);
    assert(!sst_enemies_exchange(&e, &bad, send_event, NULL));
    bad = hit; bad.key = sst_world_enemy_key(0x16d, 0xffff, 0x1234); bad.sequence = 2;
    assert(!sst_enemies_exchange(&e, &bad, send_event, NULL));
    bad = hit; snprintf(bad.scene.stage, sizeof bad.scene.stage, "B100"); bad.sequence = 3;
    assert(!sst_enemies_exchange(&e, &bad, send_event, NULL));
    bad = hit; snprintf(bad.scene.stage, sizeof bad.scene.stage, "S100"); bad.sequence = 4;
    assert(!sst_enemies_exchange(&e, &bad, send_event, NULL));
    bad = hit; bad.from = 0; assert(!sst_enemies_exchange(&e, &bad, send_event, NULL));
    bad = hit; bad.damage = 1001; assert(!sst_enemies_exchange(&e, &bad, send_event, NULL));
    bad = hit; bad.snapshot = true; assert(!sst_enemies_exchange(&e, &bad, send_event, NULL));
    assert(track_of(&e, key)->health == 20 && count == 0);
    assert(sst_enemies_exchange(&e, &hit, send_event, NULL) && track_of(&e, key)->health == 18);
    // Live observation: instance 0, mismatched halves or a boss/trial area are ignored.
    sst_enemies_observe_live(&e, key, 0, 0x16d, 1, send_event, NULL);
    sst_enemies_observe_live(&e, key, 50, 0x16e, 1, send_event, NULL);
    sst_enemies_observe_live(&e, sst_world_enemy_key(0x16d, 0xffff, 1), 50, 0x16d, 1, send_event, NULL);
    sst_enemies_observe(&e, key, 50, 0x16d, 1001, send_event, NULL); // implausible health
    assert(track_of(&e, key)->health == 18 && count == 0);
    // Defeat flags: the actor is unseen this frame and its native flag is set.
    static uint8_t flags[8192]; memset(flags, 0, sizeof flags);
    sst_enemies_begin(&e, &scene, 1); // same visit: actors kept, marked unseen
    flags[2 * (12 / 16) + 1] |= 1u << (12 - 8); // little-endian u16 words, bit 12
    sst_enemies_defeat_flags(&e, flags, 4096, send_event, NULL);
    sst_enemies_defeat_flags(&e, flags, sizeof flags, NULL, NULL);
    sst_enemies_defeat_flags(&e, NULL, sizeof flags, send_event, NULL);
    assert(count == 0);
    // Without a prior "seen and not defeated" frame the flag is stale data: nothing is sent.
    sst_enemies_defeat_flags(&e, flags, sizeof flags, send_event, NULL);
    assert(count == 0 && track_of(&e, key)->health == 18);
    static SstEnemies boss; memset(&boss, 0, sizeof boss);
    const char *gated[] = {"B100", "S000", "F403", "x100"};
    for (unsigned i = 0; i < sizeof gated / sizeof *gated; i++) {
        SstScene s = {0}; snprintf(s.stage, sizeof s.stage, "%s", gated[i]);
        boss = e; boss.scene = s;
        for (unsigned a = 0; a < SST_ENEMIES; a++) boss.actors[a].defeat_clear = true;
        sst_enemies_defeat_flags(&boss, flags, sizeof flags, send_event, NULL);
        assert(count == 0 && track_of(&boss, key)->health == 18);
    }
    // In an ordinary area the same armed actor reports its defeat exactly once.
    track_of(&e, key)->defeat_clear = true;
    sst_enemies_defeat_flags(&e, flags, sizeof flags, send_event, NULL);
    assert(count == 1 && sent[0].health == 0 && sent[0].snapshot && track_of(&e, key)->health == 0);
    sst_enemies_defeat_flags(&e, flags, sizeof flags, send_event, NULL);
    assert(count == 1);
    // Recovery requests outside the enum are refused.
    SstRecovery pending = SST_RECOVER_NONE; uint16_t target = 0;
    assert(!sst_world_merge_request(&pending, &target, (SstRecovery)(SST_RECOVER_PEER + 1), 3));
    assert(pending == SST_RECOVER_NONE);
    count = 0; // later checks count their own events
}
// docs/world-sync.md risk 7: a save from an older build that shared 293 (Pumm job 2 taken) holds
// 293 without its own 292 (job 1 done). 293 is local now. Pinned behaviour on join: the bridge's
// logical_flags pass skips non-shared IDs before reading the save, so 293 is neither learned nor
// announced, and the save is never written for 292/293/294/296 (no clear, no repair). A raw 293
// from an older peer or a host cache that still holds it is refused. Shared 290/291 travel as usual.
static void check_pumm_293_without_292(void) {
    static SstWorld w; memset(&w, 0, sizeof w);
    static uint8_t save[SST_WORLD_BYTES]; memset(save, 0, sizeof save);
    const unsigned chain[] = {291, 293}, local[] = {292, 293, 294, 296};
    for (unsigned i = 0; i < 2; i++) save[chain[i] / 8] |= (uint8_t)(1u << (chain[i] % 8));
    uint8_t before[SST_WORLD_BYTES]; memcpy(before, save, sizeof save);
    unsigned learned = 0, written = 0;
    for (unsigned pass = 0; pass < 2; pass++) // join: fresh world, then a second tick
        for (unsigned id = 0; id < 1202; id++) {
            if (!sst_world_flag_allowed(SST_WORLD_STORY, id)) continue; // logical_flags' first test
            bool set = save[id / 8] & (1u << (id % 8));
            if (set && sst_world_learn(&w, SST_WORLD_STORY, id)) learned++;
            if (sst_world_pending(&w, SST_WORLD_STORY, id) && !set) written++;
        }
    assert(learned == 1 && (w.known[SST_WORLD_STORY][291 / 8] & (1u << (291 % 8)))); // only 291
    for (unsigned i = 0; i < 4; i++) {
        unsigned id = local[i];
        assert(!(w.known[SST_WORLD_STORY][id / 8] & (1u << (id % 8)))); // never announced
        assert(!sst_world_receive(&w, SST_WORLD_STORY, id, 1));          // never admitted
        assert(!sst_world_pending(&w, SST_WORLD_STORY, id));
    }
    assert(!written && !memcmp(before, save, sizeof save)); // 293 kept, 292 not repaired
    // A teammate on the current build announces 291 and 290: admitted as usual, 293 untouched.
    assert(sst_world_receive(&w, SST_WORLD_STORY, 290, 1) && sst_world_pending(&w, SST_WORLD_STORY, 290));
    assert(sst_world_receive(&w, SST_WORLD_STORY, 291, 1));
}
// The receiver's trace line for an applied scene switch (engine runtime/hle/sst_world.c tables(),
// SST_TRACE only, once per pending id): wire kind 2, global id, then table and bit for the harness.
static void check_scene_applied_line(void) {
    char line[96];
    assert(sst_world_scene_applied_line(line, sizeof line, 10 * 128 + 21, true) > 0);
    assert(!strcmp(line, "[sst-world] applied kind=2 id=1301 table=10 bit=21 wrote=1\n"));
    assert(sst_world_scene_applied_line(line, sizeof line, 0, false) > 0);
    assert(!strcmp(line, "[sst-world] applied kind=2 id=0 table=0 bit=0 wrote=0\n"));
    assert(sst_world_scene_applied_line(line, sizeof line, 26 * 128 - 1, true) > 0);
    assert(!strcmp(line, "[sst-world] applied kind=2 id=3327 table=25 bit=127 wrote=1\n"));
    assert(sst_world_scene_applied_line(line, sizeof line, 26 * 128, true) == 0 && !line[0]); // out of range
    char small[8] = "x";
    assert(sst_world_scene_applied_line(small, sizeof small, 1301, true) == 0 && !small[0]); // never truncated
    assert(sst_world_scene_applied_line(NULL, 0, 1301, true) == 0);
}
// Live queue 28 (gate_harp_switch): the harp pedestal switch, F402 table 10 bit 21 (id 1301), was
// sent by the host but never applied by the guest, which sat in the room's arrival dialogue. The
// switch is shareable and is queued on receipt; a cutscene holds it pending (reason=event) until
// apply is allowed again, and the SST_TRACE lines say which side it stopped on.
static void check_scene_trace(void) {
    SstWorld w; memset(&w, 0, sizeof w);
    assert(sst_world_flag_allowed(SST_WORLD_SCENE, 1301));
    assert(sst_world_learn(&w, SST_WORLD_SCENE, 1301) && !sst_world_learn(&w, SST_WORLD_SCENE, 1301));
    memset(&w, 0, sizeof w);
    assert(sst_world_receive(&w, SST_WORLD_SCENE, 1301, 1) && sst_world_pending(&w, SST_WORLD_SCENE, 1301));
    // apply in the engine tick is exactly hold == NONE, and the first failing gate names the hold.
    for (unsigned m = 0; m < 64; m++) {
        bool progress = m & 1, boss = m & 2, trial = m & 4, event = m & 8, paused = m & 16, safe = m & 32;
        bool apply = progress && !boss && !trial && !event && !paused && safe;
        SstSceneHold h = sst_world_scene_hold(progress, boss, trial, event, paused, safe);
        assert((h == SST_SCENE_HOLD_NONE) == apply);
    }
    assert(sst_world_scene_hold(true, false, false, true, false, true) == SST_SCENE_HOLD_EVENT);
    assert(sst_world_scene_hold(true, true, false, true, false, true) == SST_SCENE_HOLD_BOSS);
    assert(sst_world_scene_hold(false, false, false, true, false, true) == SST_SCENE_HOLD_PROGRESS);
    assert(sst_world_scene_hold(true, false, false, false, false, false) == SST_SCENE_HOLD_ACTION);
    assert(!strcmp(sst_world_scene_hold_name(SST_SCENE_HOLD_TABLE), "table"));
    assert(!strcmp(sst_world_scene_hold_name(SST_SCENE_HOLD_BACKUP), "backup"));
    assert(!strcmp(sst_world_scene_hold_name(SST_SCENE_HOLD_COUNT), "?"));
    char line[200];
    assert(sst_world_scene_trace_line(line, sizeof line, "sent", 1301) > 0);
    assert(!strcmp(line, "[sst-world] sent kind=2 id=1301 table=10 bit=21\n"));
    assert(sst_world_scene_trace_line(line, sizeof line, "received", 1301) > 0);
    assert(!strcmp(line, "[sst-world] received kind=2 id=1301 table=10 bit=21\n"));
    assert(sst_world_scene_trace_line(line, sizeof line, "bogus", 1301) == 0 && !line[0]);
    assert(sst_world_scene_trace_line(line, sizeof line, "sent", SST_WORLD_BITS) == 0 && !line[0]);
    assert(sst_world_scene_held_line(line, sizeof line, 1301, SST_SCENE_HOLD_EVENT) > 0);
    assert(!strcmp(line, "[sst-world] held kind=2 id=1301 table=10 bit=21 reason=event\n"));
    assert(sst_world_scene_held_line(line, sizeof line, 1301, SST_SCENE_HOLD_NONE) == 0 && !line[0]);
    // Longest possible line stays far below 200 characters; a short buffer is never truncated.
    assert(sst_world_scene_held_line(line, sizeof line, SST_WORLD_BITS - 1, SST_SCENE_HOLD_PROGRESS) < 100);
    char small[16] = "x";
    assert(sst_world_scene_held_line(small, sizeof small, 1301, SST_SCENE_HOLD_EVENT) == 0 && !small[0]);
    // Rate limit: once per id and reason; applying forgets the id.
    static SstSceneHeldLog log;
    assert(sst_scene_held_note(&log, 1301, SST_SCENE_HOLD_EVENT));
    assert(!sst_scene_held_note(&log, 1301, SST_SCENE_HOLD_EVENT));
    assert(sst_scene_held_note(&log, 1300, SST_SCENE_HOLD_EVENT)); // other ids are independent
    assert(sst_scene_held_note(&log, 1301, SST_SCENE_HOLD_TABLE));  // a new reason logs once more
    assert(!sst_scene_held_note(&log, 1301, SST_SCENE_HOLD_NONE));  // applied: nothing to log
    assert(sst_scene_held_note(&log, 1301, SST_SCENE_HOLD_TABLE));  // held again later: logged again
    assert(!sst_scene_held_note(&log, SST_WORLD_BITS, SST_SCENE_HOLD_EVENT));
    assert(!sst_scene_held_note(NULL, 1301, SST_SCENE_HOLD_EVENT));
}
// Sky Keep (scene table 20, D003_0..7): the sliding-room panel (dAcOCtrlPnl_c::
// updateDoorSceneflags, zeldaret/ss) sets and clears door-connection scene flags in this table from
// the player's own layout (save skykeep_puzzle[9], which the mod never copies). Only rises travel,
// so a teammate's layout would open doors the receiver's layout leaves closed until the receiver
// next slides a room. The whole table stays per player; chest receipts use their own path.
static void check_sky_keep_scene_local(void) {
    SstWorld w; memset(&w, 0, sizeof w);
    for (unsigned b = 20 * 128; b < 21 * 128; b++) {
        assert(!sst_world_flag_allowed(SST_WORLD_SCENE, b));
        assert(!sst_world_learn(&w, SST_WORLD_SCENE, b) && !sst_world_receive(&w, SST_WORLD_SCENE, b, 1));
    }
    // Neighbouring tables (19 and Sky 21) are unchanged.
    unsigned near = 0;
    for (unsigned b = 19 * 128; b < 22 * 128; b++) near += (b / 128 != 20) && sst_world_flag_allowed(SST_WORLD_SCENE, b);
    assert(near > 200);
    // Triforce pieces still travel: items 95-97 and story 728/729/730, then 17.
    for (unsigned i = 95; i <= 97; i++) assert(sst_world_flag_allowed(SST_WORLD_ITEM, i));
    assert(sst_world_flag_allowed(SST_WORLD_STORY, 728) && sst_world_flag_allowed(SST_WORLD_STORY, 729) &&
           sst_world_flag_allowed(SST_WORLD_STORY, 730) && sst_world_flag_allowed(SST_WORLD_STORY, 17));
}
static void check_tentalus_heart_local(void) {
    // Tentalus' heart container (HeartCo p1 ffff5552: appear 0x52, collected 0x55) stands in B301
    // and on the Sandship deck (D301 room 0 layers 9/10); both stages use scene table 18. Taken on
    // the deck, the collected flag would rise in a non-boss stage and hide the receiver's container.
    unsigned id = 18 * 128 + 0x55;
    SstWorld w; memset(&w, 0, sizeof w);
    assert(!sst_world_flag_allowed(SST_WORLD_SCENE, id));
    assert(!sst_world_learn(&w, SST_WORLD_SCENE, id) && !sst_world_receive(&w, SST_WORLD_SCENE, id, 1));
    // Only that bit: its Sandship neighbours still travel.
    assert(sst_world_flag_allowed(SST_WORLD_SCENE, id - 1) && sst_world_flag_allowed(SST_WORLD_SCENE, id + 1));
}
int main(void) {
    check_sky_keep_scene_local();
    check_tentalus_heart_local();
    check_scene_applied_line();
    check_scene_trace();
    check_pumm_293_without_292();
    check_observe_without_sender();
    check_scene_catchup();
    check_file_epoch();
    check_story_policy_truthful();
    check_inbox();
    check_rejoined_sender();
    check_item_allow_list();
    check_catchup_edges();
    check_enemy_gates();
    // Song ownership is set-only progress; it must not widen unreviewed chest rewards.
    SstWorld songs={0};
    for(unsigned item=186;item<=193;item++) {
        assert(sst_world_song(item) && sst_world_flag_allowed(SST_WORLD_ITEM,item));
        assert(!sst_world_receive(&songs,SST_WORLD_ITEM,item,0));
        assert(sst_world_receive(&songs,SST_WORLD_ITEM,item,1));
        assert(sst_world_pending(&songs,SST_WORLD_ITEM,item));
        assert(!sst_world_learn(&songs,SST_WORLD_ITEM,item));
        sst_world_applied(&songs,SST_WORLD_ITEM,item);
        assert(!sst_world_pending(&songs,SST_WORLD_ITEM,item));
        assert(sst_world_receive(&songs,SST_WORLD_ITEM,item,1)); // replay repairs a rollback
        SstChestReward unsupported={.index=2,.item=item};assert(!sst_chest_valid(&unsupported));
    }
    assert(!sst_world_song(185) && !sst_world_song(194) && !sst_world_song(65535));
    SstWorld w = {0};
    assert(sst_world_receive(&w,SST_WORLD_STORY,22,1)); // bridge holds until personal Hylia reward is ready
    {   // The gate's two halves (item 180, story 209) never travel as generic flags: only the shared Hylia
        // trial reward carries them, so a receiver can pass the gate only after that transaction.
        SstWorld gate = {0}; unsigned hylia = SST_CONTAINER_CHESTS + 209;
        SstChestReward stone = {.index = hylia, .item = 180}, wrong = {.index = hylia, .item = 68};
        assert(sst_world_flag_allowed(SST_WORLD_STORY, 22) && !sst_world_flag_allowed(SST_WORLD_STORY, 209));
        assert(!sst_world_receive(&gate, SST_WORLD_STORY, 209, 1) && !sst_world_learn(&gate, SST_WORLD_STORY, 209));
        assert(!sst_world_flag_allowed(SST_WORLD_ITEM, 180) && !sst_world_receive(&gate, SST_WORLD_ITEM, 180, 1));
        assert(sst_chest_trial_flag(hylia) == 209 && sst_chest_trial_item(hylia) == 180);
        assert(sst_chest_valid(&stone) && !sst_chest_valid(&wrong));
    }
    assert(sst_world_receive(&w, SST_WORLD_STORY, 1195, 1));
    assert(sst_world_pending(&w, SST_WORLD_STORY, 1195));
    assert(!sst_world_learn(&w, SST_WORLD_STORY, 1195)); // remote state cannot echo
    sst_world_applied(&w, SST_WORLD_STORY, 1195);
    assert(!sst_world_pending(&w, SST_WORLD_STORY, 1195));
    assert(sst_world_receive(&w, SST_WORLD_STORY, 1195, 1)); // replay can repair a rollback
    assert(!sst_world_receive(&w, SST_WORLD_STORY, 1195, 0));
    assert(!sst_world_receive(&w, SST_WORLD_STORY, 1195, 255));
    assert(!sst_world_receive(&w, SST_WORLD_STORY, 5, 1)); // Skyview boss completion
    assert(!sst_world_receive(&w, SST_WORLD_STORY, 7, 1));
    assert(!sst_world_receive(&w, SST_WORLD_STORY, 11, 1));
    assert(!sst_world_receive(&w, SST_WORLD_STORY, 13, 1));
    assert(!sst_world_receive(&w, SST_WORLD_STORY, 15, 1));
    assert(!sst_world_receive(&w, SST_WORLD_STORY, 136, 1)); // Imprisoned event trigger
    assert(!sst_world_receive(&w, SST_WORLD_STORY, 288, 1)); // Bilocyte event trigger
    assert(!sst_world_receive(&w, SST_WORLD_STORY, 775, 1)); // boss refight dialogue
    assert(!sst_world_receive(&w, 255, 65535, 1));
    // Temporary inventory (Bokoblin Base): a teammate's story flag stays pending, is not lost, and
    // local flags are still learned. The inventory marker itself (story 166) is never shared.
    assert(sst_world_apply_held(SST_WORLD_STORY, false) && !sst_world_apply_held(SST_WORLD_STORY, true));
    assert(!sst_world_apply_held(SST_WORLD_ITEM, false) && !sst_world_apply_held(SST_WORLD_SCENE, false));
    assert(!sst_world_flag_allowed(SST_WORLD_STORY, 166) && !sst_world_receive(&w, SST_WORLD_STORY, 166, 1));
    {
        SstWorld base = {0}; unsigned written = 0;
        assert(sst_world_receive(&base, SST_WORLD_STORY, 19, 1) && sst_world_receive(&base, SST_WORLD_STORY, 170, 1));
        for (unsigned tick = 0; tick < 3; tick++) for (unsigned id = 0; id < 1202; id++) {
            bool normal = tick == 2; // items are back on the third pass
            if (!sst_world_pending(&base, SST_WORLD_STORY, id) || sst_world_apply_held(SST_WORLD_STORY, normal)) continue;
            sst_world_applied(&base, SST_WORLD_STORY, id); written++;
            assert(tick == 2 && (id == 19 || id == 170));
        }
        assert(written == 2 && !sst_world_pending(&base, SST_WORLD_STORY, 19));
        assert(sst_world_learn(&base, SST_WORLD_STORY, 46)); // own progress is still announced while held
    }
    // Test-only trial list (SST_STORY_TRIAL): off by default, strict, never admits reserved or encounter IDs.
    assert(!sst_world_flag_allowed(SST_WORLD_STORY, 340) && !sst_world_flag_allowed(SST_WORLD_STORY, 341));
    assert(sst_world_story_trial("340,341") == 2);
    assert(sst_world_flag_allowed(SST_WORLD_STORY, 340) && sst_world_flag_allowed(SST_WORLD_STORY, 341));
    assert(sst_world_receive(&w, SST_WORLD_STORY, 340, 1) && sst_world_flag_allowed(SST_WORLD_STORY, 46));
    for (unsigned i = 0; i < 9; i++) {
        const char *bad = (const char *[]){"136", "340,5", "360", "1202", "340,", ",340", "340;341", "34x", "99999999999"}[i];
        assert(sst_world_story_trial(bad) == 0);
        assert(!sst_world_flag_allowed(SST_WORLD_STORY, 340)); // a bad list also drops the previous one
        assert(!sst_world_flag_allowed(SST_WORLD_STORY, 136) && !sst_world_flag_allowed(SST_WORLD_STORY, 360));
    }
    assert(sst_world_story_trial("1,2,3,4,6,8,9,10,12,14,16,17,18,19,20,21") == 16);
    assert(sst_world_story_trial("1,2,3,4,6,8,9,10,12,14,16,17,18,19,20,21,22") == 0);
    assert(sst_world_story_trial(NULL) == 0 && sst_world_story_trial("") == 0);
    assert(!sst_world_pending(&w, SST_WORLD_STORY, 340)); // pending bits of a dropped trial ID are inert
    // Opt-in quest-item hold (SST_QUEST_HOLD): off by default, strict list, and every release flag
    // reaches the receiver (shared, or the personal 477 crystal-pack transaction).
    for (unsigned id = 0; id < 1202; id++) assert(!sst_world_quest_release(id, 0));
    assert(sst_world_quest_hold("all") == 5);
    for (unsigned id = 0, held = 0; id < 1202; id++) {
        unsigned first = sst_world_quest_release(id, 0);
        assert((first != 0) == (id == 324 || id == 476 || id == 677 || id == 750 || id == 794));
        assert(!sst_world_quest_release(id, SST_QUEST_HOLD_DONE));
        if (!first) { assert(!sst_world_quest_release(id, 1)); continue; }
        held++; assert(sst_world_flag_allowed(SST_WORLD_STORY, id) && held <= 5);
        for (unsigned slot = 0, done; slot < SST_QUEST_HOLD_DONE && (done = sst_world_quest_release(id, slot)); slot++)
            assert(done != id && !sst_world_quest_release(done, 0) && (sst_world_flag_allowed(SST_WORLD_STORY, done) ||
                sst_chest_quest_flag(SST_CONTAINER_CHESTS + done) == done));
    }
    assert(sst_world_quest_release(324, 0) == 325 && sst_world_quest_release(324, 1) == 661);
    assert(sst_world_quest_release(476, 0) == 477 && !sst_world_quest_release(476, 1));
    assert(sst_world_quest_release(677, 0) == 187 && !sst_world_quest_release(677, 1));
    // Life Tree: the seedling (750) and the grown tree (794) both wait for the Thunder Dragon step.
    assert(sst_world_quest_release(750, 0) == 21 && sst_world_quest_release(750, 1) == 462);
    assert(sst_world_quest_release(794, 0) == 21 && sst_world_quest_release(794, 1) == 462);
    assert(sst_world_quest_hold("750,794") == 2 && !sst_world_quest_release(476, 0) && sst_world_quest_release(794, 1) == 462);
    assert(sst_world_quest_hold("476") == 1 && sst_world_quest_release(476, 0) == 477 && !sst_world_quest_release(324, 0));
    assert(sst_world_quest_hold("677,324") == 2 && !sst_world_quest_release(476, 0) && sst_world_quest_release(677, 0));
    // The Life Tree pair is all or nothing: 750 alone would send 794 (the later step) while 750 waits.
    for (unsigned i = 0; i < 13; i++) {
        const char *bad = (const char *[]){"64", "476,", ",476", "476,476", "476;324", "47x", "ALL", "477", "99999999999",
                                           "750", "794", "476,750", "794,677"}[i];
        assert(sst_world_quest_hold("all") == 5 && sst_world_quest_hold(bad) == 0);
        assert(!sst_world_quest_release(476, 0) && !sst_world_quest_release(324, 0) && !sst_world_quest_release(677, 0));
        assert(!sst_world_quest_release(750, 0) && !sst_world_quest_release(794, 0));
    }
    assert(sst_world_quest_hold("794,476,750") == 3 && sst_world_quest_release(750, 0) && sst_world_quest_release(794, 0));
    {   // The bridge loop's order (gate before learn and apply), two players. The collector picks
        // up the cage (476) and leaves before 477: nothing was sent, the teammate stays uncollected.
        // With the hold off the same step sends 476 at once (today's behaviour).
        for (unsigned on = 0; on < 2; on++) {
            SstWorld holder = {0}, mate = {0}; bool own[1202] = {0}, theirs[1202] = {0}; unsigned sent = 0, wrote = 0;
            assert(sst_world_quest_hold(on ? "476" : NULL) == on);
            own[476] = true;
            for (unsigned tick = 0; tick < 4; tick++) {
                if (tick == 2) own[477] = theirs[477] = true; // hand-over; the pack sets the receiver's 477
                for (unsigned side = 0; side < 2; side++) for (unsigned id = 0; id < 1202; id++) {
                    SstWorld *me = side ? &mate : &holder; bool *flag = side ? theirs : own;
                    if (!sst_world_flag_allowed(SST_WORLD_STORY, id)) continue;
                    unsigned done = sst_world_quest_release(id, 0), other = sst_world_quest_release(id, 1);
                    if (done && !flag[done] && !(other && flag[other])) continue;
                    if (flag[id] && sst_world_learn(me, SST_WORLD_STORY, id)) {
                        assert(!side && id == 476 && tick == (on ? 2 : 0)); sent++;
                        assert(sst_world_receive(&mate, SST_WORLD_STORY, id, 1));
                    }
                    if (!sst_world_pending(me, SST_WORLD_STORY, id)) continue;
                    flag[id] = true; sst_world_applied(me, SST_WORLD_STORY, id); wrote++;
                    assert(side && id == 476 && tick == (on ? 2 : 0));
                }
                if (tick == 1) assert(theirs[476] == !on); // the holder could leave here
            }
            assert(sent == 1 && wrote == 1 && theirs[476]);
        }
        // A receiver with the hold on keeps a 476 from a sender without it pending, not lost.
        SstWorld late = {0};
        assert(sst_world_quest_hold("476") == 1 && sst_world_receive(&late, SST_WORLD_STORY, 476, 1));
        assert(sst_world_pending(&late, SST_WORLD_STORY, 476));
        // Either windmill completion flag releases the propeller.
        assert(sst_world_quest_hold("324") == 1 && sst_world_quest_release(324, 0) == 325 && sst_world_quest_release(324, 1) == 661);
    }
    {   // Propeller hand-over (docs/co-op-playthrough.md segment 5), same bridge order as the cage.
        // The collector has Scrapper pick it up (324) and leaves before the repair. The teammate
        // then does its own pickup and repair (325, 661); the collector rejoins later. Hold off:
        // the teammate has 324 without having done it (today's state, live recipe 2). Hold on:
        // nothing is sent before the repair, and the rejoining collector ends repaired with no
        // flag lost and nothing written twice. That the pickup is still there for the teammate
        // is assumed here (the hold does not hold scene switches); recipe 2 checks it live.
        for (unsigned on = 0; on < 2; on++) {
            SstWorld holder = {0}, mate = {0}; bool own[1202] = {0}, theirs[1202] = {0}, wrote_mate[1202] = {0};
            assert(sst_world_quest_hold(on ? "324" : NULL) == on);
            own[324] = true;
            for (unsigned tick = 0; tick < 7; tick++) {
                if (tick == 2) assert(theirs[324] == !on); // the collector left after tick 1
                if (tick == 2 && on) theirs[324] = true;   // the teammate's own pickup
                if (tick == 3) theirs[325] = theirs[661] = true; // the teammate's repair
                for (unsigned side = 0; side < 2; side++) {
                    if (!side && tick >= 2 && tick < 5) continue; // collector offline; its inbox waits (host cache)
                    SstWorld *me = side ? &mate : &holder, *peer = side ? &holder : &mate; bool *flag = side ? theirs : own;
                    for (unsigned id = 0; id < 1202; id++) {
                        if (!sst_world_flag_allowed(SST_WORLD_STORY, id)) continue;
                        unsigned done = sst_world_quest_release(id, 0), other = sst_world_quest_release(id, 1);
                        if (done && !flag[done] && !(other && flag[other])) continue;
                        if (flag[id] && sst_world_learn(me, SST_WORLD_STORY, id)) {
                            if (on && id == 324) assert(side && tick >= 3); // only after a repair, never the collector's
                            assert(sst_world_receive(peer, SST_WORLD_STORY, id, 1));
                        }
                        if (!sst_world_pending(me, SST_WORLD_STORY, id)) continue;
                        if (side) { assert(!wrote_mate[id]); wrote_mate[id] = true; }
                        flag[id] = true; sst_world_applied(me, SST_WORLD_STORY, id);
                    }
                }
            }
            assert(own[324] && own[325] && own[661] && theirs[324] && theirs[325] && theirs[661]);
            assert(!sst_world_pending(&holder, SST_WORLD_STORY, 324) && !sst_world_pending(&mate, SST_WORLD_STORY, 324));
            assert(wrote_mate[324] == !on); // hold on: the teammate's 324 is its own, never a received one
        }
        assert(sst_world_quest_hold(NULL) == 0);
    }
    {   // Life Tree (docs/co-op-playthrough.md segment 8, world-sync.md recipe 5), same bridge order.
        // The collector digs the seedling (750), plants it and sees the tree grown (794, by its TSV
        // name; the fruit is then to pick) and leaves before taking the fruit to the Thunder Dragon (21/462). Hold
        // off: the teammate has 750 and 794 with no seedling and no fruit (today's state). Hold on:
        // nothing of the chain reaches the teammate before 21/462, so it is left on the undug state
        // and walks the chain itself. The returning collector then gets 21/462 first and only
        // after them its own 794, in ascending order; nothing is written twice. The dig spot's
        // scene switch is not held; recipe 5 checks it live.
        for (unsigned on = 0; on < 2; on++) {
            SstWorld holder = {0}, mate = {0}; bool own[1202] = {0}, theirs[1202] = {0}, wrote_mate[1202] = {0};
            unsigned order[8], n = 0;
            assert(sst_world_quest_hold(on ? "750,794" : NULL) == 2 * on);
            own[750] = true;
            for (unsigned tick = 0; tick < 8; tick++) {
                if (tick == 1) own[794] = true;                    // the collector plants
                if (tick == 2) assert(theirs[750] == !on && theirs[794] == !on); // left after tick 1
                if (tick == 2 && on) theirs[750] = true;           // the teammate's own dig
                if (tick == 3 && on) theirs[794] = true;           // its own planting
                if (tick == 4) theirs[21] = theirs[462] = true;    // its fruit healed the dragon
                for (unsigned side = 0; side < 2; side++) {
                    if (!side && tick >= 2 && tick < 6) continue; // collector offline; its inbox waits (host cache)
                    SstWorld *me = side ? &mate : &holder, *peer = side ? &holder : &mate; bool *flag = side ? theirs : own;
                    for (unsigned id = 0; id < 1202; id++) {
                        if (!sst_world_flag_allowed(SST_WORLD_STORY, id)) continue;
                        unsigned done = sst_world_quest_release(id, 0), other = sst_world_quest_release(id, 1);
                        if (done && !flag[done] && !(other && flag[other])) continue;
                        if (flag[id] && sst_world_learn(me, SST_WORLD_STORY, id)) {
                            if (on && (id == 750 || id == 794)) assert(tick >= 4 && (side || tick >= 6)); // only after 21/462
                            assert(sst_world_receive(peer, SST_WORLD_STORY, id, 1));
                        }
                        if (!sst_world_pending(me, SST_WORLD_STORY, id)) continue;
                        if (side) { assert(!wrote_mate[id]); wrote_mate[id] = true; }
                        else { assert(n < 8); order[n++] = id; }
                        flag[id] = true; sst_world_applied(me, SST_WORLD_STORY, id);
                    }
                }
            }
            for (unsigned id = 0; id < 1202; id++) if (id == 21 || id == 462 || id == 750 || id == 794)
                assert(own[id] && theirs[id] && !sst_world_pending(&holder, SST_WORLD_STORY, id) && !sst_world_pending(&mate, SST_WORLD_STORY, id));
            assert(wrote_mate[750] == !on && wrote_mate[794] == !on); // hold on: the teammate's own steps
            // The collector's writes on the pass it rejoins: 21 and 462 first. With the hold on, the
            // teammate's 750/794 arrived as well and land after them (its own flags, written again,
            // a no-op); with it off they were known from the start and nothing else is pending.
            assert(n == (on ? 4u : 2u) && order[0] == 21 && order[1] == 462);
            if (on) assert(order[2] == 750 && order[3] == 794);
        }
        {   // A receiver that holds 750/794 gets them only after 21, in ascending order on one pass:
            // 21 and 462 first, then 750 and 794 (released because 21 is now set here).
            SstWorld late = {0}; bool flag[1202] = {0}; unsigned order[8], n = 0;
            assert(sst_world_quest_hold("750,794") == 2);
            for (unsigned i = 0; i < 4; i++) assert(sst_world_receive(&late, SST_WORLD_STORY, (unsigned[]){794, 750, 462, 21}[i], 1));
            for (unsigned pass = 0; pass < 2; pass++) for (unsigned id = 0; id < 1202; id++) {
                if (!sst_world_flag_allowed(SST_WORLD_STORY, id)) continue;
                unsigned done = sst_world_quest_release(id, 0), other = sst_world_quest_release(id, 1);
                if (done && !flag[done] && !(other && flag[other])) continue;
                if (!sst_world_pending(&late, SST_WORLD_STORY, id)) continue;
                assert(pass == 0 && n < 8); order[n++] = id; flag[id] = true; sst_world_applied(&late, SST_WORLD_STORY, id);
            }
            assert(n == 4 && order[0] == 21 && order[1] == 462 && order[2] == 750 && order[3] == 794);
            // Without 21/462 nothing of the chain lands: 750 and 794 stay pending.
            SstWorld early = {0}; bool none[1202] = {0};
            assert(sst_world_receive(&early, SST_WORLD_STORY, 750, 1) && sst_world_receive(&early, SST_WORLD_STORY, 794, 1));
            for (unsigned id = 0; id < 1202; id++) {
                unsigned done = sst_world_quest_release(id, 0), other = sst_world_quest_release(id, 1);
                if (done && !none[done] && !(other && none[other])) continue;
                assert(!sst_world_pending(&early, SST_WORLD_STORY, id));
            }
            assert(sst_world_pending(&early, SST_WORLD_STORY, 750) && sst_world_pending(&early, SST_WORLD_STORY, 794));
        }
        assert(sst_world_quest_hold(NULL) == 0);
    }
    {   // A held flag whose completion never comes is surfaced: counted in the world status line
        // (Multiplayer tab) and logged once when it starts waiting, not once per bridge pass.
        char line[320], plain[320];
        sst_world_reset(); sst_world_status(plain, sizeof plain, NULL);
        assert(sst_world_quest_hold(NULL) == 0 && !sst_world_quest_held(476, true) && !sst_world_quest_held_count());
        assert(sst_world_quest_hold("476,324") == 2);
        assert(!sst_world_quest_held(677, true) && !sst_world_quest_held_count()); // not enabled
        assert(!sst_world_quest_held(477, true) && !sst_world_quest_held(0, true) && !sst_world_quest_held(5000, true));
        assert(!sst_world_quest_held(476, false) && !sst_world_quest_held_count()); // not set yet
        assert(sst_world_quest_held(476, true) && sst_world_quest_held_count() == 1); // the log edge
        for (int pass = 0; pass < 100; pass++) assert(!sst_world_quest_held(476, true));
        sst_world_status(line, sizeof line, NULL);
        assert(strstr(line, plain) == line && strstr(line, "1 quest item held until completion"));
        assert(sst_world_quest_held(324, true) && sst_world_quest_held_count() == 2);
        sst_world_status(line, sizeof line, NULL); assert(strstr(line, "2 quest items held until completion"));
        assert(!sst_world_quest_held(324, false) && sst_world_quest_held_count() == 1); // released
        assert(sst_world_quest_held(324, true)); // held again: a new wait, logged again
        assert(sst_world_quest_hold("476") == 1 && sst_world_quest_held_count() == 1); // 324 no longer held
        assert(sst_world_quest_hold(NULL) == 0 && !sst_world_quest_held_count());
        sst_world_status(line, sizeof line, NULL); assert(!strcmp(line, plain)); // off: line unchanged
        assert(sst_world_quest_hold("476") == 1 && sst_world_quest_held(476, true));
        sst_world_reset(); assert(!sst_world_quest_held_count()); // a new session re-notes and logs
        assert(sst_world_quest_held(476, true) && !sst_world_quest_held(476, false) && !sst_world_quest_held_count());
    }
    {   // Opt-in Gate of Time group (SST_SHARE_GATE=1, docs/world-sync.md): 340 gate raised, 132 second
        // Imprisoned beaten, 341 gate opened. A receiver writes none of them until both 340 and 132
        // are known, so 340 never lands alone (it would skip the raise scene and strand the player).
        static const unsigned gate[] = {132, 340, 341};
        bool wrote[1202], stuck = false; // wrote = the receiver's save; stuck = 132's write does not take
#define GATE_PASS(world) for (unsigned id = 0; id < 1202; id++) \
            if (sst_world_pending(&(world), SST_WORLD_STORY, id) && !sst_world_gate_held(&(world), SST_WORLD_STORY, id, wrote[132]) && \
                !(id == 132 && stuck)) { sst_world_applied(&(world), SST_WORLD_STORY, id); wrote[id] = true; }
        // Off (the default, and any value but "1"): byte-for-byte the old policy.
        for (unsigned i = 0; i < 6; i++)
            assert(!sst_world_share_gate((const char *[]){NULL, "", "0", "yes", "11", " 1"}[i]));
        SstWorld off = {0};
        for (unsigned i = 0; i < 3; i++) {
            assert(!sst_world_flag_allowed(SST_WORLD_STORY, gate[i]) && !sst_world_receive(&off, SST_WORLD_STORY, gate[i], 1));
            assert(!sst_world_gate_held(&off, SST_WORLD_STORY, gate[i], false) && !sst_world_pending(&off, SST_WORLD_STORY, gate[i]));
        }
        // Off with the test-only trial list: 340 still applies alone, as before.
        assert(sst_world_story_trial("340") == 1 && sst_world_receive(&off, SST_WORLD_STORY, 340, 1));
        memset(wrote, 0, sizeof wrote); GATE_PASS(off); assert(wrote[340]);
        assert(sst_world_story_trial(NULL) == 0);
        // On: the three IDs travel, other IDs and kinds are never held.
        assert(sst_world_share_gate("1"));
        for (unsigned i = 0; i < 3; i++) assert(sst_world_flag_allowed(SST_WORLD_STORY, gate[i]));
        assert(!sst_world_flag_allowed(SST_WORLD_STORY, 796));
        SstWorld rx = {0};
        assert(!sst_world_gate_held(&rx, SST_WORLD_STORY, 46, false) && !sst_world_gate_held(&rx, SST_WORLD_ITEM, 340, false) &&
               !sst_world_gate_held(&rx, SST_WORLD_SCENE, 132, false));
        // 340 alone is held across passes, pending and not lost; 341 waits with it.
        memset(wrote, 0, sizeof wrote);
        assert(sst_world_receive(&rx, SST_WORLD_STORY, 340, 1));
        for (int pass = 0; pass < 3; pass++) { GATE_PASS(rx); }
        assert(!wrote[340] && sst_world_pending(&rx, SST_WORLD_STORY, 340) && sst_world_gate_held(&rx, SST_WORLD_STORY, 340, false));
        assert(sst_world_receive(&rx, SST_WORLD_STORY, 341, 1));
        GATE_PASS(rx); assert(!wrote[340] && !wrote[341]);
        // 132 arrives: 132, 340 and 341 are written in the same pass.
        assert(sst_world_receive(&rx, SST_WORLD_STORY, 132, 1));
        GATE_PASS(rx); assert(wrote[132] && wrote[340] && wrote[341]);
        for (unsigned i = 0; i < 3; i++) assert(!sst_world_pending(&rx, SST_WORLD_STORY, gate[i]));
        // 132 alone (no raise known) is held too.
        SstWorld solo = {0}; memset(wrote, 0, sizeof wrote);
        assert(sst_world_receive(&solo, SST_WORLD_STORY, 132, 1)); GATE_PASS(solo); assert(!wrote[132]);
        // Late joiner: the catch-up burst arrives in any order; nothing lands before the pair is complete.
        SstWorld late = {0}; memset(wrote, 0, sizeof wrote);
        assert(sst_world_receive(&late, SST_WORLD_STORY, 341, 1)); GATE_PASS(late);
        assert(sst_world_receive(&late, SST_WORLD_STORY, 340, 1)); GATE_PASS(late);
        assert(sst_world_receive(&late, SST_WORLD_STORY, 46, 1)); GATE_PASS(late); // ordinary flags still flow
        assert(wrote[46] && !wrote[340] && !wrote[341]);
        assert(sst_world_receive(&late, SST_WORLD_STORY, 132, 1)); GATE_PASS(late);
        assert(wrote[132] && wrote[340] && wrote[341]);
        // 132 received but its write does not take (or has no location): 340 and 341 still wait,
        // because they need 132 in the receiver's own save, not only a received copy.
        SstWorld fail = {0}; memset(wrote, 0, sizeof wrote); stuck = true;
        for (unsigned i = 0; i < 3; i++) assert(sst_world_receive(&fail, SST_WORLD_STORY, gate[i], 1));
        for (int pass = 0; pass < 3; pass++) { GATE_PASS(fail); }
        assert(!wrote[132] && !wrote[340] && !wrote[341] && sst_world_pending(&fail, SST_WORLD_STORY, 340));
        stuck = false; GATE_PASS(fail); assert(wrote[132] && wrote[340] && wrote[341]);
        // A receiver who beat the second Imprisoned (132 set locally) takes 340 at once.
        SstWorld own = {0}; memset(wrote, 0, sizeof wrote); wrote[132] = wrote[341] = true;
        assert(sst_world_learn(&own, SST_WORLD_STORY, 132) && sst_world_receive(&own, SST_WORLD_STORY, 340, 1));
        GATE_PASS(own); assert(wrote[340]);
#undef GATE_PASS
        // Off again: the IDs are refused and nothing is held.
        assert(!sst_world_share_gate(NULL) && !sst_world_flag_allowed(SST_WORLD_STORY, 340) && !sst_world_gate_held(&solo, SST_WORLD_STORY, 132, false));
    }
    {   // Endgame temple pair (docs/co-op-playthrough.md section 10): 345/342 are set by the scene after
        // the statue falls (F407), reached only through the 484 chain, which a receiver of 17/484/798
        // never plays. They are shared, and a teammate's copy is written only once the gate is open
        // (341) in this save, or 342 would put a receiver who has not reached the gate on the
        // Sealed Temple's last layer. The engine passes `need && own(need)` (patch 0147).
        bool wrote[1202];
#define TEMPLE_PASS(world) for (unsigned id = 0; id < 1202; id++) { unsigned need = sst_world_held_until(SST_WORLD_STORY, id); \
            if (sst_world_pending(&(world), SST_WORLD_STORY, id) && !sst_world_gate_held(&(world), SST_WORLD_STORY, id, need && wrote[need])) \
                { sst_world_applied(&(world), SST_WORLD_STORY, id); wrote[id] = true; } }
        assert(!sst_world_share_gate(NULL)); // default: the gate group stays local
        assert(sst_world_flag_allowed(SST_WORLD_STORY, 342) && sst_world_flag_allowed(SST_WORLD_STORY, 345));
        assert(sst_world_held_until(SST_WORLD_STORY, 342) == 341 && sst_world_held_until(SST_WORLD_STORY, 345) == 341);
        assert(sst_world_held_until(SST_WORLD_STORY, 340) == 132 && sst_world_held_until(SST_WORLD_STORY, 341) == 132);
        assert(!sst_world_held_until(SST_WORLD_STORY, 17) && !sst_world_held_until(SST_WORLD_STORY, 484) &&
               !sst_world_held_until(SST_WORLD_STORY, 798) && !sst_world_held_until(SST_WORLD_ITEM, 342) &&
               !sst_world_held_until(SST_WORLD_STORY, 5000));
        assert(!sst_world_gate_held(&(SstWorld){0}, SST_WORLD_ITEM, 342, false) && !sst_world_gate_held(&(SstWorld){0}, SST_WORLD_SCENE, 345, false));
        // Before the gate: the ending flags land, 342/345 stay pending across passes, never lost.
        SstWorld rx = {0}; memset(wrote, 0, sizeof wrote);
        static const unsigned ending[] = {17, 728, 729, 730, 484, 342, 345, 798};
        for (unsigned i = 0; i < 8; i++) assert(sst_world_receive(&rx, SST_WORLD_STORY, ending[i], 1));
        for (int pass = 0; pass < 3; pass++) { TEMPLE_PASS(rx); }
        assert(wrote[17] && wrote[484] && wrote[798] && !wrote[342] && !wrote[345]);
        assert(sst_world_pending(&rx, SST_WORLD_STORY, 342) && sst_world_pending(&rx, SST_WORLD_STORY, 345));
        // The receiver opens its own gate (341 is read from its save, local by default): both land.
        wrote[341] = true;
        TEMPLE_PASS(rx); assert(wrote[342] && wrote[345] && !sst_world_pending(&rx, SST_WORLD_STORY, 342));
        // Gate already open (the usual case after the third Triforce piece): taken at once, any order.
        SstWorld open = {0}; memset(wrote, 0, sizeof wrote); wrote[341] = true;
        assert(sst_world_receive(&open, SST_WORLD_STORY, 345, 1)); TEMPLE_PASS(open); assert(wrote[345]);
        assert(sst_world_receive(&open, SST_WORLD_STORY, 342, 1)); TEMPLE_PASS(open); assert(wrote[342]);
        // With SST_SHARE_GATE=1 a received 341 that is written in the same pass releases them too
        // (ascending order: 132, 340, 341, then 342, 345).
        assert(sst_world_share_gate("1"));
        SstWorld both = {0}; memset(wrote, 0, sizeof wrote);
        static const unsigned all[] = {345, 342, 341, 340, 132};
        for (unsigned i = 0; i < 5; i++) assert(sst_world_receive(&both, SST_WORLD_STORY, all[i], 1));
        TEMPLE_PASS(both); assert(wrote[132] && wrote[340] && wrote[341] && wrote[342] && wrote[345]);
#undef TEMPLE_PASS
        assert(!sst_world_share_gate(NULL));
    }
    {   // Layer-selecting flags audit (docs/world-sync.md, 2026-12-16): 36 (Fi / Hero's Tunic; Skyloft
        // layer 4, Sky layer 2) is set only by the statue scene after the sword pull, and the
        // pedestal reads 3, so a receiver of 3/38 never plays it. It travels, and a teammate's copy
        // is written once the receiver's own Wing Ceremony (39, local) is done, so a player still
        // before the ceremony keeps the race layers.
        bool wrote[1202];
#define FI_PASS(world) for (unsigned id = 0; id < 1202; id++) { unsigned need = sst_world_held_until(SST_WORLD_STORY, id); \
            if (sst_world_pending(&(world), SST_WORLD_STORY, id) && !sst_world_gate_held(&(world), SST_WORLD_STORY, id, need && wrote[need])) \
                { sst_world_applied(&(world), SST_WORLD_STORY, id); wrote[id] = true; } }
        assert(sst_world_flag_allowed(SST_WORLD_STORY, 36) && !sst_world_flag_allowed(SST_WORLD_STORY, 39));
        assert(sst_world_held_until(SST_WORLD_STORY, 36) == 39 && !sst_world_held_until(SST_WORLD_ITEM, 36) &&
               !sst_world_held_until(SST_WORLD_STORY, 3) && !sst_world_held_until(SST_WORLD_STORY, 38) &&
               !sst_world_held_until(SST_WORLD_STORY, 39));
        assert(!sst_world_gate_held(&(SstWorld){0}, SST_WORLD_SCENE, 36, false));
        // Before the ceremony: the sword flags land, 36 stays pending across passes, never lost.
        SstWorld rx = {0}; memset(wrote, 0, sizeof wrote);
        static const unsigned sword[] = {3, 36, 38};
        for (unsigned i = 0; i < 3; i++) assert(sst_world_receive(&rx, SST_WORLD_STORY, sword[i], 1));
        for (int pass = 0; pass < 3; pass++) { FI_PASS(rx); }
        assert(wrote[3] && wrote[38] && !wrote[36] && sst_world_pending(&rx, SST_WORLD_STORY, 36));
        wrote[39] = true; // the receiver finishes its own ceremony
        FI_PASS(rx); assert(wrote[36] && !sst_world_pending(&rx, SST_WORLD_STORY, 36));
        // Ceremony already done (the usual case): taken at once.
        SstWorld done = {0}; memset(wrote, 0, sizeof wrote); wrote[39] = true;
        assert(sst_world_receive(&done, SST_WORLD_STORY, 36, 1)); FI_PASS(done); assert(wrote[36]);
        // Ceremony gone (joiner_deadlock_test): once 17 or 22 is set here, Skyloft loads 6-9, which
        // hold neither the ceremony nor a first-dive setter, so 36 lands without 39. A received 22
        // still pending (its trial grant not here yet) does not count: Skyloft can still load 3.
        SstWorld gone = {0}; memset(wrote, 0, sizeof wrote);
        assert(sst_world_receive(&gone, SST_WORLD_STORY, 22, 1) && sst_world_receive(&gone, SST_WORLD_STORY, 36, 1));
        for (int pass = 0; pass < 3; pass++) {
            for (unsigned id = 0; id < 1202; id++) { // FI_PASS, with 22 held by its trial gate
                unsigned need = sst_world_held_until(SST_WORLD_STORY, id);
                if (id != 22 && sst_world_pending(&gone, SST_WORLD_STORY, id) &&
                    !sst_world_gate_held(&gone, SST_WORLD_STORY, id, need && wrote[need]))
                    { sst_world_applied(&gone, SST_WORLD_STORY, id); wrote[id] = true; }
            }
        }
        assert(!wrote[36] && sst_world_pending(&gone, SST_WORLD_STORY, 36));
        sst_world_applied(&gone, SST_WORLD_STORY, 22); wrote[22] = true; // the trial grant arrives
        FI_PASS(gone); assert(wrote[36] && !wrote[39]);
        SstWorld late = {0}; memset(wrote, 0, sizeof wrote);
        assert(sst_world_receive(&late, SST_WORLD_STORY, 36, 1) && sst_world_receive(&late, SST_WORLD_STORY, 17, 1));
        FI_PASS(late); assert(wrote[17] && wrote[36]); // 17 is written first (ascending), then 36
#undef FI_PASS
    }
    {   // Event self-skip audit (docs/world-sync.md, 2026-12-16): B301's only loadzone to Nayru's flame
        // (ScChang 0xFC12, SCEN 3, EVNT 1: sets 583 and 15, gives the White Sword) is disabled by story
        // 583 (dTgSceneChange_c::checkDisabled). A receiver of 583 before its own Tentalus would never
        // play the flame and never set 15 (Beat Sandship, Sand Sea layer 3). 583 travels, and a
        // teammate's copy is written once 15 (local) is set in this save; the sword tier travels apart.
        bool wrote[1202];
#define FLAME_PASS(world) for (unsigned id = 0; id < 1202; id++) { unsigned need = sst_world_held_until(SST_WORLD_STORY, id); \
            if (sst_world_pending(&(world), SST_WORLD_STORY, id) && !sst_world_gate_held(&(world), SST_WORLD_STORY, id, need && wrote[need])) \
                { sst_world_applied(&(world), SST_WORLD_STORY, id); wrote[id] = true; } }
        assert(sst_world_flag_allowed(SST_WORLD_STORY, 583) && !sst_world_flag_allowed(SST_WORLD_STORY, 15));
        assert(sst_world_held_until(SST_WORLD_STORY, 583) == 15 && !sst_world_held_until(SST_WORLD_ITEM, 583) &&
               !sst_world_held_until(SST_WORLD_STORY, 15) && !sst_world_held_until(SST_WORLD_STORY, 463) &&
               !sst_world_held_until(SST_WORLD_STORY, 582) && !sst_world_held_until(SST_WORLD_STORY, 350));
        assert(!sst_world_gate_held(&(SstWorld){0}, SST_WORLD_SCENE, 583, false) &&
               !sst_world_gate_held(&(SstWorld){0}, SST_WORLD_ITEM, 583, false));
        // Before its own Tentalus: the Sandship flags land, 583 stays pending across passes, never lost.
        SstWorld rx = {0}; memset(wrote, 0, sizeof wrote);
        static const unsigned sandship[] = {272, 583};
        for (unsigned i = 0; i < 2; i++) assert(sst_world_receive(&rx, SST_WORLD_STORY, sandship[i], 1));
        for (int pass = 0; pass < 3; pass++) { FLAME_PASS(rx); }
        assert(wrote[272] && !wrote[583] && sst_world_pending(&rx, SST_WORLD_STORY, 583));
        wrote[15] = true; // the receiver plays its own flame scene
        FLAME_PASS(rx); assert(wrote[583] && !sst_world_pending(&rx, SST_WORLD_STORY, 583));
        // Sandship already beaten here (the usual case): taken at once.
        SstWorld done = {0}; memset(wrote, 0, sizeof wrote); wrote[15] = true;
        assert(sst_world_receive(&done, SST_WORLD_STORY, 583, 1)); FLAME_PASS(done); assert(wrote[583]);
        // The holder still announces its own 583 (the hold is on the receiving side only).
        SstWorld tx = {0};
        assert(sst_world_learn(&tx, SST_WORLD_STORY, 583) && !sst_world_pending(&tx, SST_WORLD_STORY, 583));
#undef FLAME_PASS
    }
    {   // Event self-skip audit, tadtones (docs/world-sync.md): the Flooded Great Tree (F103_1 layer 1)
        // ScChangs 0xFC49/0xFC4B to the Water Dragon's scene (layer 13 entrance 2, EVNT 0: sets 80 and
        // 82) are disabled by 80, and 80 puts F103_1 on layer 2. 82 (tadtone music scroll, local) is
        // set only there (299_00). A teammate's 80 is written once 82 is set in this save, or once 18
        // (all tadtones collected, shared) is set here: then nothing is left to collect.
        bool wrote[1202];
#define TADTONE_PASS(world) for (unsigned id = 0; id < 1202; id++) { unsigned need = sst_world_held_until(SST_WORLD_STORY, id); \
            if (sst_world_pending(&(world), SST_WORLD_STORY, id) && !sst_world_gate_held(&(world), SST_WORLD_STORY, id, need && wrote[need])) \
                { sst_world_applied(&(world), SST_WORLD_STORY, id); wrote[id] = true; } }
        assert(sst_world_flag_allowed(SST_WORLD_STORY, 80) && !sst_world_flag_allowed(SST_WORLD_STORY, 82) &&
               sst_world_flag_allowed(SST_WORLD_STORY, 18) && sst_world_flag_allowed(SST_WORLD_STORY, 81));
        assert(sst_world_held_until(SST_WORLD_STORY, 80) == 82 && !sst_world_held_until(SST_WORLD_ITEM, 80) &&
               !sst_world_held_until(SST_WORLD_STORY, 81) && !sst_world_held_until(SST_WORLD_STORY, 18) &&
               !sst_world_held_until(SST_WORLD_STORY, 88) && !sst_world_held_until(SST_WORLD_STORY, 170) &&
               !sst_world_held_until(SST_WORLD_STORY, 19) && !sst_world_held_until(SST_WORLD_STORY, 130));
        assert(!sst_world_gate_held(&(SstWorld){0}, SST_WORLD_SCENE, 80, false) &&
               !sst_world_gate_held(&(SstWorld){0}, SST_WORLD_ITEM, 80, false));
        // Before its own scene: 81 lands, 80 stays pending across passes.
        SstWorld rx = {0}; memset(wrote, 0, sizeof wrote);
        for (unsigned id = 80; id <= 81; id++) assert(sst_world_receive(&rx, SST_WORLD_STORY, id, 1));
        for (int pass = 0; pass < 3; pass++) { TADTONE_PASS(rx); }
        assert(wrote[81] && !wrote[80] && sst_world_pending(&rx, SST_WORLD_STORY, 80));
        wrote[80] = wrote[82] = true; // the receiver plays the Water Dragon's scene
        TADTONE_PASS(rx); assert(!sst_world_pending(&rx, SST_WORLD_STORY, 80));
        // The team collected them all first: 18 arrives, 80 follows in the same pass.
        SstWorld late = {0}; memset(wrote, 0, sizeof wrote);
        assert(sst_world_receive(&late, SST_WORLD_STORY, 80, 1)); TADTONE_PASS(late);
        assert(!wrote[80] && sst_world_pending(&late, SST_WORLD_STORY, 80));
        assert(sst_world_receive(&late, SST_WORLD_STORY, 18, 1)); TADTONE_PASS(late);
        assert(wrote[18] && wrote[80] && !sst_world_pending(&late, SST_WORLD_STORY, 80));
        // 18 learned locally (own collection, 82 cleared again by 299_02) releases it as well.
        SstWorld own = {0}; memset(wrote, 0, sizeof wrote);
        assert(sst_world_learn(&own, SST_WORLD_STORY, 18) && sst_world_receive(&own, SST_WORLD_STORY, 80, 1));
        TADTONE_PASS(own); assert(wrote[80]);
#undef TADTONE_PASS
    }
    {   // Levias pair (docs/world-sync.md "Levias' first talk (200)"): 200 is set only by Levias' first
        // talk, which 120_01 reaches only while 17, 22, 369 and 19 are clear. Without it the Thunder
        // Dragon (F302 layer 1) and Imprisoned 3 (F401 layer 4) are never loaded. A teammate's 200 is
        // written once this save has the gate open (341: temple layer 5 has no closed gate) and
        // Imprisoned 2 beaten (132: F401 layer 4 replaces its fight), and 19 or 369 is known (the
        // talk is unreachable); until then the player can still meet Levias. 368 follows 200, so the
        // island never sits in its fight state (368 set, 200 clear) and Pumm's chain opens.
        bool wrote[1202];
#define LEVIAS_PASS(world) for (unsigned id = 0; id < 1202; id++) { unsigned need = sst_world_held_until(SST_WORLD_STORY, id), \
            also = sst_world_held_also(SST_WORLD_STORY, id); \
            if (sst_world_pending(&(world), SST_WORLD_STORY, id) && \
                !sst_world_gate_held(&(world), SST_WORLD_STORY, id, need && wrote[need] && (!also || wrote[also]))) \
                { sst_world_applied(&(world), SST_WORLD_STORY, id); wrote[id] = true; } }
        assert(sst_world_flag_allowed(SST_WORLD_STORY, 200) && sst_world_flag_allowed(SST_WORLD_STORY, 368));
        assert(sst_world_held_until(SST_WORLD_STORY, 200) == 341 && sst_world_held_also(SST_WORLD_STORY, 200) == 132 &&
               sst_world_held_until(SST_WORLD_STORY, 368) == 200 && !sst_world_held_also(SST_WORLD_STORY, 368) &&
               !sst_world_held_also(SST_WORLD_STORY, 342) && !sst_world_held_also(SST_WORLD_ITEM, 200));
        assert(!sst_world_held_until(SST_WORLD_STORY, 19) && !sst_world_held_until(SST_WORLD_STORY, 369) &&
               !sst_world_held_until(SST_WORLD_ITEM, 200) && !sst_world_held_until(SST_WORLD_SCENE, 368));
        assert(!sst_world_gate_held(&(SstWorld){0}, SST_WORLD_ITEM, 200, false) && !sst_world_gate_held(&(SstWorld){0}, SST_WORLD_SCENE, 368, false));
        // The fight start arrives first (the sender sets 368 long before 200): it waits for 200 here.
        SstWorld rx = {0}; memset(wrote, 0, sizeof wrote);
        assert(sst_world_receive(&rx, SST_WORLD_STORY, 368, 1));
        LEVIAS_PASS(rx); assert(!wrote[368] && sst_world_pending(&rx, SST_WORLD_STORY, 368));
        // 200 arrives before this player beat Imprisoned 2: held, even with the song part known.
        assert(sst_world_receive(&rx, SST_WORLD_STORY, 200, 1) && sst_world_receive(&rx, SST_WORLD_STORY, 19, 1));
        for (int pass = 0; pass < 3; pass++) { LEVIAS_PASS(rx); }
        assert(wrote[19] && !wrote[200] && !wrote[368] && sst_world_pending(&rx, SST_WORLD_STORY, 200));
        // Imprisoned 2 beaten but the gate still closed here: held (layer 5 has no closed gate).
        wrote[132] = true;
        for (int pass = 0; pass < 3; pass++) { LEVIAS_PASS(rx); }
        assert(!wrote[200] && !wrote[368]);
        // Gate open too (341 and 132 read from the save): 200, then 368, land in one pass.
        wrote[341] = true;
        LEVIAS_PASS(rx); assert(wrote[200] && wrote[368] && !sst_world_pending(&rx, SST_WORLD_STORY, 368));
        // 341 and 132 set but neither 19 nor 369 known: Levias' first talk is still reachable, so 200 waits.
        SstWorld early = {0}; memset(wrote, 0, sizeof wrote); wrote[132] = wrote[341] = true;
        assert(sst_world_receive(&early, SST_WORLD_STORY, 368, 1) && sst_world_receive(&early, SST_WORLD_STORY, 200, 1));
        for (int pass = 0; pass < 3; pass++) { LEVIAS_PASS(early); }
        assert(!wrote[200] && !wrote[368]);
        // The finished song (369) arrives: the talk can no longer set 200, so both land.
        assert(sst_world_receive(&early, SST_WORLD_STORY, 369, 1));
        LEVIAS_PASS(early); assert(wrote[369] && wrote[200] && wrote[368]);
        // A player whose own 19 is set (learned from the save) takes 200 at once.
        SstWorld own = {0}; memset(wrote, 0, sizeof wrote); wrote[132] = wrote[341] = true;
        assert(sst_world_learn(&own, SST_WORLD_STORY, 19) && sst_world_receive(&own, SST_WORLD_STORY, 200, 1));
        LEVIAS_PASS(own); assert(wrote[200]);
        // 368 without any 200 never lands.
        SstWorld lone = {0}; memset(wrote, 0, sizeof wrote); wrote[132] = wrote[341] = true;
        assert(sst_world_learn(&lone, SST_WORLD_STORY, 369) && sst_world_receive(&lone, SST_WORLD_STORY, 368, 1));
        for (int pass = 0; pass < 3; pass++) { LEVIAS_PASS(lone); }
        assert(!wrote[368] && sst_world_pending(&lone, SST_WORLD_STORY, 368));
#undef LEVIAS_PASS
    }
    assert(sst_world_quest_hold(NULL) == 0 && sst_world_quest_hold("") == 0 && !sst_world_quest_release(476, 0));
    assert(!sst_world_flag_allowed(SST_WORLD_ITEM, 180)); // Stone needs its trial receipt
    assert(!sst_world_receive(&w,SST_WORLD_ITEM,180,1));
    assert(!sst_world_flag_allowed(SST_WORLD_ITEM, 2)); // rupees
    for (unsigned item=108;item<=111;item++) assert(!sst_world_flag_allowed(SST_WORLD_ITEM,item));
    for (unsigned item = 0; item < 512; item++) if (sst_chest_pouch_quantity(item))
        assert(!sst_world_flag_allowed(SST_WORLD_ITEM, item));
    assert(!sst_world_flag_allowed(SST_WORLD_ITEM, 113)); // additive capacity needs receipts
    assert(!sst_world_receive(&w,SST_WORLD_ITEM,113,1));
    assert(!sst_world_flag_allowed(SST_WORLD_ITEM, 126)); // potion bottles are native pouch objects
    assert(!sst_world_flag_allowed(SST_WORLD_ITEM, 153)); // bottles are pouch objects
    assert(!sst_world_flag_allowed(SST_WORLD_ITEM, 93)); // boss heart containers remain personal
    assert(!sst_world_flag_allowed(SST_WORLD_ITEM, 94)); // heart pieces require complete transactions
    for (unsigned i = 0; i < 3; i++) {
        unsigned tool = (unsigned[]){49,53,137}[i];
        assert(!sst_world_flag_allowed(SST_WORLD_ITEM, tool));
        assert(!sst_world_receive(&w, SST_WORLD_ITEM, tool, 1)); // no ownership without a receipt
    }
    assert(!sst_world_flag_allowed(SST_WORLD_ITEM, 19)); // Bow requires ownership/ammo/receipt
    assert(!sst_world_flag_allowed(SST_WORLD_ITEM, 92)); // Bomb Bag requires ownership/wheel/receipt
    assert(sst_world_flag_allowed(SST_WORLD_ITEM, 52)); // slingshot
    for (unsigned i = 0; i < 8; i++) {
        unsigned id = (unsigned[]){71,75,76,77,90,91,105,140}[i];
        assert(sst_world_flag_allowed(SST_WORLD_ITEM, id));
        assert(sst_world_receive(&w, SST_WORLD_ITEM, id, 1));
    }
    assert(!sst_world_receive(&w, SST_WORLD_ITEM, 65536 + 20, 1));
    assert(sst_world_receive(&w, SST_WORLD_SCENE, 17, 1));
    assert(sst_world_pending(&w, SST_WORLD_SCENE, 17));
    sst_world_protect_scene(&w, 17); // newly discovered chest receipt removes queued switch writes
    assert(!sst_world_pending(&w, SST_WORLD_SCENE, 17));
    assert(!sst_world_receive(&w, SST_WORLD_SCENE, 17, 1));
    assert(!sst_world_learn(&w, SST_WORLD_SCENE, 17));
    assert(!(w.known[SST_WORLD_SCENE][17 / 8] & (1u << (17 % 8))));
    assert(sst_world_receive(&w, SST_WORLD_SCENE, 18, 1)); // unrelated switches still work
    for (unsigned i = 0; i < SST_WORLD_BITS; i++) {
        bool piece = i == 520 || i == 521 || i == 522 || i == 524 || i == 576 ||
            i == 161 || i == 196 || i == 614 || i == 744 || i == 1511 ||
            (i >= 70 && i <= 75) || i == 102 || i == 103 || i == 104 || i == 106 || (i >= 108 && i <= 115) ||
            i == 2788 || i == 2804 || i == 2807 || i == 32 || i == 718 || i == 1238 || i == 2325 ||
            i == 18 * 128 + 0x55 || // Tentalus heart container (B301 and the Sandship deck)
            i / 128 == 20; // Sky Keep table stays per player
        assert(sst_world_flag_allowed(SST_WORLD_SCENE, i) == !piece);
        if (piece) assert(!sst_world_receive(&w, SST_WORLD_SCENE, i, 1));
    }
    for (unsigned i = 0; i < 41; i++) {
        unsigned flag = (unsigned[]){35,326,360,361,373,382,383,384,386,387,394,395,398,472,473,477,478,481,482,547,548,549,550,551,552,553,554,555,556,557,558,559,560,561,575,635,636,639,663,664,771}[i];
        assert(!sst_world_flag_allowed(SST_WORLD_STORY, flag));
        assert(!sst_world_receive(&w, SST_WORLD_STORY, flag, 1));
    }
    // Thunder Dragon heart piece proof has no reward transaction: sharing it would let a
    // teammate's dragon skip the receiver's own heart piece permanently.
    assert(!sst_world_flag_allowed(SST_WORLD_STORY, 511));
    assert(!sst_world_receive(&w, SST_WORLD_STORY, 511, 1));
    assert(sst_world_flag_allowed(SST_WORLD_STORY, 512)); // Hylian Shield travels by receipt 5378
    // Policy "local" (2026-12-11 later-game audit): per-player allowances, NPC payouts held
    // until a live check, their follow-up states, UI settings and a counter never travel.
    for (unsigned i = 0; i < 10; i++) {
        unsigned id = (unsigned[]){292,293,294,296,399,581,688,840,846,1087}[i];
        assert(!sst_world_flag_allowed(SST_WORLD_STORY, id));
        assert(!sst_world_receive(&w, SST_WORLD_STORY, id, 1));
        assert(!sst_world_learn(&w, SST_WORLD_STORY, id)); // never announced either
    }
    // Class (c) guard: later-game path gates both players need stay shared (Thunderhead,
    // Sandship dowsing/visibility, Fire Sanctuary water basin).
    for (unsigned i = 0; i < 4; i++) {
        unsigned id = (unsigned[]){194,271,272,677}[i];
        assert(sst_world_flag_allowed(SST_WORLD_STORY, id));
    }
    for (unsigned id = 206; id <= 210; id++) {
        assert(sst_chest_trial_reserved(id));
        assert(!sst_world_receive(&w, SST_WORLD_STORY, id, 1));
    }
    assert(!sst_chest_trial_reserved(205) && !sst_chest_trial_reserved(211));
    assert(sst_world_trial_stage("S000") && sst_world_trial_stage("S100") &&
           sst_world_trial_stage("S200") && sst_world_trial_stage("S300"));
    assert(!sst_world_trial_stage("F300") && !sst_world_trial_stage("S301"));
    assert(!sst_world_enemy_profile(0x159)); // Guardians retain their native trial simulation.
    assert(sst_world_receive(&w, SST_WORLD_ITEM, 52, 1)); // other kinds are independent
    sst_world_protect_scene(&w, SST_WORLD_BITS); // bounds check
    assert(sst_world_boolean_definition(127, 0xf0, 128));
    assert(!sst_world_boolean_definition(128, 0, 128));
    assert(!sst_world_boolean_definition(0, 3, 128)); // four-bit counter
    for (unsigned t = 0; t < 26; t++) {
        for (unsigned b = 0; b < 128; b++) assert(!sst_world_flag_allowed(SST_WORLD_DUNGEON, t * 128 + b));
    }
    SstPlayer peer = {.active=true, .id=7, .team="team", .has_pose=true, .pose_time_ms=1000,
        .scene={.stage="F001r"}, .pose={.health=24, .max_health=24, .action=2}};
    assert(sst_world_catchup_allowed(&peer, "team", 1000));
    assert(!sst_world_catchup_allowed(&peer, "other", 1000));
    assert(!sst_world_catchup_allowed(&peer, "team", 999));
    assert(!sst_world_catchup_allowed(&peer, "team", 3001));
    assert(sst_world_catchup_status(&peer, "team", 1000) == SST_CATCHUP_READY);
    assert(sst_world_catchup_status(&peer, "other", 1000) == SST_CATCHUP_OTHER_TEAM);
    assert(sst_world_catchup_status(NULL, "team", 1000) == SST_CATCHUP_UNAVAILABLE);
    assert(sst_world_catchup_status(&peer, "team", 3000) == SST_CATCHUP_READY);
    assert(sst_world_catchup_status(&peer, "team", 3001) == SST_CATCHUP_STALE);
    assert(sst_world_catchup_status(&peer, "team", 999) == SST_CATCHUP_STALE);
    peer.pose.health=0; peer.pose.equip_flags=0xc0;
    assert(sst_world_catchup_status(&peer,"team",1000) == SST_CATCHUP_DEFEATED);
    assert(!strcmp(sst_world_catchup_text(SST_CATCHUP_DEFEATED), "Defeated"));
    assert(sst_world_catchup_status(&peer,"team",3001) == SST_CATCHUP_STALE);
    peer.pose.health=24;
    assert(sst_world_catchup_status(&peer,"team",1000) == SST_CATCHUP_BOSS);
    peer.pose.equip_flags=0x40;
    assert(sst_world_catchup_status(&peer,"team",1000) == SST_CATCHUP_MENU);
    peer.pose.equip_flags=0; peer.pose.max_health=20;
    assert(sst_world_catchup_status(&peer,"team",1000) == SST_CATCHUP_INVALID_HEALTH);
    peer.pose.max_health=24; peer.pose.action=120;
    assert(sst_world_catchup_status(&peer,"team",1000) == SST_CATCHUP_BUSY);
    peer.pose.action=2;
    SstPlayer malformed = peer;
    memset(malformed.scene.stage, 'F', sizeof malformed.scene.stage);
    assert(sst_world_catchup_status(&malformed,"team",1000) == SST_CATCHUP_NO_AREA);
    malformed=peer; malformed.active=false;
    assert(sst_world_catchup_status(&malformed,"team",1000) == SST_CATCHUP_UNAVAILABLE);
    strcpy(malformed.scene.stage,"B100"); malformed.active=true;
    assert(sst_world_catchup_status(&malformed,"team",1000) == SST_CATCHUP_BOSS);
    malformed=peer; strcpy(malformed.scene.stage,"S300");
    assert(sst_world_catchup_status(&malformed,"team",1000) == SST_CATCHUP_TRIAL);
    assert(!sst_world_catchup_allowed(&malformed,"team",1000));
    assert(!sst_world_catchup_request_allowed(&malformed,"team"));
    assert(sst_world_catchup_request_allowed(&peer, "team")); // button can refresh an old area pose
    assert(!sst_world_catchup_request_allowed(&peer, "other"));
    peer.has_pose=false; assert(sst_world_catchup_request_allowed(&peer,"team"));
    assert(!sst_world_catchup_allowed(&peer,"team",1000)); peer.has_pose=true;
    peer.pose.health=0; assert(!sst_world_catchup_allowed(&peer,"team",1000)); peer.pose.health=24;
    peer.pose.equip_flags=0x40; assert(!sst_world_catchup_allowed(&peer,"team",1000));
    peer.pose.equip_flags=0x80; assert(!sst_world_catchup_allowed(&peer,"team",1000)); peer.pose.equip_flags=0;
    peer.pose.action=120; assert(!sst_world_catchup_allowed(&peer,"team",1000)); peer.pose.action=2;
    strcpy(peer.scene.stage,"B100"); assert(!sst_world_catchup_allowed(&peer,"team",1000));
    strcpy(peer.scene.stage,"F403"); assert(!sst_world_catchup_allowed(&peer,"team",1000));
    strcpy(peer.scene.stage,"../bad"); assert(!sst_world_catchup_allowed(&peer,"team",1000));
    strcpy(peer.scene.stage,"D100"); assert(sst_world_catchup_allowed(&peer,"team",1000));
    assert(sst_world_boss_stage("B100")); assert(sst_world_boss_stage("F406"));
    assert(!sst_world_boss_stage("F402"));
    assert(!sst_world_boss_stage("D000"));
    for (unsigned p = 0; p < 0x300; p++) assert(!(sst_world_boss_profile(p) && sst_world_enemy_profile(p)));
    assert(sst_world_boss_profile(0x193)); assert(sst_world_boss_profile(0x14d));
    assert(sst_world_boss_actor(0x168, 7, 7)); // miniboss in the current room
    assert(!sst_world_boss_actor(0x168, 7, 0)); // instantiated in another room
    assert(sst_world_boss_actor(0x168, 0xff, 0)); // global boss actor
    assert(!sst_world_boss_actor(0x16d, 0xff, 0)); // global regular enemy
    assert(!sst_world_enemy_profile(0xc8)); assert(sst_world_enemy_profile(0x16d));

    SstScene scene = {.stage = "D000", .room = 0, .layer = 0};
    uint64_t key = sst_world_enemy_key(0x17e, 42, 0x12345678);
    assert(key != sst_world_enemy_key(0x17e, 43, 0x12345678));
    static SstEnemies a = {0}, b = {0};
    sst_enemies_begin(&a, &scene, 1); sst_enemies_begin(&b, &scene, 2);
    sst_enemies_observe(&a, key, 101, 0x17e, 20, send_event, NULL);
    sst_enemies_observe(&b, key, 202, 0x17e, 20, send_event, NULL);
    assert(count == 0);
    // Two simultaneous local hits must both count.
    sst_enemies_observe(&a, key, 101, 0x17e, 17, send_event, NULL);
    sst_enemies_observe(&b, key, 202, 0x17e, 16, send_event, NULL);
    assert(count == 2 && sent[0].damage == 3 && sent[1].damage == 4);
    sent[0].from = 1; sent[1].from = 2;
    SstEnemyTrack *ta = sst_enemies_receive(&a, &sent[1]);
    SstEnemyTrack *tb = sst_enemies_receive(&b, &sent[0]);
    assert(ta && tb && ta->health == 13 && tb->health == 13);
    assert(!sst_enemies_receive(&b, &sent[0]));
    sst_enemies_observe(&a, key, 101, 0x17e, 13, send_event, NULL);
    assert(count == 2); // applying damage must not send another hit
    SstEnemyEvent e = sent[0]; e.sequence = 20; e.health = 0; e.damage = 0; e.snapshot = true;
    e.scene.room = 1; assert(!sst_enemies_receive(&b, &e));
    e.scene.room = 0; e.scene.layer = 1; assert(!sst_enemies_receive(&b, &e));
    e.scene.layer = 0; e.profile = 0x193; assert(!sst_enemies_receive(&b, &e));
    e.profile = 0x17e; e.key++; assert(!sst_enemies_receive(&b, &e));
    e.key = key; e.sequence++;
    assert(sst_enemies_receive(&b, &e)->health == 0);
    sst_enemies_observe(&b, key, 202, 0x17e, 0, send_event, NULL);
    assert(count == 2);
    sst_enemies_announce(&b, send_event, NULL);
    assert(count == 3 && sent[2].snapshot && sent[2].health == 0);
    sst_enemies_begin(&b, &scene, 2);
    sst_enemies_announce(&b, send_event, NULL); // dead actors still help a late-arriving teammate
    assert(count == 4 && sent[3].health == 0);
    sst_enemies_begin(&b, &scene, 3); // loading the room again permits its ordinary respawns
    sst_enemies_observe(&b, key, 303, 0x17e, 20, send_event, NULL);
    assert(count == 4);
    // A respawn in the same room is also a fresh actor instance.
    sst_enemies_observe(&b, key, 304, 0x17e, 20, send_event, NULL);
    sst_enemies_observe(&b, key, 304, 0x17e, 19, send_event, NULL);
    assert(count == 5 && sent[4].damage == 1);
    sst_world_request(SST_RECOVER_PEER, 12); uint16_t id;
    assert(sst_world_take_request(&id) == SST_RECOVER_PEER && id == 12);
    assert(sst_world_take_request(&id) == SST_RECOVER_NONE);
    // A refresh cannot discard a requested transition, including between guest ticks.
    sst_world_request(SST_RECOVER_RELOAD, 0); sst_world_request(SST_RECOVER_SYNC, 0);
    assert(sst_world_take_request(&id) == SST_RECOVER_RELOAD && id == 0);
    SstRecovery pending = SST_RECOVER_PEER; id = 12;
    assert(!sst_world_merge_request(&pending, &id, SST_RECOVER_SYNC, 0));
    assert(pending == SST_RECOVER_PEER && id == 12);
    assert(!sst_world_merge_request(&pending, &id, SST_RECOVER_PEER, 12));
    assert(sst_world_merge_request(&pending, &id, SST_RECOVER_PEER, 13) && id == 13);
    assert(sst_world_merge_request(&pending, &id, SST_RECOVER_RELOAD, 99) && id == 0);
    assert(!sst_world_merge_request(&pending, &id, SST_RECOVER_PEER, 0));
    assert(!sst_world_merge_request(&pending, &id, SST_RECOVER_NONE, 0));
    sst_world_configure(false, true); bool p, en;
    sst_world_options(&p, &en); assert(!p && en);
    sst_world_status_set(true, 2, 3, "Boss encounter"); assert(sst_world_in_boss());
    sst_world_reset(); assert(!sst_world_in_boss());
    puts("world sync: policy, counters, boss exclusions, concurrent damage, no echo, dedupe, rooms, respawns and recovery PASS");
}
