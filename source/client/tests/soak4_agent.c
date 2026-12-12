// One player of the four-player chaos soak (tests/soak4_test.py): the real network client
// (sst_net, a process singleton, hence one process per player) plus the game-side glue a soak
// needs to judge outcomes: the pickup claim bridge (sst_pickup_bridge.h), on-screen notices
// (multiplayer_tab.mm sampling), progress re-announcement on (re)connect and RESYNC
// (sst_world.c), enemy-motion ownership and carried-object traffic. Commands arrive on stdin,
// one per line; every command answers exactly one line. No game, assets or saves.
//
//   soak4_agent PORT NAME USE_UDP        a player
//   soak4_agent --host [ROOM]            the embedded host (prints its port; "stats" = heap)
// SOAK4_TRACE=1 prints roster, notice and pickup-receipt lines on stderr (soak4_test.py keeps
// them per process with SOAK4_TRACE_DIR).
#include "../src/sst_net.h"
#include "../src/sst_host.h"
#include "../src/sst_notice.h"
#include "../src/sst_pickup.h"
#include "../src/sst_props.h"
#include "../src/sst_chest.h"
#include "../src/sst_world.h"
#include "../src/sst_enemy_motion.h"
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

size_t __sanitizer_get_current_allocated_bytes(void) __attribute__((weak));
static size_t heap_bytes(void) { return __sanitizer_get_current_allocated_bytes ? __sanitizer_get_current_allocated_bytes() : 0; }

static const SstScene areas[] = {
    {"F001r", 1, 1, 5}, {"F001r", 2, 1, 0}, {"D100", 0, 0, 1}, {"F000", 0, 0, 0},
};
enum { AREAS = sizeof areas / sizeof *areas };

// ---------------------------------------------------------------- shared flag/chest universe
// Only values both backends accept and never filter: story flags outside quest/trial receipts,
// item flags outside the transaction-only ones, scene flags outside chest-backed receipts.
enum { FLAG_KINDS = 3, FLAG_SPAN = 4096, FLAG_KEYS = FLAG_KINDS * FLAG_SPAN };
static uint16_t allowed[FLAG_KEYS]; // key = kind * FLAG_SPAN + index
static unsigned allowed_n;
static bool flag_allowed(unsigned kind, unsigned index) {
    if (kind == 0) return index < 1202 && !sst_chest_quest_reserved(index) && !sst_chest_trial_reserved(index);
    if (kind == 1) return index < 510 && index != 180 && index != 199 && index != 490 && index != 508 &&
                          !sst_chest_pouch_expansion((uint16_t)index) &&
                          !sst_chest_pouch_quantity((uint16_t)index) && !sst_chest_wallet((uint16_t)index);
    return index < SST_SCENE_CHESTS && !sst_chest_key_piece(SST_TBOX_CHESTS + index) &&
           !sst_chest_heart_pickup(SST_TBOX_CHESTS + index) && !sst_chest_crystal_pickup(SST_TBOX_CHESTS + index) &&
           !sst_chest_saved_reward(SST_TBOX_CHESTS + index) && index < FLAG_SPAN;
}
// Catalogued TBox rewards only: a known identity has one exact item on every backend, and none
// of them clears a quest flag.
static SstChestReward chest_list[SST_TBOX_CHESTS];
static unsigned chest_list_n;
static void universe(void) {
    for (unsigned k = 0; k < FLAG_KINDS; k++)
        for (unsigned i = 0; i < FLAG_SPAN; i++)
            if (flag_allowed(k, i)) allowed[allowed_n++] = (uint16_t)(k * FLAG_SPAN + i);
    for (unsigned i = 0; i < SST_TBOX_CHESTS; i++) {
        SstChestReward r = {.index = (uint16_t)i, .item = sst_chest_known_item(i)};
        if (r.item && sst_chest_valid(&r) && !sst_chest_quest_flag(i)) chest_list[chest_list_n++] = r;
    }
}

// ---------------------------------------------------------------- player state (frame thread)
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static bool trace; // SOAK4_TRACE: roster, notice and pickup lines on stderr
static atomic_bool alive = true;
static int area;
static bool dead, cutscene, scene_dirty = true;
static uint32_t tick;
static uint8_t view[FLAG_KEYS];  // OR of every value sent or received
static uint8_t sent[FLAG_KEYS];  // OR of values this process sent
static uint16_t chests[SST_TBOX_CHESTS], chests_sent[SST_TBOX_CHESTS];
static unsigned chest_conflicts;
static uint32_t generation;
static uint64_t rng = 88172645463325252ull;
static uint32_t rnd32(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (uint32_t)(rng >> 11); }

// Enemy motion: who streamed to us lately, per sender.
#define MOTION_KEYS 6
typedef struct { uint16_t from; uint64_t at; int area; } MotionSeen;
static MotionSeen motion_rx[64];
static unsigned motion_rx_n, motions_total, motions_sent, motion_foreign_area;
static uint32_t motion_seq;
static int area_of(const SstScene *s) {
    for (int i = 0; i < AREAS; i++) if (sst_world_same_area(s, &areas[i])) return i;
    return -1;
}
static void on_motion(const SstEnemyMotion *m, void *unused) {
    (void)unused;
    motions_total++;
    int a = area_of(&m->scene);
    if (a != area) motion_foreign_area++;
    for (unsigned i = 0; i < motion_rx_n; i++)
        if (motion_rx[i].from == m->from && motion_rx[i].area == a) { motion_rx[i].at = sst_now_ms(); return; }
    if (motion_rx_n < 64) motion_rx[motion_rx_n++] = (MotionSeen){m->from, sst_now_ms(), a};
}
static void on_flag(uint8_t kind, uint16_t index, uint8_t value, uint16_t from, void *unused) {
    (void)from; (void)unused;
    if (kind < FLAG_KINDS && index < FLAG_SPAN) view[kind * FLAG_SPAN + index] |= value;
}
static void on_chest(const SstChestReward *r, void *unused) {
    (void)unused;
    if (r->index >= SST_TBOX_CHESTS) return;
    if (chests[r->index] && chests[r->index] != r->item) chest_conflicts++;
    if (!chests[r->index]) chests[r->index] = r->item;
}
static void on_enemy(const SstEnemyEvent *e, void *unused) { (void)e; (void)unused; }

// ---------------------------------------------------------------- pickups: sst_pickup_bridge.h
#define CLAIMS 256
static SstPickupState pickup_state;
static SstPickupOutgoing claims[CLAIMS];
static uint32_t pickup_generation, pickup_sequence;
static unsigned refusals, abandoned_total, receipts, claims_made, claims_dropped;
static uint64_t safe_since;
// Per area: the order in which receipt epochs arrived (diagnostics for the consumed-set check).
typedef struct { uint32_t epoch; unsigned n, snapshots; uint64_t first_ms; } EpochSeen;
static EpochSeen epochs_seen[AREAS][8];
static unsigned epochs_seen_n[AREAS];
static void note_epoch(const SstPickupCommit *c) {
    int a = -1;
    for (int i = 0; i < AREAS; i++) if (sst_world_same_area(&c->pickup.scene, &areas[i])) a = i;
    if (a < 0) return;
    EpochSeen *e = epochs_seen[a];
    unsigned i;
    for (i = 0; i < epochs_seen_n[a] && e[i].epoch != c->epoch; i++) {}
    if (i == epochs_seen_n[a]) {
        if (i == 8) { memmove(e, e + 1, 7 * sizeof *e); i = 7; } else epochs_seen_n[a]++;
        e[i] = (EpochSeen){.epoch = c->epoch, .first_ms = sst_now_ms()};
    }
    e[i].n++; e[i].snapshots += c->snapshot;
}
static void pickup_gen(void) {
    uint32_t g = sst_net_generation();
    if (pickup_generation == g) return;
    sst_pickup_reset(&pickup_state); memset(claims, 0, sizeof claims); pickup_generation = g;
    memset(epochs_seen_n, 0, sizeof epochs_seen_n);
}
static void on_pickup(const SstPickupCommit *c, void *unused) {
    (void)unused;
    pickup_gen();
    note_epoch(c);
    if (sst_world_same_area(&pickup_state.scene, &c->pickup.scene)) sst_pickup_begin(&pickup_state, &c->pickup.scene, c->epoch);
    uint32_t was = pickup_state.epoch;
    SstPickupDecision d = sst_pickup_accept(&pickup_state, c, sst_now_ms());
    if (trace) fprintf(stderr, "TRACE %llu pickup a%d e%u->%u id%u from%u snap%d dec%d\n", (unsigned long long)sst_now_ms(),
                       area_of(&c->pickup.scene), was, pickup_state.epoch, c->pickup.placed_id, c->from, c->snapshot, d);
    if (d == SST_PICKUP_NEW) sst_pickup_applied(&pickup_state, c);
    if (d != SST_PICKUP_INVALID && d != SST_PICKUP_FULL)
        sst_pickup_outgoing_receipt(claims, CLAIMS, sst_net_my_id(), pickup_generation, c);
    receipts++;
}
static void on_refusal(const SstPickup *p, void *unused) {
    (void)unused;
    pickup_gen();
    SstPickupOutgoing *claim = sst_pickup_outgoing_refused(claims, CLAIMS, sst_net_my_id(), pickup_generation, p);
    if (claim) sst_pickup_forget_local(&pickup_state, sst_net_my_id(), &claim->request);
    refusals++;
}
static void pickup_claim(uint16_t placed) {
    if (sst_net_status(NULL, 0) != SST_ONLINE || dead || cutscene) return;
    pickup_gen();
    int slot = -1;
    for (int i = 0; i < CLAIMS && slot < 0; i++) if (!claims[i].queued) slot = i;
    if (slot < 0) { claims_dropped++; return; }
    SstPickup p = {.scene = areas[area], .placed_id = placed, .params = (255u << 10) | 2, .item = 2,
                   .sequence = ++pickup_sequence};
    uint32_t epoch = sst_world_same_area(&pickup_state.scene, &p.scene) ? pickup_state.epoch : 0;
    sst_pickup_begin(&pickup_state, &p.scene, epoch);
    if (!sst_pickup_local(&pickup_state, sst_net_my_id(), &p, sst_now_ms())) return;
    claims[slot] = (SstPickupOutgoing){.request = p, .generation = pickup_generation, .queued = true};
    claims_made++;
}
static void pickup_tick(uint64_t now) {
    pickup_gen();
    uint32_t before_epoch = pickup_state.epoch;
    bool online = sst_net_status(NULL, 0) == SST_ONLINE;
    if (!online) { sst_pickup_reset(&pickup_state); memset(claims, 0, sizeof claims); safe_since = 0; }
    uint32_t epoch = sst_world_same_area(&pickup_state.scene, &areas[area]) ? pickup_state.epoch : 0;
    sst_pickup_begin(&pickup_state, &areas[area], epoch);
    if (trace && before_epoch != pickup_state.epoch)
        fprintf(stderr, "TRACE %llu tick a%d e%u->%u\n", (unsigned long long)now, area, before_epoch, pickup_state.epoch);
    sst_net_poll_pickups(online ? on_pickup : NULL, NULL);
    sst_net_poll_pickup_refusals(online ? on_refusal : NULL, NULL);
    bool allowed = online && !dead && !cutscene;
    if (!allowed) { safe_since = 0; return; }
    if (!safe_since) safe_since = now;
    unsigned abandoned = 0;
    int first = sst_pickup_outgoing_next(claims, CLAIMS, &areas[area], pickup_generation, now, &abandoned);
    for (unsigned i = 0; abandoned && i < CLAIMS; i++) {
        SstPickupOutgoing *o = &claims[i];
        if (!o->queued && o->attempts >= SST_PICKUP_CLAIM_ATTEMPTS && o->generation == pickup_generation &&
            sst_pickup_forget_local(&pickup_state, sst_net_my_id(), &o->request)) o->attempts = 0;
    }
    abandoned_total += abandoned;
    if (first >= 0 && now - safe_since >= 150 && sst_net_send_pickup(&claims[first].request))
        sst_pickup_outgoing_sent(&claims[first], now);
}
// Claims still queued, and the oldest one's age.
static unsigned claims_queued(uint64_t now, uint64_t *oldest) {
    unsigned n = 0; *oldest = 0;
    for (int i = 0; i < CLAIMS; i++)
        if (claims[i].queued) {
            n++;
            uint64_t age = claims[i].sent_ms && now > claims[i].sent_ms ? now - claims[i].sent_ms : 0;
            if (age > *oldest) *oldest = age;
        }
    return n;
}

// ---------------------------------------------------------------- carried objects
static SstPropLocal prop_local;
static SstPropState prop_view;
static int carrying = -1; // placed id held, or -1
static uint32_t prop_seq;
static unsigned revokes, prop_events_rx, props_rx;
static SstProp prop_make(int placed, SstPropPhase phase) {
    float x = 10.0f * (float)area, y = 5.0f;
    SstProp p = {.scene = areas[area],
                 .key = {.placed_id = (uint16_t)placed, .profile = SST_PROP_PROFILE, .params = 0xfffffff0,
                         .room = areas[area].room, .layer = areas[area].layer},
                 .sequence = ++prop_seq, .pose_tick = tick, .phase = phase, .origin = {x, y, 0}, .pos = {x, y + 60, 0},
                 .matrix = {1, 0, 0, x, 0, 1, 0, y + 60, 0, 0, 1, 0}};
    if (phase == SST_PROP_THROW) { p.velocity[0] = 100; p.velocity[1] = 50; }
    return p;
}
static void prop_send(SstPropPhase phase) {
    if (carrying < 0) return;
    SstProp p = prop_make(carrying, phase);
    if (!sst_prop_local_outgoing(&prop_local, &p)) { if (phase != SST_PROP_CARRY) carrying = -1; return; }
    if (phase == SST_PROP_CARRY || phase == SST_PROP_PLACE) sst_net_send_prop(&p);
    else sst_net_send_prop_event(&p);
    if (phase != SST_PROP_CARRY) carrying = -1;
}
static void on_prop(const SstProp *p, void *unused) {
    (void)unused; props_rx++;
    sst_props_update(&prop_view, p->from, p->presence_generation, p, sst_now_ms());
}
static void on_prop_event(const SstProp *p, void *unused) {
    (void)unused; prop_events_rx++;
    if (p->phase == SST_PROP_REVOKE) {
        if (sst_prop_local_revoke(&prop_local, p, sst_net_my_id())) { revokes++; carrying = -1; }
    } else if (!p->from) sst_props_snapshot(&prop_view, p, sst_now_ms());
    else sst_props_update(&prop_view, p->from, p->presence_generation, p, sst_now_ms());
}

// ---------------------------------------------------------------- notices (multiplayer_tab.mm)
static SstNoticeState notices;
static uint64_t notice_clock;
static struct { char name[SST_STR]; uint16_t id; uint64_t at; } joined_log[256];
static unsigned joined_n, left_n, reconnected_n;
static void notice_sample(void) {
    uint64_t now = sst_now_ms();
    notice_clock = now > notice_clock ? now : notice_clock + 1;
    SstNoticeSample in = {0};
    SstNetDiag diag = sst_net_diag();
    in.status = diag.status; in.failure = diag.failure;
    snprintf(in.why, sizeof in.why, "%s", diag.last_error);
    in.generation = sst_net_generation();
    in.roster_valid = true;
    if (in.status == SST_ONLINE) {
        SstPlayer ps[SST_MAX_PLAYERS];
        int n = sst_net_players(ps, SST_MAX_PLAYERS);
        for (int i = 0; i < n; i++) {
            in.peers[in.peer_count].id = ps[i].id;
            snprintf(in.peers[in.peer_count].name, sizeof in.peers[0].name, "%s", ps[i].name);
            in.peer_count++;
        }
        in.roster_valid = sst_net_generation() == in.generation;
    }
    in.in_game = in.drawable = true;
    in.udp_state = diag.udp_state;
    if (trace) {
        static char last[512];
        char now_roster[512]; int k = snprintf(now_roster, sizeof now_roster, "st%d gen%u valid%d:", in.status, in.generation, in.roster_valid);
        for (int i = 0; i < in.peer_count && k < 480; i++) k += snprintf(now_roster + k, sizeof now_roster - (size_t)k, " %u", in.peers[i].id);
        if (strcmp(now_roster, last)) { fprintf(stderr, "TRACE %llu roster %s\n", (unsigned long long)now, now_roster); snprintf(last, sizeof last, "%s", now_roster); }
    }
    sst_notice_observe(&notices, &in, notice_clock);
    for (int i = 0; i < notices.count; i++) {
        const SstNotice *n = &notices.notices[i];
        if (n->born_ms != notice_clock) continue;
        if (trace) fprintf(stderr, "TRACE %llu notice %d %s\n", (unsigned long long)now, n->kind, n->text);
        if (n->kind == SST_NOTICE_PEER_JOINED && joined_n < 256) {
            joined_log[joined_n].id = n->peer; joined_log[joined_n].at = now;
            // The text names the peer; keep the roster name for the report.
            joined_log[joined_n].name[0] = 0;
            for (int k = 0; k < in.peer_count; k++)
                if (in.peers[k].id == n->peer) snprintf(joined_log[joined_n].name, SST_STR, "%s", in.peers[k].name);
            joined_n++;
        }
        if (n->kind == SST_NOTICE_PEER_LEFT) left_n++;
        if (n->kind == SST_NOTICE_RECONNECTED) reconnected_n++;
    }
}

// ---------------------------------------------------------------- re-announcement (sst_world.c)
static void announce(void) {
    for (unsigned k = 0; k < FLAG_KEYS; k++)
        if (view[k]) sst_net_send_flag((uint8_t)(k / FLAG_SPAN), (uint16_t)(k % FLAG_SPAN), view[k]);
    for (unsigned i = 0; i < SST_TBOX_CHESTS; i++)
        if (chests[i]) { SstChestReward r = {.index = (uint16_t)i, .item = chests[i]}; sst_net_send_chest(&r); }
}
static uint64_t announce_at;

static void frame(void) {
    uint64_t now = sst_now_ms();
    uint32_t g = sst_net_generation();
    bool online = sst_net_status(NULL, 0) == SST_ONLINE;
    if (g != generation) {
        generation = g; announce_at = now + 250;
        sst_prop_local_reset(&prop_local); sst_props_reset(&prop_view); carrying = -1;
        sst_props_begin(&prop_view, &areas[area], ++prop_seq); // a reset view accepts nothing until begun
    }
    if (sst_net_take_world_request()) announce_at = now;
    if (announce_at && now >= announce_at && online) { announce_at = 0; announce(); }
    if (scene_dirty) {
        SstProp drops[SST_PROP_LOCAL];
        size_t n = sst_prop_local_leave(&prop_local, &areas[area], drops, SST_PROP_LOCAL);
        for (size_t i = 0; i < n; i++) sst_net_send_prop_event(&drops[i]);
        carrying = -1;
        sst_net_send_scene(&areas[area]);
        sst_props_begin(&prop_view, &areas[area], ++prop_seq);
        scene_dirty = false;
    }
    SstPose p = {.tick = ++tick, .pos = {100.0f * (float)area, 1.5f, -2700}, .health = dead ? 0 : 24, .max_health = 24,
                 .equip_flags = (uint8_t)(SST_MOTION_CAPABLE | (cutscene ? 0x40 : 0))};
    sst_net_send_pose(&p);
    bool eligible = !dead && !cutscene;
    if (online && sst_net_my_id() && sst_net_motion_owner(&areas[area], eligible) == sst_net_my_id() && tick % 3 == 0) {
        for (unsigned k = 0; k < MOTION_KEYS; k++) {
            SstEnemyMotion m = {.scene = areas[area], .key = sst_world_enemy_key(0x16d, (uint16_t)(3 + k), 123),
                                .profile = 0x16d, .sequence = ++motion_seq, .pos = {777, 250, -1300}, .velocity = {2, 0, 0}};
            sst_net_send_motion(&m);
        }
        motions_sent++;
    }
    if (carrying >= 0 && tick % 2 == 0) prop_send(SST_PROP_CARRY);
    sst_net_poll_motion(on_motion, NULL);
    sst_net_poll_flags(on_flag, NULL);
    sst_net_poll_chests(on_chest, NULL);
    sst_net_poll_enemies(on_enemy, NULL);
    sst_net_poll_props(on_prop, NULL);
    sst_net_poll_prop_events(on_prop_event, NULL);
    pickup_tick(now);
    notice_sample();
}

// ---------------------------------------------------------------- commands
typedef struct { char line[256]; } Command;
static Command pending[64];
static unsigned pending_head, pending_tail;
static pthread_cond_t pending_cv = PTHREAD_COND_INITIALIZER;
static void reply(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    putchar('\n'); fflush(stdout);
}
static void hex_flags(const uint8_t *src) {
    // Sparse dump: "key:value" for nonzero entries, comma separated, hex.
    bool first = true;
    for (unsigned k = 0; k < FLAG_KEYS; k++)
        if (src[k]) { printf("%s%x:%x", first ? "" : ",", k, src[k]); first = false; }
}
static void hex_chests(const uint16_t *src) {
    bool first = true;
    for (unsigned i = 0; i < SST_TBOX_CHESTS; i++)
        if (src[i]) { printf("%s%x:%x", first ? "" : ",", i, src[i]); first = false; }
}
static void stats(bool full) {
    uint64_t now = sst_now_ms(), oldest;
    SstNetDiag d = sst_net_diag();
    SstConnectionStats s = sst_net_stats();
    SstPlayer ps[SST_MAX_PLAYERS];
    int n = sst_net_players(ps, SST_MAX_PLAYERS);
    unsigned queued = claims_queued(now, &oldest);
    printf("{\"online\":%d,\"status\":%d,\"id\":%u,\"gen\":%u,\"handshakes\":%u,\"session_full\":%d,\"area\":%d,"
           "\"dead\":%d,\"cutscene\":%d,\"queued\":%llu,\"heap\":%zu,\"udp\":%d,\"owner\":%u,\"motions\":%u,"
           "\"motions_sent\":%u,\"motion_foreign\":%u,\"claims_queued\":%u,\"claim_oldest\":%llu,\"claims\":%u,"
           "\"claims_dropped\":%u,\"refusals\":%u,\"abandoned\":%u,\"receipts\":%u,\"revokes\":%u,\"joined_n\":%u,"
           "\"left_n\":%u,\"reconnected_n\":%u,\"chest_conflicts\":%u,\"why\":\"",
           s.online, d.status, sst_net_my_id(), sst_net_generation(), d.handshakes, d.session_full, area, dead, cutscene,
           (unsigned long long)s.queued_bytes, heap_bytes(), s.udp_active,
           sst_net_motion_owner(&areas[area], !dead && !cutscene), motions_total, motions_sent, motion_foreign_area,
           queued, (unsigned long long)oldest, claims_made, claims_dropped, refusals, abandoned_total, receipts, revokes,
           joined_n, left_n, reconnected_n, chest_conflicts);
    for (const char *c = d.last_error; *c; c++) if (*c != '"' && *c != '\\' && (unsigned char)*c >= 32) putchar(*c);
    printf("\",\"players\":[");
    for (int i = 0; i < n; i++)
        printf("%s[%u,%d,%d,\"%s\",%lld]", i ? "," : "", ps[i].id, area_of(&ps[i].scene), ps[i].has_pose, ps[i].name,
               ps[i].has_pose && now >= ps[i].pose_time_ms ? (long long)(now - ps[i].pose_time_ms) : -1LL);
    printf("],\"motion_from\":[");
    bool first = true;
    for (unsigned i = 0; i < motion_rx_n; i++)
        if (now - motion_rx[i].at <= 600) { printf("%s[%u,%d]", first ? "" : ",", motion_rx[i].from, motion_rx[i].area); first = false; }
    // The observer's carried-object view (what the native bridge would draw): placed id, phase and
    // sender of every target sst_props_get_any still reports (CARRY/THROW only while fresh).
    printf("],\"props\":[");
    first = true;
    for (unsigned i = 0; i < SST_PROPS; i++) {
        SstProp t;
        if (prop_view.props[i].used && prop_view.props[i].has_target &&
            sst_props_get_any(&prop_view, &prop_view.props[i].target.key, now, &t)) {
            printf("%s[%u,%d,%u]", first ? "" : ",", t.key.placed_id, (int)t.phase, t.from); first = false;
        }
    }
    printf("],\"joined\":[");
    for (unsigned i = 0; i < joined_n; i++) printf("%s[%u,\"%s\",%llu]", i ? "," : "", joined_log[i].id, joined_log[i].name,
                                                    (unsigned long long)joined_log[i].at);
    printf("]");
    if (full) {
        // Applied pickup receipts of the current area incarnation (the "consumed" set a native
        // area would remove), as placed IDs.
        printf(",\"epoch\":%u,\"consumed\":[", pickup_state.epoch);
        first = true;
        for (unsigned i = 0; i < SST_PICKUP_RECORDS; i++) {
            const SstPickupClientRecord *r = &pickup_state.records[i];
            if (r->used && r->has_commit && r->applied && pickup_state.epoch && r->commit.epoch == pickup_state.epoch &&
                sst_world_same_area(&r->commit.pickup.scene, &areas[area])) {
                printf("%s%u", first ? "" : ",", r->commit.pickup.placed_id); first = false;
            }
        }
        printf("],\"epochs\":[");
        for (unsigned i = 0; i < epochs_seen_n[area]; i++) {
            const EpochSeen *e = &epochs_seen[area][i];
            printf("%s[%u,%u,%u,%llu]", i ? "," : "", e->epoch, e->n, e->snapshots, (unsigned long long)(now - e->first_ms));
        }
        printf("],\"flags\":\""); hex_flags(view);
        printf("\",\"flags_sent\":\""); hex_flags(sent);
        printf("\",\"chests\":\""); hex_chests(chests);
        printf("\",\"chests_sent\":\""); hex_chests(chests_sent);
        printf("\"");
    }
    printf("}\n"); fflush(stdout);
}
static void command(char *line) {
    char *nl = strchr(line, '\n'); if (nl) *nl = 0;
    unsigned a = 0, b = 0;
    if (trace) fprintf(stderr, "TRACE %llu cmd %s\n", (unsigned long long)sst_now_ms(), line);
    if (sscanf(line, "area %u", &a) == 1) {
        if (a < AREAS && (int)a != area) { area = (int)a; scene_dirty = true; }
        else if (a < AREAS) scene_dirty = true; // same-area reload
        reply("ok");
    } else if (sscanf(line, "dead %u", &a) == 1) {
        if (a && !dead && carrying >= 0) {
            SstProp drops[SST_PROP_LOCAL];
            size_t n = sst_prop_local_release(&prop_local, drops, SST_PROP_LOCAL);
            for (size_t i = 0; i < n; i++) sst_net_send_prop_event(&drops[i]);
            carrying = -1;
        }
        dead = a; reply("ok");
    } else if (sscanf(line, "cutscene %u", &a) == 1) { cutscene = a; reply("ok"); }
    else if (sscanf(line, "flags %u %u", &a, &b) == 2) {
        uint64_t saved = rng; rng = 0x9e3779b97f4a7c15ull * (b + 1) | 1;
        for (unsigned i = 0; i < a; i++) {
            unsigned k = allowed[rnd32() % allowed_n];
            uint8_t v = (uint8_t)(1u << (rnd32() % 8));
            view[k] |= v; sent[k] |= v;
            sst_net_send_flag((uint8_t)(k / FLAG_SPAN), (uint16_t)(k % FLAG_SPAN), v);
        }
        rng = saved; reply("ok");
    } else if (sscanf(line, "chest %u", &a) == 1) {
        SstChestReward r = chest_list[a % chest_list_n];
        if (!chests[r.index]) chests[r.index] = r.item;
        chests_sent[r.index] = r.item;
        sst_net_send_chest(&r); reply("ok");
    } else if (sscanf(line, "pickup %u %u", &a, &b) == 2) {
        for (unsigned i = 0; i < b; i++) pickup_claim((uint16_t)((a + i) % 0xffff));
        reply("ok");
    } else if (sscanf(line, "carry %u", &a) == 1) {
        if (!dead && !cutscene) { carrying = (int)a; prop_send(SST_PROP_CARRY); }
        reply("ok");
    } else if (!strcmp(line, "throw")) { prop_send(SST_PROP_THROW); reply("ok"); }
    else if (!strcmp(line, "drop")) { prop_send(SST_PROP_DROP); reply("ok"); }
    else if (!strcmp(line, "place")) { prop_send(SST_PROP_PLACE); reply("ok"); }
    else if (!strcmp(line, "break")) { prop_send(SST_PROP_BREAK); reply("ok"); }
    else if (sscanf(line, "world %u", &a) == 1) { for (unsigned i = 0; i < a; i++) sst_net_request_world(); reply("ok"); }
    else if (!strcmp(line, "stats")) stats(false);
    else if (!strcmp(line, "dump")) stats(true);
    else reply("{\"error\":\"unknown command\"}");
}
static void *frames(void *unused) {
    (void)unused;
    while (atomic_load(&alive)) {
        pthread_mutex_lock(&mu);
        while (pending_head != pending_tail) { command(pending[pending_head % 64].line); pending_head++; }
        frame();
        pthread_cond_broadcast(&pending_cv);
        pthread_mutex_unlock(&mu);
        usleep(33333);
    }
    return NULL;
}

static int host_main(const char *room) {
    char why[160];
    if (!sst_host_start(0, room, why, sizeof why)) { fprintf(stderr, "%s\n", why); return 1; }
    printf("%u\n", sst_host_port()); fflush(stdout);
    char line[64];
    while (fgets(line, sizeof line, stdin))
        if (!strncmp(line, "stats", 5)) { printf("{\"heap\":%zu}\n", heap_bytes()); fflush(stdout); }
    sst_host_stop();
    return 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOFBF, 1 << 16);
    if (argc >= 2 && !strcmp(argv[1], "--host")) return host_main(argc >= 3 ? argv[2] : "coop");
    if (argc != 4) { fprintf(stderr, "usage: soak4_agent PORT NAME USE_UDP | --host [ROOM]\n"); return 2; }
    universe();
    trace = getenv("SOAK4_TRACE") != NULL;
    rng ^= (uint64_t)getpid() * 0x2545f4914f6cdd1dull;
    sst_pickup_reset(&pickup_state); sst_prop_local_reset(&prop_local); sst_props_reset(&prop_view);
    sst_notice_init(&notices);
    SstConfig c = {.host = "127.0.0.1", .port = (uint16_t)atoi(argv[1]), .room = "coop", .team = "team",
                   .auto_reconnect = true, .use_udp = atoi(argv[3]) != 0};
    snprintf(c.name, sizeof c.name, "%s", argv[2]);
    sst_net_start(&c);
    pthread_t worker;
    if (pthread_create(&worker, NULL, frames, NULL)) return 2;
    reply("ready");
    char line[256];
    while (fgets(line, sizeof line, stdin)) {
        if (!strncmp(line, "quit", 4)) break;
        pthread_mutex_lock(&mu);
        while (pending_tail - pending_head >= 64) pthread_cond_wait(&pending_cv, &mu);
        snprintf(pending[pending_tail % 64].line, sizeof pending[0].line, "%s", line);
        pending_tail++;
        pthread_mutex_unlock(&mu);
    }
    atomic_store(&alive, false);
    pthread_join(worker, NULL);
    sst_net_stop();
    reply("bye");
    return 0;
}
