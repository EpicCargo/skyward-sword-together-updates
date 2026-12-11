// SPDX-License-Identifier: MIT
// CPU replica of the engine's chest reward selection (engine runtime/hle/sst_world.c: the
// chest_actors admission in tables(), protect_chest_flags and chest_rewards) with guest memory
// replaced by plain structs and native receipts by a bool array. old_rewards is the loop before
// the freestanding-pickup confirmation (0x281 actors skipped before sst_chest_confirm and never
// confirmed elsewhere); new_rewards is the current one (sst_chest_confirm_pickup from this
// player's retained 0x281 metadata in the scene-pickup loop). Both run over the real SstChests
// (sst_chest_receive / _confirm / _learn / _remember_pickup), two players wired back to back.
#include "../src/sst_chest.h"
#include <stdio.h>
#include <string.h>

static unsigned failures, checks;
#define CHECK(x) do { checks++; if (!(x)) { failures++; fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

#define MAX_ACTORS 16
enum { TBOX = 0x1e8, WARDROBE = 0x8b, ITEM = 0x281 };
// Only the guest fields the engine reads: +0x10 profile, +0x13 deleting, +0xc params,
// +0x136 placed ID, +0x410 Item ID, +0x1990 TBox item, +0x1994 opened, +0x1996/+0x1997 flags.
typedef struct {
    bool live, deleting, opened;
    uint16_t profile, placed, item;
    uint32_t params;
    uint8_t tbox_bit, scene_bit;
} Actor;
typedef struct {
    SstChests chests;
    bool receipt[SST_CONTAINER_CHESTS]; // native opened bits (save + loaded FlagSpace)
    Actor actor[MAX_ACTORS];
    const Actor *chest_actors[MAX_ACTORS];
    unsigned chest_count, table, scene_table, granted, grant_item[SST_CONTAINER_CHESTS];
    bool use_new;
} Player;
static Player players[2];

// ---- verbatim engine helpers (sst_world.c), guest reads replaced by struct fields
static unsigned actor_chest_index(const Actor *a, unsigned tbox, unsigned scene) {
    if (a->profile == ITEM) return sst_chest_index(true, scene, (a->params >> 10) & 255);
    if (a->profile == WARDROBE) return sst_chest_index(true, scene, a->params & 255);
    unsigned bit = a->tbox_bit;
    return bit < 32 ? sst_chest_index(false, tbox, bit) : sst_chest_index(true, scene, a->scene_bit);
}
static uint16_t chest_item(const Actor *a) {
    if (a->profile == ITEM) return a->item;
    return a->profile == WARDROBE ? (a->params >> 8) & 255 : a->item;
}
static unsigned chest_scene_flag(const Actor *a) {
    if (a->profile == ITEM) return (a->params >> 10) & 255;
    return a->profile == WARDROBE ? a->params & 255 : a->scene_bit;
}
// tables(): reward actor admission.
static void scan(Player *p) {
    p->chest_count = 0;
    for (unsigned i = 0; i < MAX_ACTORS; i++) {
        const Actor *a = &p->actor[i];
        if (!a->live || a->deleting) continue;
        if (a->profile == TBOX || a->profile == WARDROBE ||
            (a->profile == ITEM && sst_chest_pickup(a->params, a->placed, a->item, p->scene_table, NULL)))
            p->chest_actors[p->chest_count++] = a;
    }
}
static void protect_chest_flags(Player *p) {
    for (unsigned i = 0; i < p->chest_count; i++) {
        const Actor *a = p->chest_actors[i]; unsigned bit = chest_scene_flag(a);
        if (a->profile == ITEM) {
            SstChestReward r = {.index = sst_chest_index(true, p->scene_table, bit), .item = chest_item(a)};
            sst_chest_remember_pickup(&p->chests, &r);
        }
    }
}
static void send_chest(Player *from, const SstChestReward *r) {
    sst_chest_receive(&players[from == &players[0]].chests, r); // incoming_chest on the teammate
}
static bool opened(const Player *p, unsigned index) { return index < SST_CONTAINER_CHESTS && p->receipt[index]; }
// chest_rewards(c, fm, apply=true, announce=false); grant_chest marks the personal receipt.
static void rewards(Player *p) {
    unsigned table = p->table, scene_table = p->scene_table;
    for (unsigned i = 0; i < p->chest_count; i++) {
        const Actor *a = p->chest_actors[i]; unsigned index = actor_chest_index(a, table, scene_table);
        if (a->profile == ITEM) continue;
        if (index >= SST_CHESTS) continue;
        SstChestReward r = {.index = index, .item = chest_item(a)};
        if (p->chests.item[r.index] && p->chests.item[r.index] != r.item) {
            p->chests.conflict[r.index] = true; continue;
        }
        if (!sst_chest_valid(&r)) continue;
        sst_chest_confirm(&p->chests, &r);
        if (opened(p, r.index) && sst_chest_learn(&p->chests, &r)) send_chest(p, &r);
    }
    for (unsigned sc = 0; sc < SST_SCENE_CHESTS; sc++) {
        unsigned index = SST_TBOX_CHESTS + sc;
        uint16_t known_item = sst_chest_heart_pickup(index) ? 94 : sst_chest_crystal_pickup(index) ? 48 : 0;
        if (known_item) {
            SstChestReward known = {.index = index, .item = known_item};
            sst_chest_remember_pickup(&p->chests, &known);
        }
        if (p->use_new) {
            sst_chest_confirm_pickup(&p->chests, index);
            if (!sst_chest_pickup_shared(p->chests.pickup[sc])) continue;
        } else if (p->chests.pickup[sc] != 94 && p->chests.pickup[sc] != 48) continue;
        SstChestReward r = {.index = index, .item = p->chests.pickup[sc]};
        if (opened(p, r.index) && sst_chest_learn(&p->chests, &r)) send_chest(p, &r);
    }
    for (unsigned index = 0; index < SST_CONTAINER_CHESTS; index++) {
        uint16_t saved_item = sst_chest_saved_reward(index);
        if (saved_item) {
            SstChestReward known = {.index = index, .item = saved_item};
            if (p->chests.item[index] && p->chests.item[index] != saved_item) p->chests.conflict[index] = true;
            if (opened(p, index) && sst_chest_learn(&p->chests, &known)) send_chest(p, &known);
        }
        if (!p->chests.item[index] || p->chests.conflict[index] || opened(p, index)) continue;
        p->receipt[index] = true; p->granted++; p->grant_item[index] = p->chests.item[index];
        for (unsigned i = 0; i < p->chest_count; i++) {
            Actor *a = (Actor *)p->chest_actors[i];
            if (actor_chest_index(a, table, scene_table) == index &&
                ((a->profile == TBOX && !a->opened) || a->profile == ITEM)) a->deleting = true; // DELETE_REQUEST
        }
    }
}
static void tick(void) {
    for (unsigned i = 0; i < 2; i++) { scan(&players[i]); protect_chest_flags(&players[i]); }
    for (unsigned i = 0; i < 2; i++) rewards(&players[i]);
    for (unsigned i = 0; i < 2; i++)
        for (unsigned j = 0; j < MAX_ACTORS; j++) if (players[i].actor[j].deleting) players[i].actor[j].live = false;
}

// ---- scenarios
static uint32_t item_params(unsigned flag, uint16_t item) { return 0xff000000u | flag << 10 | item; }
static Actor pickup(unsigned flag, uint16_t item) {
    return (Actor){.live = true, .profile = ITEM, .placed = 7, .item = item, .params = item_params(flag, item)};
}
static void reset(bool use_new) {
    memset(players, 0, sizeof players);
    for (unsigned i = 0; i < 2; i++) { players[i].table = players[i].scene_table = 1; players[i].use_new = use_new; }
}
// Player 0 collects its own copy natively (actor deletes itself, scene receipt set).
static void collect(Player *p, unsigned slot) {
    Actor *a = &p->actor[slot];
    p->receipt[actor_chest_index(a, p->table, p->scene_table)] = true; a->live = false;
}
#define UNCAT_FLAG 40u
#define UNCAT (SST_TBOX_CHESTS + 1 * 128 + UNCAT_FLAG)

static void heart_scenario(bool use_new, bool receiver_left, unsigned expect_grants) {
    reset(use_new);
    players[0].actor[0] = pickup(UNCAT_FLAG, 94);
    players[1].actor[0] = pickup(UNCAT_FLAG, 94);
    tick();
    if (receiver_left) { players[1].actor[0].live = false; players[1].scene_table = 2; tick(); } // area unloaded
    collect(&players[0], 0);
    for (unsigned t = 0; t < 4; t++) tick();
    CHECK(players[0].granted == 0 && players[0].chests.item[UNCAT] == 94);
    CHECK(players[1].granted == expect_grants);
    CHECK(players[1].grant_item[UNCAT] == (expect_grants ? 94u : 0u));
    CHECK(players[1].receipt[UNCAT] == (expect_grants != 0));
    // A remote grant deletes the active pickup, so it cannot be collected a second time.
    CHECK(players[1].actor[0].live == (!receiver_left && !expect_grants));
    CHECK(players[1].chests.claimed[UNCAT] == !expect_grants); // old: the claim waits forever
}

int main(void) {
    CHECK(!sst_chest_known_item(UNCAT) && sst_chest_location(UNCAT, NULL, NULL, NULL));
    // The review's finding: an uncatalogued freestanding heart piece is claimed but never confirmed.
    heart_scenario(false, false, 0);
    heart_scenario(false, true, 0);
    // Fixed: confirmed by the receiver's own live Item actor, or by its retained metadata after
    // the area unloaded (the grant does not need a revisit). Exactly one grant either way.
    heart_scenario(true, false, 1);
    heart_scenario(true, true, 1);

    // Exactly once: each player ends with one heart piece (native collection or remote grant),
    // whether the receiver collected first, both collected in the same tick, or a stale/duplicate
    // claim arrives after the receiver's own receipt.
    for (unsigned v = 0; v < 2; v++)
        for (unsigned same_tick = 0; same_tick < 2; same_tick++) {
            reset(v);
            players[0].actor[0] = pickup(UNCAT_FLAG, 94);
            players[1].actor[0] = pickup(UNCAT_FLAG, 94);
            tick();
            collect(&players[1], 0);
            if (same_tick) collect(&players[0], 0);
            for (unsigned t = 0; t < 4; t++) tick();
            if (players[0].actor[0].live) collect(&players[0], 0); // old: still collectible natively
            SstChestReward late = {.index = UNCAT, .item = 94};
            for (unsigned i = 0; i < 2; i++) sst_chest_receive(&players[i].chests, &late);
            for (unsigned t = 0; t < 4; t++) tick();
            CHECK(players[1].granted == 0 && players[1].receipt[UNCAT]);
            CHECK(players[0].receipt[UNCAT]);
            // Fixed path: player 0 received player 1's heart once (and lost the active pickup).
            CHECK(players[0].granted == (v && !same_tick ? 1u : 0u));
            CHECK(!players[0].chests.conflict[UNCAT] && !players[1].chests.conflict[UNCAT]);
        }

    // The receiver never saw the pickup: no native metadata, so the claim waits.
    reset(true);
    players[0].actor[0] = pickup(UNCAT_FLAG, 94);
    tick(); collect(&players[0], 0);
    for (unsigned t = 0; t < 4; t++) tick();
    CHECK(players[1].granted == 0 && players[1].chests.claimed[UNCAT] && !players[1].chests.item[UNCAT]);
    players[1].actor[0] = pickup(UNCAT_FLAG, 94); // first visit later
    tick(); tick();
    CHECK(players[1].granted == 1 && players[1].grant_item[UNCAT] == 94 && !players[1].actor[0].live);

    // Own metadata alone, with no teammate claim, never grants.
    reset(true);
    players[1].actor[0] = pickup(UNCAT_FLAG, 94);
    for (unsigned t = 0; t < 4; t++) tick();
    CHECK(players[1].granted == 0 && players[1].actor[0].live && !players[1].chests.item[UNCAT]);

    // A forged claim (Gold Rupee, wrong for the native heart) grants the native item, never the wire one.
    for (unsigned v = 0; v < 2; v++) {
        reset(v);
        players[1].actor[0] = pickup(UNCAT_FLAG, 94);
        tick();
        SstChestReward forged = {.index = UNCAT, .item = 33};
        CHECK(sst_chest_valid(&forged) && !sst_chest_receive(&players[1].chests, &forged));
        tick(); tick();
        CHECK(players[1].granted == v && players[1].grant_item[UNCAT] == (v ? 94u : 0u));
        CHECK(!players[1].chests.conflict[UNCAT]);
    }

    // Personal placed pickups (rupees, recovery hearts, materials) never become grantable.
    const uint16_t personal[] = {2, 3, 4, 32, 33, 6, 161, 176};
    for (unsigned i = 0; i < sizeof personal / sizeof *personal; i++) {
        reset(true);
        players[1].actor[0] = pickup(UNCAT_FLAG, personal[i]);
        tick();
        SstChestReward claim = {.index = UNCAT, .item = personal[i]};
        sst_chest_receive(&players[1].chests, &claim);
        SstChestReward heart = {.index = UNCAT, .item = 94};
        sst_chest_receive(&players[1].chests, &heart);
        for (unsigned t = 0; t < 4; t++) tick();
        CHECK(players[1].granted == 0 && !players[1].chests.item[UNCAT] && players[1].actor[0].live);
        CHECK(!sst_chest_confirm_pickup(&players[1].chests, UNCAT));
    }
    // Off-list single crystals (48) are not even valid claims, so nothing to confirm.
    reset(true);
    players[0].actor[0] = pickup(UNCAT_FLAG, 48);
    players[1].actor[0] = pickup(UNCAT_FLAG, 48);
    tick(); collect(&players[0], 0);
    for (unsigned t = 0; t < 4; t++) tick();
    CHECK(!players[0].chests.item[UNCAT] && !players[1].chests.claimed[UNCAT] && players[1].granted == 0);
    // Spawned presentations/drops (placed 0xffff) and non-zero subtypes are never metadata.
    reset(true);
    players[1].actor[0] = pickup(UNCAT_FLAG, 94); players[1].actor[0].placed = 0xffff;
    players[1].actor[1] = pickup(UNCAT_FLAG + 1, 94); players[1].actor[1].params |= 1u << 20;
    tick();
    SstChestReward c0 = {.index = UNCAT, .item = 94}, c1 = {.index = UNCAT + 1, .item = 94};
    sst_chest_receive(&players[1].chests, &c0); sst_chest_receive(&players[1].chests, &c1);
    for (unsigned t = 0; t < 4; t++) tick();
    CHECK(players[1].granted == 0 && !players[1].chests.pickup[UNCAT_FLAG] && !players[1].chests.pickup[UNCAT_FLAG + 1]);
    // Conflicting own metadata (two different items seen at one identity) quarantines it.
    reset(true);
    players[1].actor[0] = pickup(UNCAT_FLAG, 94); tick();
    players[1].actor[0] = pickup(UNCAT_FLAG, 3); tick();
    sst_chest_receive(&players[1].chests, &c0);
    for (unsigned t = 0; t < 4; t++) tick();
    CHECK(players[1].chests.conflict[UNCAT] && players[1].granted == 0);

    // Catalogued freestanding heart (Faron table 1 flag 33 = 993): unchanged, granted by both.
    for (unsigned v = 0; v < 2; v++) {
        reset(v);
        players[0].actor[0] = pickup(33, 94);
        players[1].actor[0] = pickup(33, 94);
        tick(); collect(&players[0], 0);
        for (unsigned t = 0; t < 4; t++) tick();
        CHECK(players[1].granted == 1 && players[1].grant_item[993] == 94 && !players[1].actor[0].live);
    }
    // Uncatalogued TBox (conflicting variant 29 = table 0 bit 29): unchanged chest confirmation.
    for (unsigned v = 0; v < 2; v++) {
        reset(v);
        for (unsigned i = 0; i < 2; i++) {
            players[i].table = players[i].scene_table = 0;
            players[i].actor[0] = (Actor){.live = true, .profile = TBOX, .item = 4, .tbox_bit = 29, .scene_bit = 0xff};
        }
        tick(); players[0].receipt[29] = true; players[0].actor[0].opened = true;
        for (unsigned t = 0; t < 4; t++) tick();
        CHECK(players[1].granted == 1 && players[1].grant_item[29] == 4 && !players[1].actor[0].live);
    }
    // Every scene identity: confirm_pickup never promotes anything that is not a claimed, valid,
    // uncatalogued, shared (94) pickup, and never promotes a catalogued identity.
    SstChests s = {0};
    for (unsigned sc = 0; sc < SST_SCENE_CHESTS; sc++) {
        unsigned index = SST_TBOX_CHESTS + sc;
        s.pickup[sc] = sc % 3 == 0 ? 94 : sc % 3 == 1 ? 48 : 4;
        s.claimed[index] = true;
        bool ok = sst_chest_confirm_pickup(&s, index);
        CHECK(ok == (s.pickup[sc] == 94 && !sst_chest_known_item(index)));
        CHECK(!ok || s.item[index] == 94);
    }
    CHECK(!sst_chest_confirm_pickup(&s, 0) && !sst_chest_confirm_pickup(&s, SST_CONTAINER_CHESTS) &&
          !sst_chest_confirm_pickup(NULL, UNCAT));
    printf("chest_rewards_test: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
