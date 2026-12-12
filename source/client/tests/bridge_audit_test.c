// SPDX-License-Identifier: MIT
// CPU replicas of two engine world-bridge findings (engine runtime/hle/sst_world.c), old and fixed
// logic side by side, so this test passes before and after the engine patch:
//
// 1. Session switch. sst_world_game_tick's `announce` branch (new transport generation) resets only
//    enemy/motion state. SstWorld.known/pending and SstChests.item/claimed survive a Leave + Join of a
//    DIFFERENT host/room/team, so sst_world_announce / sst_chest_announce replay the previous team's
//    received progress to the new team and its pending grants are still applied locally.
//    old_session_edge = current engine; new_session_edge = proposed fix (reset when the session key
//    changes, keep everything on a reconnect to the same session).
//
// 2. Stale enemy actor. actors[] is sampled by find_actors() before chest_rewards()/logical_flags()
//    run native setters in the same tick; remote_enemy() then writes health (+0x42e), the deleted mark
//    (+0x12c) and the EnemyMgr defeat FlagSpace after checking only actor+0x13. It also writes the
//    FlagSpace without its word count (the read path checks 4096) and even when copy-on-write was not
//    callable. old_remote_write = current engine; new_remote_write = proposed fix.
//
// Guest memory is a byte arena with the engine's r8/r16/r32/w16/w32/ptr helpers over it.
#include "../src/sst_world.h"
#include "../src/sst_chest.h"
#include <stdio.h>
#include <string.h>

static unsigned failures, checks;
#define CHECK(x) do { checks++; if (!(x)) { failures++; fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

// ---------------------------------------------------------------- 1. session switch
typedef struct {
    SstWorld world;
    SstChests chests;
    SstSceneCatchup catchup;
    bool backed_up;
    char session_key[64];
} Client;
static Client client;

// Current engine: the announce branch leaves world/chests untouched.
static void old_session_edge(Client *c, const char *key) { (void)c; (void)key; }
// Proposed engine: reset team-received caches when the configured session changes.
static void new_session_edge(Client *c, const char *key) {
    if (c->session_key[0] && strcmp(key, c->session_key)) {
        memset(c->world.known, 0, sizeof c->world.known);
        memset(c->world.pending, 0, sizeof c->world.pending);
        memset(c->chests.item, 0, sizeof c->chests.item);
        memset(c->chests.claimed, 0, sizeof c->chests.claimed);
        sst_scene_catchup_reset(&c->catchup);
        c->backed_up = false;
    }
    snprintf(c->session_key, sizeof c->session_key, "%s", key);
}
// sst_world_announce / sst_chest_announce, counting what would go on the wire.
static unsigned announced_flags(const SstWorld *w, unsigned kind, unsigned bit) {
    unsigned n = 0;
    for (unsigned k = 0; k < SST_WORLD_KINDS; k++)
        for (unsigned b = 0; b < SST_WORLD_BITS; b++)
            if ((w->known[k][b / 8] & (1u << (b % 8))) && k == kind && b == bit) n++;
    return n;
}
static unsigned chest_sent;
static uint16_t chest_sent_item;
static void capture_chest(const SstChestReward *r, void *u) {
    unsigned index = *(const unsigned *)u;
    if (r->index == index) { chest_sent++; chest_sent_item = r->item; }
}
static unsigned first_story_bit(void) {
    for (unsigned b = 0; b < 1202; b++) if (sst_world_flag_allowed(SST_WORLD_STORY, b)) return b;
    return 0;
}
static unsigned first_known_chest(void) {
    for (unsigned i = 0; i < SST_CHESTS; i++) if (sst_chest_known_item(i)) return i;
    return SST_CHESTS;
}
static void session_scenario(bool fixed, bool same_session) {
    void (*edge)(Client *, const char *) = fixed ? new_session_edge : old_session_edge;
    memset(&client, 0, sizeof client);
    unsigned story = first_story_bit(), chest = first_known_chest();
    CHECK(sst_world_flag_allowed(SST_WORLD_STORY, story));
    CHECK(chest < SST_CHESTS);
    edge(&client, "relay:7623/ROOMAA/");
    // Team A sends a story flag and a catalogued chest claim; the player is in a menu/boss, so the
    // grant is still pending when they leave.
    CHECK(sst_world_receive(&client.world, SST_WORLD_STORY, story, 1));
    SstChestReward claim = {.index = chest, .item = sst_chest_known_item(chest)};
    CHECK(sst_chest_receive(&client.chests, &claim));
    client.backed_up = true; // first write of session A took the pre-sync backup
    // Leave, then Join: a new handshake bumps the generation (announce = true).
    edge(&client, same_session ? "relay:7623/ROOMAA/" : "relay:7623/ROOMBB/");
    chest_sent = 0;
    sst_chest_announce(&client.chests, capture_chest, &chest);
    bool leaked = announced_flags(&client.world, SST_WORLD_STORY, story) || chest_sent;
    bool pending = sst_world_pending(&client.world, SST_WORLD_STORY, story) || client.chests.item[chest];
    if (same_session) {
        // Reconnect to the same room: both versions keep the cache (host replays it anyway).
        CHECK(leaked && pending && client.backed_up);
    } else if (!fixed) {
        // BUG: team A's progress is announced to team B and still granted locally, with no new backup.
        CHECK(leaked && pending && client.backed_up);
        CHECK(chest_sent == 1 && chest_sent_item == claim.item);
    } else {
        CHECK(!leaked && !pending && !client.backed_up);
    }
}

// ---------------------------------------------------------------- 2. stale enemy actor
#define BASE 0x7100000000ull
static uint8_t mem[0x40000];
static bool ptr(uint64_t a, size_t n) { return a >= BASE && a < BASE + sizeof mem && n <= BASE + sizeof mem - a; }
static uint8_t *at(uint64_t a) { return &mem[a - BASE]; }
static uint8_t r8(uint64_t a) { return *at(a); }
static uint16_t r16(uint64_t a) { uint16_t v; memcpy(&v, at(a), 2); return v; }
static uint32_t r32(uint64_t a) { uint32_t v; memcpy(&v, at(a), 4); return v; }
static uint64_t r64(uint64_t a) { uint64_t v; memcpy(&v, at(a), 8); return v; }
static void w8(uint64_t a, uint8_t v) { *at(a) = v; }
static void w16(uint64_t a, uint16_t v) { memcpy(at(a), &v, 2); }
static void w32(uint64_t a, uint32_t v) { memcpy(at(a), &v, 4); }
static void w64(uint64_t a, uint64_t v) { memcpy(at(a), &v, 8); }
#define COW_FN 0x7000123450ull
static bool code(uint64_t a) { return a == COW_FN; }
static unsigned cow_calls;

typedef struct { uint64_t address, key; uint32_t instance; uint16_t profile; } Actor;
enum { ENEMY = 0x15f, ITEM = 0x281 };
static const uint64_t ACTOR = BASE + 0x1000, MGR = BASE + 0x8000, RAW = BASE + 0x9000;

static void make_enemy(uint64_t a, uint16_t profile, uint32_t instance, uint16_t id, uint32_t params, uint8_t room, uint16_t hp) {
    memset(at(a), 0, 0x430);
    w32(a + 8, instance); w32(a + 0xc, params); w16(a + 0x10, profile); w8(a + 0x12, 1);
    w16(a + 0x136, id); w8(a + 0x17c, room); w16(a + 0x42e, hp);
}
// EnemyMgr: FlagSpace at +0x10 {vtable, raw +0x18, words +0x20}.
static void make_mgr(uint16_t words, bool cow) {
    memset(at(MGR), 0, 0x30);
    w64(MGR + 0x10, MGR + 0x100); w64(MGR + 0x100, cow ? COW_FN : 0);
    w64(MGR + 0x18, RAW); w16(MGR + 0x20, words);
}
static void cow(void) { cow_calls++; }

// Current remote_enemy body for one matched track (health already reconciled into t_health).
static void old_remote_write(const Actor *a, uint64_t t_key, uint32_t t_instance, uint16_t t_health) {
    if (a->key != t_key || a->instance != t_instance || r8(a->address + 0x13)) return;
    w16(a->address + 0x42e, t_health);
    if (!t_health) {
        w32(a->address + 0x12c, r32(a->address + 0x12c) | 0xff000000);
        uint64_t m = MGR; unsigned id = r16(a->address + 0x136);
        if (ptr(m, 0x28)) {
            uint64_t vt = r64(m + 0x10), fn = ptr(vt, 8) ? r64(vt) : 0;
            if (code(fn)) cow();
            uint64_t raw = r64(m + 0x18);
            if (ptr(raw, 8192)) {
                w16(raw + (id / 16) * 2, r16(raw + (id / 16) * 2) | (1u << (id % 16)));
                w8(m + 8, 1);
            }
        }
    }
}
// Proposed (engine diff): enemy_actor_same() identity, !+0x13 on the write path only, 4096-word
// defeat table written only after its copy-on-write ran.
static bool enemy_actor_same(const Actor *a, uint8_t room) {
    return ptr(a->address, 0x430) && r16(a->address + 0x10) == a->profile &&
        r8(a->address + 0x12) == 1 && r32(a->address + 8) == a->instance &&
        (r8(a->address + 0x17c) == room || r8(a->address + 0x17c) == 0xff) &&
        sst_world_enemy_key(a->profile, r16(a->address + 0x136), r32(a->address + 0xc)) == a->key;
}
static void new_remote_write(const Actor *a, uint8_t room, uint64_t t_key, uint32_t t_instance, uint16_t t_health) {
    if (a->key != t_key || a->instance != t_instance ||
        !enemy_actor_same(a, room) || r8(a->address + 0x13)) return;
    w16(a->address + 0x42e, t_health);
    if (!t_health) {
        w32(a->address + 0x12c, r32(a->address + 0x12c) | 0xff000000);
        uint64_t m = MGR; unsigned id = r16(a->address + 0x136);
        if (ptr(m, 0x28) && r16(m + 0x20) == 4096) {
            uint64_t vt = r64(m + 0x10), fn = ptr(vt, 8) ? r64(vt) : 0, raw = 0;
            if (code(fn)) { cow(); raw = r64(m + 0x18); }
            if (raw && ptr(raw, 8192)) {
                w16(raw + (id / 16) * 2, r16(raw + (id / 16) * 2) | (1u << (id % 16)));
                w8(m + 8, 1);
            }
        }
    }
}
static void enemy_scenarios(void) {
    const uint8_t room = 2; const uint16_t id = 7; const uint32_t params = 0x1234;
    Actor snap = {ACTOR, sst_world_enemy_key(ENEMY, id, params), 100, ENEMY};
    for (unsigned fixed = 0; fixed < 2; fixed++) {
        // a) Same live actor: both write (no regression).
        memset(mem, 0, sizeof mem); make_mgr(4096, true);
        make_enemy(ACTOR, ENEMY, 100, id, params, room, 10);
        if (fixed) new_remote_write(&snap, room, snap.key, 100, 4); else old_remote_write(&snap, snap.key, 100, 4);
        CHECK(r16(ACTOR + 0x42e) == 4);

        // b) The snapshot's address now holds another object (freed and reused by a native call
        //    earlier in the tick): old writes into it, fixed refuses.
        memset(mem, 0, sizeof mem); make_mgr(4096, true);
        make_enemy(ACTOR, ITEM, 205, 0xffff, 0x99, room, 0xbeef);
        w32(ACTOR + 0x12c, 0x00001111);
        if (fixed) new_remote_write(&snap, room, snap.key, 100, 0); else old_remote_write(&snap, snap.key, 100, 0);
        if (fixed) CHECK(r16(ACTOR + 0x42e) == 0xbeef && r32(ACTOR + 0x12c) == 0x00001111);
        else CHECK(r16(ACTOR + 0x42e) == 0 && r32(ACTOR + 0x12c) == 0xff001111); // BUG: foreign object corrupted

        // c) Same placed enemy respawned with a new instance at the same address.
        memset(mem, 0, sizeof mem); make_mgr(4096, true);
        make_enemy(ACTOR, ENEMY, 101, id, params, room, 10);
        if (fixed) new_remote_write(&snap, room, snap.key, 100, 0); else old_remote_write(&snap, snap.key, 100, 0);
        CHECK(r16(ACTOR + 0x42e) == (fixed ? 10 : 0));

        // d) EnemyMgr FlagSpace that is not the 4096-word defeat table: id 2000 lies past its 64 words.
        memset(mem, 0, sizeof mem); make_mgr(64, true);
        Actor far = {ACTOR, sst_world_enemy_key(ENEMY, 2000, params), 100, ENEMY};
        make_enemy(ACTOR, ENEMY, 100, 2000, params, room, 10);
        uint64_t past = RAW + (2000 / 16) * 2;
        w16(past, 0x5a5a); // unrelated guest data after a 128-byte table
        if (fixed) new_remote_write(&far, room, far.key, 100, 0); else old_remote_write(&far, far.key, 100, 0);
        CHECK(r16(past) == (fixed ? 0x5a5a : (0x5a5a | (1u << (2000 % 16))))); // old: out-of-table write

        // f) Native kill this frame (delete-request +0x13 set): the observe loop must still publish
        //    its health (identity-only check), while the remote write path skips it.
        memset(mem, 0, sizeof mem); make_mgr(4096, true);
        make_enemy(ACTOR, ENEMY, 100, id, params, room, 0); w8(ACTOR + 0x13, 1);
        CHECK(enemy_actor_same(&snap, room));
        if (fixed) new_remote_write(&snap, room, snap.key, 100, 5); else old_remote_write(&snap, snap.key, 100, 5);
        CHECK(r16(ACTOR + 0x42e) == 0);

        // e) Copy-on-write not callable: old still writes the shared table, fixed does not.
        memset(mem, 0, sizeof mem); make_mgr(4096, false);
        make_enemy(ACTOR, ENEMY, 100, id, params, room, 10);
        if (fixed) new_remote_write(&snap, room, snap.key, 100, 0); else old_remote_write(&snap, snap.key, 100, 0);
        CHECK(((r16(RAW) >> id) & 1) == (fixed ? 0u : 1u));
    }
}

int main(void) {
    // The engine bridge keys the reset on this accessor (sst_net.c): stable while nothing restarts it.
    char k1[400], k2[400]; sst_net_session_key(k1, sizeof k1); sst_net_session_key(k2, sizeof k2);
    CHECK(k1[0] && !strcmp(k1, k2));
    for (unsigned fixed = 0; fixed < 2; fixed++)
        for (unsigned same = 0; same < 2; same++) session_scenario(fixed, same);
    enemy_scenarios();
    (void)cow_calls;
    printf("bridge_audit_test: %u/%u checks passed\n", checks - failures, checks);
    return failures != 0;
}
