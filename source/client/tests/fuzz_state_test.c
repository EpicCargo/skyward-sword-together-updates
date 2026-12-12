// Seeded fuzz of the game-side state machines that consume network input after the wire parsers
// (fuzz_net_test/fuzz_host_test cover those): flag spaces (sst_flags), world flags and scene
// catch-up (sst_world), chest claims and reward lookups (sst_chest), enemy health exchange and the
// held-enemy inbox, enemy animation follower/sender (sst_enemy_anim), motion reconcile, the
// sender-side prop ledger (REVOKE/leave/release), the pose playout buffer and teleport steps.
// Inputs are hostile values (wire-reachable ids, NaN/inf floats, wrapped ticks, clocks that jump or
// run backwards) on a synthetic clock; only invariants the headers promise are asserted.
// Usage: fuzz_state_test [seed] [cases]   (defaults: fixed seed, a few seconds under ASan/UBSan)
#include "../src/sst_chest.h"
#include "../src/sst_enemy_anim.h"
#include "../src/sst_enemy_motion.h"
#include "../src/sst_flags.h"
#include "../src/sst_netdiag.h"
#include "../src/sst_pose_buffer.h"
#include "../src/sst_props.h"
#include "../src/sst_teleport.h"
#include "../src/sst_world.h"
#include "fuzz_util.h"
#include <math.h>
#include <unistd.h>

static const SstScene area = {.stage = "D100", .room = 2, .layer = 0, .entrance = 1};
static volatile float sink;
// Deep paths every default run must reach (the vacuity guard checks each is nonzero).
static struct { unsigned steer_active, frame_write, rate_write, motion_accepted, motion_sampled, inbox_pushed,
                enemy_sent, drops, outgoing_refused; } reach;
static uint64_t clock_ms = 100000;
typedef struct { const char *name; unsigned tried, accepted; } Target;
enum { T_FLAGS, T_WORLD, T_CHEST, T_ENEMY, T_ANIM, T_ANIM_SEND, T_MOTION, T_PROPS, T_POSE, T_TELEPORT, T_ROSTER, T_COUNT };
static Target targets[T_COUNT] = {
    {"flags", 0, 0}, {"world", 0, 0}, {"chest", 0, 0}, {"enemy", 0, 0}, {"anim", 0, 0}, {"anim_send", 0, 0},
    {"motion", 0, 0}, {"props", 0, 0}, {"pose", 0, 0}, {"teleport", 0, 0}, {"roster", 0, 0},
};

// ---- hostile values
static uint32_t r32(FuzzRng *r) {
    switch (fuzz_below(r, 4)) {
    case 0: return fuzz_ints[fuzz_below(r, 16)];
    case 1: return fuzz_ints[fuzz_below(r, 16)] + fuzz_below(r, 5) - 2;
    case 2: return fuzz_below(r, 4096);
    default: return (uint32_t)fuzz_next(r);
    }
}
static uint16_t r16(FuzzRng *r) { return (uint16_t)r32(r); }
static float rfloat(FuzzRng *r, float typical) {
    uint32_t v;
    switch (fuzz_below(r, 6)) {
    case 0: memcpy(&v, &fuzz_floats[fuzz_below(r, sizeof fuzz_floats / 4)], 4); { float f; memcpy(&f, &v, 4); return f; }
    case 1: return -typical * (float)fuzz_below(r, 1000) / 500.f;
    case 2: return 0;
    default: return typical * (float)fuzz_below(r, 1000) / 500.f;
    }
}
static uint64_t tick_clock(FuzzRng *r) {
    switch (fuzz_below(r, 20)) {
    case 0: clock_ms -= fuzz_below(r, 200); break; // a backwards local clock
    case 1: clock_ms += 1000 + fuzz_below(r, 60000); break; // a stall
    default: clock_ms += fuzz_below(r, 80); break;
    }
    return clock_ms;
}
static void random_scene(FuzzRng *r, SstScene *s) {
    static const char *stages[] = {"D100", "D101", "F000", "B100", "S000", "", "F403", "D1000000"};
    *s = area;
    if (fuzz_chance(r, 30)) snprintf(s->stage, sizeof s->stage, "%s", stages[fuzz_below(r, 8)]);
    if (fuzz_chance(r, 20)) s->room = (uint8_t)r32(r);
    if (fuzz_chance(r, 10)) s->layer = (uint8_t)r32(r);
    if (fuzz_chance(r, 5)) { // a full-length stage (still terminated, as every decoder leaves it)
        for (size_t i = 0; i + 1 < sizeof s->stage; i++) s->stage[i] = (char)('A' + fuzz_below(r, 26));
        s->stage[sizeof s->stage - 1] = 0;
    }
}

// ---- flags: register, tick, apply, announce. The network can never clear a bit; an applied bit is
// shared (mask), was clear, and is not echoed by the next tick.
static SstFlags flags;
static uint8_t *flag_live[3], *flag_mask[3];
static size_t flag_size[3];
static unsigned flag_sends;
static int echo_kind = -1, echo_bit = -1;
static void flag_send(uint8_t kind, uint16_t bit, void *u) {
    (void)u;
    if (kind == echo_kind && bit == echo_bit) FUZZ_FAIL("flags: applied bit %u/%u echoed back", kind, bit);
    if (kind >= 3 || (size_t)bit / 8 >= flag_size[kind]) FUZZ_FAIL("flags: sent kind %u bit %u outside space", kind, bit);
    if (!(flag_live[kind][bit / 8] & (1u << (bit % 8)))) FUZZ_FAIL("flags: sent clear bit %u/%u", kind, bit);
    if (flag_mask[kind] && !(flag_mask[kind][bit / 8] & (1u << (bit % 8)))) FUZZ_FAIL("flags: sent unshared bit %u/%u", kind, bit);
    flag_sends++;
}
static void flags_setup(FuzzRng *r) {
    for (int k = 0; k < 3; k++) { free(flag_live[k]); free(flag_mask[k]); flag_live[k] = flag_mask[k] = NULL; }
    sst_flags_init(&flags);
    static const size_t sizes[] = {0, 1, 7, 64, 0x400, SST_FLAG_SPACE_MAX};
    for (int k = 0; k < 3; k++) {
        flag_size[k] = sizes[fuzz_below(r, 6)];
        flag_live[k] = malloc(flag_size[k] ? flag_size[k] : 1);
        for (size_t i = 0; i < flag_size[k]; i++) flag_live[k][i] = fuzz_chance(r, 30) ? (uint8_t)fuzz_next(r) : 0;
        if (fuzz_chance(r, 60)) {
            flag_mask[k] = malloc(flag_size[k] ? flag_size[k] : 1);
            for (size_t i = 0; i < flag_size[k]; i++) flag_mask[k][i] = (uint8_t)fuzz_next(r);
        }
        if (!sst_flags_register(&flags, (uint8_t)k, flag_live[k], flag_size[k], flag_mask[k])) FUZZ_FAIL("flags: register");
    }
    if (sst_flags_register(&flags, SST_FLAG_SPACES, flag_live[0], 1, NULL) ||
        sst_flags_register(&flags, 5, flag_live[0], SST_FLAG_SPACE_MAX + 1, NULL)) FUZZ_FAIL("flags: bad register accepted");
}
static void flags_case(FuzzRng *r) {
    if (!flag_live[0] || fuzz_chance(r, 3)) flags_setup(r);
    unsigned ops = 1 + fuzz_below(r, 24);
    for (unsigned i = 0; i < ops; i++) {
        unsigned op = fuzz_below(r, 10);
        if (op < 6) {
            uint8_t kind = fuzz_chance(r, 80) ? (uint8_t)fuzz_below(r, 3) : (uint8_t)r32(r);
            uint16_t bit = fuzz_chance(r, 50) && kind < 3 && flag_size[kind] ? (uint16_t)fuzz_below(r, (unsigned)flag_size[kind] * 8) : r16(r);
            bool in = kind < 3 && (size_t)bit / 8 < flag_size[kind];
            uint8_t before = in ? flag_live[kind][bit / 8] : 0;
            bool shared = in && (!flag_mask[kind] || (flag_mask[kind][bit / 8] & (1u << (bit % 8))));
            bool changed = sst_flags_apply(&flags, kind, bit);
            targets[T_FLAGS].tried++;
            if (changed) targets[T_FLAGS].accepted++;
            if (changed && (!in || !shared || (before & (1u << (bit % 8))))) FUZZ_FAIL("flags: apply %u/%u wrongly accepted", kind, bit);
            if (in && (flag_live[kind][bit / 8] & before) != before) FUZZ_FAIL("flags: apply cleared progress");
            if (in && changed != (flag_live[kind][bit / 8] != before)) FUZZ_FAIL("flags: apply result does not match change");
            if (changed) { // the applied bit is ours now, not an echo to send back
                echo_kind = kind; echo_bit = bit;
                sst_flags_tick(&flags, flag_send, NULL);
                echo_kind = echo_bit = -1;
            }
        } else if (op < 8) { // the game changes its own arrays
            unsigned k = fuzz_below(r, 3);
            if (flag_size[k]) flag_live[k][fuzz_below(r, (unsigned)flag_size[k])] ^= (uint8_t)(1u << fuzz_below(r, 8));
            sst_flags_tick(&flags, flag_send, NULL);
        } else if (op == 8) sst_flags_rebase(&flags);
        else if (fuzz_chance(r, 10)) sst_flags_announce_all(&flags, flag_send, NULL);
    }
}

// ---- world: wire kind/bit/value straight from FLAG (the bridge passes them unchecked).
static SstWorld world;
static SstSceneCatchup catchup;
static uint16_t scene_base[26][8], scene_now[26][8];
static unsigned world_bit(FuzzRng *r) {
    switch (fuzz_below(r, 4)) {
    case 0: return fuzz_below(r, 1202);
    case 1: return fuzz_below(r, 510);
    case 2: return fuzz_below(r, SST_WORLD_BITS + 8);
    default: return r32(r);
    }
}
static void catchup_send(unsigned bit, void *u) {
    (void)u;
    if (!sst_world_flag_allowed(SST_WORLD_SCENE, bit)) FUZZ_FAIL("catchup: sent disallowed scene bit %u", bit);
}
static void world_case(FuzzRng *r) {
    if (fuzz_chance(r, 2)) { memset(&world, 0, sizeof world); sst_scene_catchup_reset(&catchup); }
    unsigned ops = 1 + fuzz_below(r, 24);
    for (unsigned i = 0; i < ops; i++) {
        unsigned kind = fuzz_chance(r, 85) ? fuzz_below(r, SST_WORLD_KINDS + 1) : r32(r);
        unsigned bit = world_bit(r), value = fuzz_chance(r, 80) ? 1 : r32(r);
        bool allowed = sst_world_flag_allowed(kind, bit);
        if (allowed && (kind >= SST_WORLD_KINDS || bit >= SST_WORLD_BITS)) FUZZ_FAIL("world: allowed %u/%u out of range", kind, bit);
        switch (fuzz_below(r, 8)) {
        case 0: case 1: case 2: {
            bool receipt = kind == SST_WORLD_SCENE && bit < SST_WORLD_BITS && (world.scene_receipts[bit / 8] & (1u << (bit % 8)));
            bool ok = sst_world_receive(&world, kind, bit, value);
            targets[T_WORLD].tried++;
            if (ok) targets[T_WORLD].accepted++;
            if (ok && (!allowed || value != 1 || receipt)) FUZZ_FAIL("world: receive %u/%u=%u accepted", kind, bit, value);
            if (ok && !sst_world_pending(&world, kind, bit)) FUZZ_FAIL("world: received bit not pending");
            break;
        }
        case 3: if (sst_world_learn(&world, kind, bit) && !allowed) FUZZ_FAIL("world: learned disallowed bit"); break;
        case 4: if (sst_world_pending(&world, kind, bit)) { sst_world_applied(&world, kind, bit);
                    if (sst_world_pending(&world, kind, bit)) FUZZ_FAIL("world: applied bit still pending"); } break;
        case 5: {
            sst_world_protect_scene(&world, bit);
            if (bit < SST_WORLD_BITS && (sst_world_receive(&world, SST_WORLD_SCENE, bit, 1) ||
                sst_world_learn(&world, SST_WORLD_SCENE, bit) || sst_world_pending(&world, SST_WORLD_SCENE, bit)))
                FUZZ_FAIL("world: receipt-protected scene bit %u became known/pending", bit);
            break;
        }
        case 6: { // scene-table catch-up from (hostile) save-table words
            if (fuzz_chance(r, 30)) sst_scene_catchup_arm(&catchup);
            for (unsigned k = 0, n = fuzz_below(r, 8); k < n; k++) scene_now[fuzz_below(r, 26)][fuzz_below(r, 8)] = r16(r);
            (void)sst_scene_catchup_observe(&catchup, scene_base, fuzz_chance(r, 80), scene_now, fuzz_chance(r, 10));
            if (fuzz_chance(r, 40)) (void)sst_scene_catchup_flush(&catchup, &world, scene_now, catchup_send, NULL);
            break;
        }
        default: sink += (float)sst_world_scene_rose(r16(r), r16(r), fuzz_chance(r, 50), fuzz_chance(r, 50)); break;
        }
    }
    for (unsigned b = 0; b < SST_WORLD_BYTES; b++) // receipts are never ordinary switches
        if ((world.known[SST_WORLD_SCENE][b] | world.pending[SST_WORLD_SCENE][b]) & world.scene_receipts[b])
            FUZZ_FAIL("world: receipt byte %u also known/pending", b);
}

// ---- chests: teammate CHEST claims and native confirmations, plus every index/item lookup with
// hostile arguments. Uncatalogued claims are inert: never a grant or conflict.
static SstChests chests;
static void chest_send(const SstChestReward *rw, void *u) {
    (void)u;
    if (rw->index >= SST_CHESTS || !rw->item) FUZZ_FAIL("chest: announced %u/%u", rw->index, rw->item);
}
static unsigned chest_index(FuzzRng *r) {
    switch (fuzz_below(r, 5)) {
    case 0: return fuzz_below(r, SST_TBOX_CHESTS);
    case 1: return SST_TBOX_CHESTS + fuzz_below(r, SST_SCENE_CHESTS);
    case 2: return SST_CONTAINER_CHESTS + fuzz_below(r, SST_CHESTS - SST_CONTAINER_CHESTS + 4);
    case 3: return SST_CHESTS - 2 + fuzz_below(r, 4);
    default: return r16(r);
    }
}
static uint16_t chest_item(FuzzRng *r, unsigned index) {
    uint16_t known = index < SST_CHESTS ? sst_chest_known_item(index) : 0;
    if (known && fuzz_chance(r, 60)) return known;
    return fuzz_chance(r, 70) ? (uint16_t)fuzz_below(r, 520) : r16(r);
}
static void chest_lookups(FuzzRng *r) {
    unsigned i = chest_index(r), v = r32(r), w = r32(r), x = r32(r);
    uint16_t item = chest_item(r, i);
    unsigned counter = 0, flag = 0, table = 0, story = 0, ordinal = 0; int amount = 0; bool scene = false;
    sink += (float)(sst_chest_item(item, &counter, &amount) + sst_chest_collector_only_resource(item) +
                    sst_chest_key_table(v) + sst_chest_key_piece(i) + sst_chest_heart_pickup(i) +
                    sst_chest_crystal_pickup(i) + sst_chest_dungeon(item, v, &flag) + sst_chest_tool(item));
    sink += (float)(sst_chest_sword_tier(item) + sst_chest_sword_item(v) + sst_chest_sword_best(v) +
                    sst_chest_sword_target(v, w, item) + sst_chest_tool_gift(item) +
                    sst_chest_tool_prerequisite(item, v) + sst_chest_gear(item) + sst_chest_wallet(item));
    sink += (float)(sst_chest_wallet_satisfied(item, v) + sst_chest_wallet_limit(v, w) + sst_chest_batreaux_item(i) +
                    sst_chest_reward_quantity(i, item) + sst_chest_wallet_gift_item(i) + sst_chest_bottle(item) +
                    sst_chest_pouch_expansion(item) + sst_chest_pouch_expansion_target(v, w, x, fuzz_chance(r, 50)));
    sink += (float)(sst_chest_pouch_quantity(item) + sst_chest_shield_durability(item) + sst_chest_shield_item(i) +
                    sst_chest_ammo_quantity(item) + sst_chest_ammo_item(i) + sst_chest_first_pouch_item(i) +
                    sst_chest_first_pouch_word(item, v) + sst_chest_saved_reward(i) + sst_chest_pouch_gift_item(i));
    sink += (float)(sst_chest_shop_item(i) + sst_chest_unique_pouch_item(i) + sst_chest_shop_counter(i, &story, &ordinal) +
                    sst_chest_trial_flag(i) + sst_chest_trial_item(i) + sst_chest_trial_reserved(v) +
                    sst_chest_quest_flag(i) + sst_chest_quest_reserved(v) + sst_chest_quest_aux(v, w) +
                    sst_chest_quest_alternative(v) + sst_chest_quest_letter(v));
    sink += (float)(sst_chest_quest_target(v, fuzz_chance(r, 50), fuzz_chance(r, 50)) +
                    sst_chest_known_item(i) + sst_chest_pickup_shared(item));
    uint16_t pouch[SST_POUCH_SLOTS];
    for (unsigned k = 0; k < SST_POUCH_SLOTS; k++) pouch[k] = chest_item(r, i);
    sink += (float)sst_chest_pouch_slot(fuzz_chance(r, 50), v, pouch);
    uint32_t words[2][SST_POUCH_SLOTS];
    for (unsigned k = 0; k < SST_POUCH_SLOTS; k++) { words[0][k] = r32(r); words[1][k] = fuzz_chance(r, 50) ? words[0][k] : r32(r); }
    (void)sst_chest_pouch_result(v, item, w, words[0], words[1]);
    unsigned idx = sst_chest_index(fuzz_chance(r, 50), v % 64, w % 256);
    if (idx > SST_CHESTS) FUZZ_FAIL("chest: index %u", idx);
    if (sst_chest_location(i, &scene, &table, &flag) && sst_chest_index(scene, table, flag) != i)
        FUZZ_FAIL("chest: location/index round trip %u", i);
}
static void chest_case(FuzzRng *r) {
    if (fuzz_chance(r, 2)) memset(&chests, 0, sizeof chests);
    unsigned ops = 1 + fuzz_below(r, 16);
    for (unsigned n = 0; n < ops; n++) {
        unsigned index = chest_index(r);
        SstChestReward rw = {.index = (uint16_t)index, .item = chest_item(r, index), .from = r16(r)};
        bool valid = sst_chest_valid(&rw);
        switch (fuzz_below(r, 7)) {
        case 0: case 1: case 2: {
            bool catalogued = valid && sst_chest_known_item(rw.index);
            uint16_t before = valid ? chests.item[rw.index] : 0;
            bool conflict = valid ? chests.conflict[rw.index] : false;
            bool ok = sst_chest_receive(&chests, &rw);
            targets[T_CHEST].tried++;
            if (ok) targets[T_CHEST].accepted++;
            if (ok && !valid) FUZZ_FAIL("chest: invalid reward %u/%u accepted", rw.index, rw.item);
            if (valid && !catalogued && (chests.item[rw.index] != before || chests.conflict[rw.index] != conflict))
                FUZZ_FAIL("chest: uncatalogued claim %u/%u granted or conflicted", rw.index, rw.item);
            break;
        }
        case 3: if (sst_chest_learn(&chests, &rw) && !valid) FUZZ_FAIL("chest: learned invalid"); break;
        case 4: if (sst_chest_confirm(&chests, &rw) && !valid) FUZZ_FAIL("chest: confirmed invalid"); break;
        case 5: {
            SstChestReward out;
            uint32_t params = fuzz_chance(r, 50) ? (uint32_t)(rw.item & 511) | (fuzz_below(r, 140) << 10) : r32(r);
            if (sst_chest_pickup(params, r16(r), rw.item, fuzz_below(r, 30), &out)) sst_chest_remember_pickup(&chests, &out);
            sst_chest_remember_pickup(&chests, &rw);
            (void)sst_chest_confirm_pickup(&chests, index);
            break;
        }
        default: chest_lookups(r); break;
        }
    }
    if (fuzz_chance(r, 5)) sst_chest_announce(&chests, chest_send, NULL);
}

// ---- enemies: health exchange (never heals), defeat flags and the held-enemy inbox.
static SstEnemies enemies;
static SstEnemyInbox inbox;
static uint64_t enemy_keys[8];
static uint16_t enemy_profiles[8];
static void enemy_send(const SstEnemyEvent *e, void *u) {
    (void)u; reach.enemy_sent++;
    if (e->health > 1000 || e->damage > 1000 || (e->snapshot && e->damage)) FUZZ_FAIL("enemy: sent bad event");
}
static void held_enemy(const SstEnemyEvent *e, uint32_t instance, void *u) {
    (void)u; if (!instance || !e->from) FUZZ_FAIL("enemy: inbox delivered unvalidated event");
    sink += (float)e->health;
}
static void enemy_setup(void) {
    static const uint16_t profiles[] = {0x16d, 0x10e, 0xd9, 0x167};
    memset(&enemies, 0, sizeof enemies);
    sst_enemies_begin(&enemies, &area, 1);
    sst_enemy_inbox_begin(&inbox, &area, 1);
    unsigned n = 0;
    for (uint16_t p = 0; p < 0x300 && n < 8; p++)
        if (sst_world_enemy_profile(p) && (n < 4 ? p == profiles[n] || p > 0x100 : 1)) {
            enemy_profiles[n] = p; enemy_keys[n] = sst_world_enemy_key(p, (uint16_t)(10 + n), 7 * n); n++;
        }
    if (n < 8) FUZZ_FAIL("enemy: not enough profiles");
    for (unsigned i = 0; i < 8; i++)
        sst_enemies_observe_live(&enemies, enemy_keys[i], 100 + i, enemy_profiles[i], (uint16_t)(20 + i), enemy_send, NULL);
}
static void enemy_case(FuzzRng *r) {
    if (fuzz_chance(r, 2) || !enemy_keys[0]) enemy_setup();
    if (fuzz_chance(r, 30)) { // the per-frame pass: begin clears `seen`, then live actors are observed again
        sst_enemies_begin(&enemies, &area, 1);
        for (unsigned i = 0; i < 8; i++)
            if (fuzz_chance(r, 50))
                sst_enemies_observe(&enemies, enemy_keys[i], 100 + i, enemy_profiles[i],
                                    (uint16_t)fuzz_below(r, 30), enemy_send, NULL);
    }
    unsigned ops = 1 + fuzz_below(r, 16);
    for (unsigned n = 0; n < ops; n++) {
        unsigned which = fuzz_below(r, 8);
        SstEnemyEvent e = {.key = enemy_keys[which], .profile = enemy_profiles[which], .from = (uint16_t)(2 + fuzz_below(r, 3)),
                           .sequence = (uint32_t)fuzz_below(r, 50), .health = (uint16_t)fuzz_below(r, 30),
                           .damage = (uint16_t)fuzz_below(r, 8), .presence_generation = fuzz_below(r, 3)};
        e.scene = area;
        e.snapshot = fuzz_chance(r, 30); if (e.snapshot) e.damage = 0;
        if (fuzz_chance(r, 20)) random_scene(r, &e.scene);
        if (fuzz_chance(r, 15)) e.key = fuzz_chance(r, 50) ? fuzz_next(r) : e.key ^ (1ull << fuzz_below(r, 64));
        if (fuzz_chance(r, 10)) e.profile = r16(r);
        if (fuzz_chance(r, 10)) e.from = r16(r);
        if (fuzz_chance(r, 10)) e.health = r16(r);
        if (fuzz_chance(r, 10)) e.damage = r16(r);
        if (fuzz_chance(r, 10)) e.sequence = r32(r);
        if (fuzz_chance(r, 10)) e.presence_generation = r32(r);
        switch (fuzz_below(r, 6)) {
        case 0: case 1: case 2: {
            uint16_t before[SST_ENEMIES];
            for (int i = 0; i < SST_ENEMIES; i++) before[i] = enemies.actors[i].health;
            SstEnemyTrack *t = fuzz_chance(r, 70) ? sst_enemies_exchange(&enemies, &e, enemy_send, NULL) : sst_enemies_receive(&enemies, &e);
            targets[T_ENEMY].tried++;
            if (t) {
                targets[T_ENEMY].accepted++;
                if (t < enemies.actors || t >= enemies.actors + SST_ENEMIES) FUZZ_FAIL("enemy: track outside table");
                if (t->health >= before[t - enemies.actors]) FUZZ_FAIL("enemy: received event did not lower health");
            }
            for (int i = 0; i < SST_ENEMIES; i++)
                if (enemies.actors[i].health > before[i]) FUZZ_FAIL("enemy: remote event healed actor %d", i);
            break;
        }
        case 3: if (sst_enemy_inbox_push(&inbox, &e, fuzz_chance(r, 90) ? 100 + which : r32(r))) reach.inbox_pushed++; break;
        case 4: (void)sst_enemy_inbox_flush(&inbox, held_enemy, NULL); break;
        default: {
            size_t size = fuzz_chance(r, 80) ? 8192 : fuzz_below(r, 9000);
            uint8_t *defeat = malloc(size ? size : 1);
            for (size_t i = 0; i < size; i++) defeat[i] = fuzz_chance(r, 2) ? (uint8_t)fuzz_next(r) : 0;
            if (fuzz_chance(r, 50)) sst_enemies_observe(&enemies, e.key, 100 + which, e.profile, e.health, enemy_send, NULL);
            sst_enemies_defeat_flags(&enemies, defeat, size, enemy_send, NULL);
            free(defeat);
            if (fuzz_chance(r, 10)) sst_enemies_announce(&enemies, enemy_send, NULL);
            break;
        }
        }
    }
}

// ---- enemy animation: follower receive/steer/writes and the sender's native sampling.
static SstAnimState anim_rx;
static SstAnimSender anim_tx;
static SstAnimNative random_native(FuzzRng *r, const SstEnemyAnim *like) {
    SstAnimNative n = {.state = like ? like->state : r32(r), .clip = like ? like->clip : r32(r),
                       .mode = like ? like->mode : (uint8_t)fuzz_below(r, 6),
                       .frame = like ? like->frame + rfloat(r, 4) : rfloat(r, 60), .length = like ? like->length : rfloat(r, 60),
                       .rate = fuzz_chance(r, 50) ? 1.f : rfloat(r, 2)};
    if (fuzz_chance(r, 20)) n.state = r32(r);
    if (fuzz_chance(r, 20)) n.clip = r32(r);
    if (fuzz_chance(r, 15)) n.mode = (uint8_t)r32(r);
    if (fuzz_chance(r, 20)) n.frame = rfloat(r, 1e5f);
    if (fuzz_chance(r, 20)) n.length = rfloat(r, 1e5f);
    return n;
}
static void anim_case(FuzzRng *r) {
    uint64_t now = tick_clock(r);
    uint64_t key = sst_world_enemy_key(0x16d, 15, 123);
    if (fuzz_chance(r, 3) || !anim_rx.owner) {
        SstAnimPolicy policy = (SstAnimPolicy)fuzz_below(r, 3);
        memset(&anim_rx, 0, sizeof anim_rx);
        anim_rx.policy = policy; anim_rx.latency_ms = fuzz_below(r, 400);
        sst_anim_begin_at(&anim_rx, &area, 1, 2, now);
        sst_anim_observe(&anim_rx, key, 77, 0x16d);
    }
    SstEnemyAnim a = {.scene = area, .key = key, .sequence = (uint32_t)(now / 10), .profile = 0x16d, .from = 2,
                      .state = 0x51, .clip = 0x1000 + fuzz_below(r, 3), .state_serial = (uint8_t)fuzz_below(r, 3),
                      .clip_serial = (uint8_t)fuzz_below(r, 3), .mode = (uint8_t)fuzz_below(r, 4),
                      .frame = (float)fuzz_below(r, 60), .length = 60, .speed = 30, .rate = 1.f};
    // Through the real codec, mutated, so the follower sees exactly what a decoder can deliver.
    uint8_t body[SST_ANIM_WIRE_MAX + 64]; size_t n = sst_anim_encode(&a, body, sizeof body);
    if (!n) FUZZ_FAIL("anim: seed did not encode");
    if (fuzz_chance(r, 50)) n = fuzz_mutate(r, body, n, sizeof body);
    uint8_t *exact = fuzz_exact(body, n);
    SstEnemyAnim got; bool decoded = sst_anim_decode(exact, n, &got);
    free(exact);
    if (decoded) {
        got.from = fuzz_chance(r, 85) ? 2 : r16(r);
        got.presence_generation = fuzz_below(r, 2);
        got.received_ms = now;
        targets[T_ANIM].tried++;
        if (sst_anim_receive(&anim_rx, &got, now)) targets[T_ANIM].accepted++;
        sink += sst_anim_predict(&got, fuzz_below(r, 2000));
    }
    unsigned steps = 1 + fuzz_below(r, 4);
    for (unsigned i = 0; i < steps; i++) {
        SstAnimNative native = random_native(r, decoded && fuzz_chance(r, 70) ? &got : NULL);
        uint32_t instance = fuzz_chance(r, 90) ? 77 : r32(r);
        now = tick_clock(r);
        SstAnimCommand c = sst_anim_steer(&anim_rx, key, instance, &native, now);
        if (c.action != SST_ANIM_NONE && c.action != SST_ANIM_KEEP) reach.steer_active++;
        if (c.action != SST_ANIM_NONE && (!isfinite(c.frame) || !isfinite(c.blend)))
            FUZZ_FAIL("anim: steer command with non-finite frame/blend");
        float out;
        if (sst_anim_frame_to_write(&c, &native, &out)) {
            reach.frame_write++;
            if (!isfinite(out) || out < 0 || out > native.length) FUZZ_FAIL("anim: frame_to_write %f outside clip", out);
        }
        if (sst_anim_rate_to_write(&anim_rx, key, instance, &c, &native, fuzz_chance(r, 70) ? 1.f : rfloat(r, 2), now, &out) &&
            (reach.rate_write++, !isfinite(out) || out <= 0)) FUZZ_FAIL("anim: rate_to_write %f", out);
        if (fuzz_chance(r, 5)) sst_anim_rate_unapply(&anim_rx, key, instance, now);
        sink += sst_anim_frame_error(rfloat(r, 60), rfloat(r, 60), rfloat(r, 60), fuzz_chance(r, 50));
    }
}
static void anim_send_case(FuzzRng *r) {
    uint64_t now = tick_clock(r);
    if (fuzz_chance(r, 3) || !anim_tx.load) { memset(&anim_tx, 0, sizeof anim_tx); sst_anim_sender_begin(&anim_tx, &area, 1); }
    if (fuzz_chance(r, 3)) sst_anim_sender_pause(&anim_tx);
    uint64_t key = fuzz_chance(r, 80) ? sst_world_enemy_key(0x16d, (uint16_t)fuzz_below(r, 4), 123) : fuzz_next(r);
    uint16_t profile = fuzz_chance(r, 85) ? 0x16d : r16(r);
    SstAnimNative native = random_native(r, NULL);
    if (fuzz_chance(r, 60)) { native.clip = 0x1000; native.length = 60; native.frame = (float)fuzz_below(r, 61); native.mode = 0; }
    SstEnemyAnim out;
    targets[T_ANIM_SEND].tried++;
    if (sst_anim_sender_observe(&anim_tx, key, fuzz_chance(r, 90) ? 5 : r32(r), profile, &native, now, &out)) {
        targets[T_ANIM_SEND].accepted++;
        out.scene = area; out.from = 1; // the net layer stamps these before sending
        uint8_t body[SST_ANIM_WIRE_MAX];
        if (!sst_anim_valid(&out) || !sst_anim_encode(&out, body, sizeof body))
            FUZZ_FAIL("anim: sender produced an unsendable sample (clip %u frame %f length %f speed %f rate %f)",
                      out.clip, out.frame, out.length, out.speed, out.rate);
    }
}

// ---- motion: reconcile native positions (memory reads, may be garbage) with targets, and the
// follower track under a clock that stalls or runs backwards (fuzz_net_test uses a real clock).
static SstMotionState motion_rx;
static void motion_case(FuzzRng *r) {
    uint64_t now = tick_clock(r), key = sst_world_enemy_key(0x16d, 15, 123);
    if (fuzz_chance(r, 3) || !motion_rx.owner) sst_motion_begin_at(&motion_rx, &area, 1, 2, now);
    float spawn[3] = {100, 0, -100}; int16_t spawn_rot[3] = {0, 0, 0};
    if (fuzz_chance(r, 20)) for (int i = 0; i < 3; i++) spawn[i] = rfloat(r, 5000);
    sst_motion_observe_at(&motion_rx, key, 77, 0x16d, spawn, spawn_rot);
    static uint32_t motion_sequence;
    SstEnemyMotion m = {.scene = area, .key = key, .sequence = ++motion_sequence, .profile = 0x16d, .from = 2,
                        .pos = {100 + rfloat(r, 50), rfloat(r, 10), -100 + rfloat(r, 50)},
                        .velocity = {rfloat(r, 300), rfloat(r, 30), rfloat(r, 300)},
                        .rot = {(int16_t)r16(r), (int16_t)r16(r), (int16_t)r16(r)}, .received_ms = now};
    if (fuzz_chance(r, 10)) m.sequence = r32(r);
    if (fuzz_chance(r, 10)) m.from = r16(r);
    if (fuzz_chance(r, 5)) random_scene(r, &m.scene);
    bool sane = sst_motion_valid(&m);
    if (sst_motion_receive(&motion_rx, &m, now)) reach.motion_accepted++;
    float pos[3], vel[3]; int16_t rot[3];
    uint64_t at = fuzz_chance(r, 80) ? now + fuzz_below(r, 200) : now - fuzz_below(r, 2000);
    bool sampled = sst_motion_sample(&motion_rx, key, fuzz_chance(r, 90) ? 77 : r32(r), at, pos, rot, vel);
    if (sampled) reach.motion_sampled++;
    if (sampled && sane)
        for (int i = 0; i < 3; i++)
            if (!isfinite(pos[i]) || !isfinite(vel[i])) FUZZ_FAIL("motion: non-finite sample from valid input");
    float native[3], target[3], out[3];
    for (int i = 0; i < 3; i++) { native[i] = rfloat(r, 5000); target[i] = fuzz_chance(r, 50) ? native[i] + rfloat(r, 50) : rfloat(r, 5000); }
    targets[T_MOTION].tried++;
    SstMotionReconcile how = sst_motion_reconcile(native, target, out);
    sink += (float)how + out[0];
    bool finite = true;
    for (int i = 0; i < 3; i++) finite = finite && isfinite(native[i]) && isfinite(target[i]);
    if (finite) targets[T_MOTION].accepted++;
    sink += (float)sst_motion_eligible((uint8_t)r32(r), r16(r), fuzz_next(r) % 100000, fuzz_next(r) % 100000);
}

// ---- props: the sender-side ledger, fed host REVOKEs decoded from mutated bytes.
static SstPropLocal ledger;
static SstProp prop_sample(FuzzRng *r, SstPropPhase phase, uint32_t sequence) {
    SstProp p = {.scene = area, .key = {.placed_id = (uint16_t)(9 + fuzz_below(r, 3)), .profile = SST_PROP_PROFILE,
                                         .room = area.room, .layer = area.layer},
                 .sequence = sequence, .pose_tick = 100, .phase = phase, .matrix = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}};
    if (phase == SST_PROP_THROW) p.velocity[1] = 300;
    if (phase == SST_PROP_REVOKE) p.holder = (uint16_t)(1 + fuzz_below(r, 3));
    return p;
}
static void props_case(FuzzRng *r) {
    if (fuzz_chance(r, 3) || !ledger.initialized) sst_prop_local_reset(&ledger);
    static uint32_t sequence = 1;
    unsigned ops = 1 + fuzz_below(r, 12);
    for (unsigned i = 0; i < ops; i++) {
        switch (fuzz_below(r, 6)) {
        case 0: case 1: {
            static const SstPropPhase phases[] = {SST_PROP_CARRY, SST_PROP_PLACE, SST_PROP_THROW, SST_PROP_BREAK, SST_PROP_DROP};
            SstProp p = prop_sample(r, phases[fuzz_below(r, 5)], sequence++);
            if (fuzz_chance(r, 25)) { // native reads: garbage transforms, ids and phases
                for (int k = 0; k < 12; k++) if (fuzz_chance(r, 20)) p.matrix[k] = rfloat(r, 1e5f);
                for (int k = 0; k < 3; k++) {
                    if (fuzz_chance(r, 20)) p.pos[k] = rfloat(r, 1e5f);
                    if (fuzz_chance(r, 20)) p.origin[k] = rfloat(r, 1e5f);
                    if (fuzz_chance(r, 20)) p.velocity[k] = rfloat(r, 1e4f);
                }
                if (fuzz_chance(r, 20)) p.key.profile = r16(r);
                if (fuzz_chance(r, 20)) p.key.params = r32(r);
                if (fuzz_chance(r, 20)) p.key.placed_id = r16(r);
                if (fuzz_chance(r, 10)) p.phase = (SstPropPhase)fuzz_below(r, 9);
                if (fuzz_chance(r, 10)) random_scene(r, &p.scene);
            }
            if (!sst_prop_local_outgoing(&ledger, &p)) reach.outgoing_refused++;
            SstPropAdapter adapter; uint32_t params = r32(r); uint16_t profile = fuzz_chance(r, 50) ? p.key.profile : r16(r);
            if (sst_prop_adapter(profile, params, &adapter) && !sst_prop_profile_allowed(profile, params))
                FUZZ_FAIL("props: adapter for a disallowed profile 0x%x", profile);
            static SstPropDefeat defeat;
            uint16_t max_health = (uint16_t)(fuzz_below(r, 3) * 12);
            (void)sst_prop_defeat_step(&defeat, fuzz_chance(r, 90), (uint16_t)fuzz_below(r, max_health + 2u), max_health);
            if (defeat.defeated && (sst_prop_defeat_allows(&defeat, SST_PROP_CARRY) || sst_prop_defeat_allows(&defeat, SST_PROP_THROW)))
                FUZZ_FAIL("props: CARRY/THROW allowed while defeated");
            break;
        }
        case 2: case 3: {
            SstProp e = prop_sample(r, SST_PROP_REVOKE, fuzz_chance(r, 70) ? sequence - fuzz_below(r, 4) : r32(r));
            uint8_t body[SST_PROP_EVENT_WIRE_MAX + 64]; size_t n = sst_prop_event_encode(&e, body, sizeof body);
            if (!n) FUZZ_FAIL("props: revoke seed did not encode");
            if (fuzz_chance(r, 40)) n = fuzz_mutate(r, body, n, sizeof body);
            uint8_t *exact = fuzz_exact(body, n); SstProp got;
            bool ok = sst_prop_event_decode(exact, n, &got);
            free(exact);
            if (!ok) break;
            got.from = 0;
            targets[T_PROPS].tried++;
            if (sst_prop_local_revoke(&ledger, &got, (uint16_t)(fuzz_chance(r, 80) ? 1 : r16(r)))) targets[T_PROPS].accepted++;
            break;
        }
        default: {
            SstProp drops[SST_PROP_LOCAL + 1];
            size_t cap = fuzz_below(r, SST_PROP_LOCAL + 2), got;
            for (size_t k = 0; k < cap; k++) drops[k].phase = (SstPropPhase)0;
            if (fuzz_chance(r, 50)) { SstScene next; random_scene(r, &next); got = sst_prop_local_leave(&ledger, &next, drops, cap); }
            else got = sst_prop_local_release(&ledger, drops, cap);
            if (got > cap) FUZZ_FAIL("props: %zu drops into capacity %zu", got, cap);
            reach.drops += (unsigned)got;
            for (size_t k = 0; k < got; k++)
                if (drops[k].phase != SST_PROP_DROP || !sst_prop_event_valid(&drops[k]))
                    FUZZ_FAIL("props: emitted an invalid DROP");
            break;
        }
        }
    }
}

// ---- pose playout: hostile ticks (wrap, duplicates, far jumps), poses and receipt clocks.
static SstPoseBuffer pose_buffer;
static uint32_t pose_tick = 1000;
static double pose_ms = 1000;
static bool pose_finite_inputs = true;
static void pose_case(FuzzRng *r) {
    if (fuzz_chance(r, 2)) { sst_pose_buffer_reset(&pose_buffer); pose_finite_inputs = true; }
    if (fuzz_chance(r, 5)) {
        float length = fuzz_chance(r, 50) ? 60.f : rfloat(r, 1e5f);
        sst_pose_buffer_animation(&pose_buffer, (uint16_t)fuzz_below(r, 4), length, fuzz_chance(r, 50));
    }
    unsigned pushes = fuzz_below(r, 6);
    for (unsigned i = 0; i < pushes; i++) {
        switch (fuzz_below(r, 10)) {
        case 0: pose_tick = r32(r); break;
        case 1: pose_tick -= fuzz_below(r, 80); break;
        case 2: break; // duplicate
        default: pose_tick += 1 + fuzz_below(r, 3); break;
        }
        switch (fuzz_below(r, 12)) {
        case 0: pose_ms = rfloat(r, 1e6f); break;
        case 1: pose_ms -= fuzz_below(r, 100); break;
        case 2: pose_ms += 1500; break;
        default: pose_ms += fuzz_below(r, 70); break;
        }
        SstPose p = {.tick = pose_tick, .anim_id = (uint16_t)fuzz_below(r, 4), .anim_frame = (float)fuzz_below(r, 70),
                     .health = 24, .max_health = 24, .equip_flags = (uint8_t)fuzz_below(r, 4)};
        for (int k = 0; k < 3; k++) { p.pos[k] = (float)fuzz_below(r, 2000) - 1000; p.rot[k] = (int16_t)r16(r); }
        if (fuzz_chance(r, 10)) { // wire values a validator may still pass: huge/NaN floats
            p.pos[fuzz_below(r, 3)] = rfloat(r, 1e6f); p.anim_frame = rfloat(r, 100);
        }
        for (int k = 0; k < 3; k++) if (!isfinite(p.pos[k]) || fabsf(p.pos[k]) > 1e6f) pose_finite_inputs = false;
        if (!isfinite(p.anim_frame) || fabsf(p.anim_frame) > 1e6f) pose_finite_inputs = false;
        sst_pose_buffer_push(&pose_buffer, &p, pose_ms);
        targets[T_POSE].tried++;
    }
    if (pose_buffer.count < 0 || pose_buffer.count > SST_POSE_RING || pose_buffer.head < 0 || pose_buffer.head >= SST_POSE_RING)
        FUZZ_FAIL("pose: ring count %d head %d", pose_buffer.count, pose_buffer.head);
    double at = fuzz_chance(r, 90) ? pose_ms + (double)fuzz_below(r, 200) - 50 : (double)rfloat(r, 1e6f);
    SstPose out;
    if (sst_pose_buffer_sample(&pose_buffer, at, &out)) {
        targets[T_POSE].accepted++;
        if (pose_finite_inputs) {
            for (int k = 0; k < 3; k++)
                if (!isfinite(out.pos[k])) FUZZ_FAIL("pose: non-finite position from finite input");
            if (!isfinite(out.anim_frame)) FUZZ_FAIL("pose: non-finite frame from finite input");
        }
        if (!isfinite(pose_buffer.clock_tick) || !isfinite(pose_buffer.delay_ticks) || !isfinite(pose_buffer.jitter_ms) ||
            !(pose_buffer.source_period_ms > 0))
            FUZZ_FAIL("pose: playout clock state not finite");
    }
}

// ---- teleport: hostile peer records and native acknowledgements.
static SstTeleport teleport;
static SstPlayer tele_peer;
static void teleport_case(FuzzRng *r) {
    uint64_t now = tick_clock(r);
    if (fuzz_chance(r, 10) || !tele_peer.id) {
        memset(&tele_peer, 0, sizeof tele_peer);
        tele_peer.active = true; tele_peer.id = 2; tele_peer.presence_generation = 5; tele_peer.scene = area;
        tele_peer.has_pose = true; tele_peer.udp_scene = 9;
        tele_peer.pose = (SstPose){.tick = 10, .pos = {1, 2, 3}, .health = 24, .max_health = 24};
        snprintf(tele_peer.team, sizeof tele_peer.team, "team");
    }
    tele_peer.pose_time_ms = fuzz_chance(r, 80) ? now : now - fuzz_below(r, 10000);
    if (fuzz_chance(r, 15)) random_scene(r, &tele_peer.scene);
    if (fuzz_chance(r, 10)) tele_peer.pose.pos[fuzz_below(r, 3)] = rfloat(r, 1e6f);
    if (fuzz_chance(r, 10)) tele_peer.pose.anim_frame = rfloat(r, 100);
    if (fuzz_chance(r, 10)) { tele_peer.pose.health = r16(r); tele_peer.pose.max_health = r16(r); }
    if (fuzz_chance(r, 5)) tele_peer.presence_generation = r32(r);
    if (fuzz_chance(r, 5)) tele_peer.udp_scene = r32(r);
    if (fuzz_chance(r, 5)) tele_peer.active = !tele_peer.active;
    if (fuzz_chance(r, 5)) tele_peer.has_pose = !tele_peer.has_pose;
    uint32_t gen = fuzz_chance(r, 90) ? 3 : r32(r);
    if (!teleport.active && fuzz_chance(r, 50)) (void)sst_teleport_begin(&teleport, &tele_peer, gen, now);
    SstScene local = area; if (fuzz_chance(r, 30)) random_scene(r, &local);
    targets[T_TELEPORT].tried++;
    SstTeleportDecision d = sst_teleport_step(&teleport, fuzz_chance(r, 95) ? &tele_peer : NULL, gen, &local,
                                              fuzz_chance(r, 80), fuzz_chance(r, 80) ? 40 : r32(r), now);
    if (d.action == SST_TELEPORT_PLACE) {
        targets[T_TELEPORT].accepted++;
        for (int k = 0; k < 3; k++)
            if (!isfinite(d.pose.pos[k]) || fabsf(d.pose.pos[k]) > 1e6f) FUZZ_FAIL("teleport: PLACE at a non-finite/huge position");
        if (fuzz_chance(r, 70)) (void)sst_teleport_complete(&teleport, fuzz_chance(r, 90) ? d.nonce : r32(r));
    } else if (d.action == SST_TELEPORT_LOAD_AREA) {
        if (!memchr(d.scene.stage, 0, sizeof d.scene.stage)) FUZZ_FAIL("teleport: LOAD_AREA stage unterminated");
        if (fuzz_chance(r, 70)) (void)sst_teleport_load_accepted(&teleport, fuzz_chance(r, 90) ? d.nonce : r32(r), 40);
    }
    if (fuzz_chance(r, 3)) sst_teleport_cancel(&teleport, (SstTeleportReason)fuzz_below(r, 40));
    if (fuzz_chance(r, 2)) sst_teleport_reset(&teleport);
    // Every name table with out-of-range values.
    const char *texts[] = {sst_teleport_reason_text((SstTeleportReason)r32(r)),
                           sst_world_catchup_text((SstCatchupStatus)r32(r)), sst_netdiag_failure_name(r32(r))};
    for (int k = 0; k < 3; k++) if (!texts[k]) FUZZ_FAIL("name table returned NULL");
}

// ---- roster-derived decisions: motion owner election and catch-up status from hostile peer records.
static void roster_case(FuzzRng *r) {
    uint64_t now = tick_clock(r);
    SstPlayer players[SST_MAX_PLAYERS]; memset(players, 0, sizeof players);
    int count = (int)fuzz_below(r, SST_MAX_PLAYERS + 1);
    for (int i = 0; i < count; i++) {
        SstPlayer *p = &players[i];
        p->active = fuzz_chance(r, 90); p->id = fuzz_chance(r, 80) ? (uint16_t)(2 + fuzz_below(r, 6)) : r16(r);
        p->presence_generation = r32(r); p->scene = area; if (fuzz_chance(r, 20)) random_scene(r, &p->scene);
        snprintf(p->team, sizeof p->team, "%s", fuzz_chance(r, 85) ? "team" : "other");
        p->has_pose = fuzz_chance(r, 90);
        p->pose_time_ms = now - (fuzz_chance(r, 80) ? fuzz_below(r, 1000) : fuzz_below(r, 100000));
        p->pose = (SstPose){.tick = r32(r), .pos = {1, 2, 3}, .health = (uint16_t)fuzz_below(r, 30), .max_health = 24,
                            .equip_flags = fuzz_chance(r, 70) ? 0x20 : (uint8_t)r32(r)};
        if (fuzz_chance(r, 10)) { p->pose.pos[fuzz_below(r, 3)] = rfloat(r, 1e6f); p->pose.anim_frame = rfloat(r, 100); }
        if (fuzz_chance(r, 10)) { p->pose.health = r16(r); p->pose.max_health = r16(r); }
    }
    uint16_t mine = fuzz_chance(r, 90) ? 1 : r16(r);
    SstScene here = area; if (fuzz_chance(r, 10)) random_scene(r, &here);
    uint16_t owner = fuzz_chance(r, 50) ? sst_motion_owner(mine, fuzz_chance(r, 80), &here, "team", players, count, now)
                                        : sst_motion_owner_sticky(mine, fuzz_chance(r, 80), &here, "team", players, count, now,
                                                                  fuzz_chance(r, 50) ? players[0].id : r16(r));
    targets[T_ROSTER].tried++;
    if (owner && owner != mine) {
        bool found = false;
        for (int i = 0; i < count; i++)
            if (players[i].active && players[i].id == owner && !strcmp(players[i].team, "team") &&
                sst_world_same_area(&players[i].scene, &here)) found = true;
        if (!found) FUZZ_FAIL("roster: motion owner %u is not an active same-team, same-area player", owner);
        targets[T_ROSTER].accepted++;
    }
    for (int i = 0; i < count; i++) {
        SstCatchupStatus st = sst_world_catchup_status(&players[i], "team", now);
        if (sst_world_catchup_allowed(&players[i], "team", now) != (st == SST_CATCHUP_READY)) FUZZ_FAIL("roster: catch-up verdicts disagree");
        if (st == SST_CATCHUP_READY && strcmp(players[i].team, "team")) FUZZ_FAIL("roster: catch-up from another team");
        sink += (float)sst_world_catchup_request_allowed(&players[i], "team") + (float)strlen(sst_world_catchup_text(st));
    }
    SstRecovery pending = (SstRecovery)fuzz_below(r, 4); uint16_t target = r16(r);
    (void)sst_world_merge_request(&pending, &target, (SstRecovery)fuzz_below(r, 5), r16(r));
    SstScene other; random_scene(r, &other);
    sink += (float)(sst_world_scene_reprime(&here, r32(r), &other, r32(r)) + sst_world_title_scene(&other) +
                    sst_world_boss_actor(r16(r), (uint8_t)r32(r), (uint8_t)r32(r)));
}

int main(int argc, char **argv) {
    uint64_t seed_value = argc > 1 ? strtoull(argv[1], NULL, 0) : 0x5375737432303237ull;
    unsigned cases = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : 120000;
    alarm(120); // a hang fails the test instead of stalling make test
    FuzzRng r = {seed_value};
    sst_anim_configure(true); sst_motion_configure(true);
    sst_pose_buffer_reset(&pose_buffer); sst_prop_local_reset(&ledger); sst_teleport_reset(&teleport);
    for (unsigned i = 0; i < cases; i++) {
        switch (i % T_COUNT) {
        case T_FLAGS: flags_case(&r); break;
        case T_WORLD: world_case(&r); break;
        case T_CHEST: chest_case(&r); break;
        case T_ENEMY: enemy_case(&r); break;
        case T_ANIM: anim_case(&r); break;
        case T_ANIM_SEND: anim_send_case(&r); break;
        case T_MOTION: motion_case(&r); break;
        case T_PROPS: props_case(&r); break;
        case T_POSE: pose_case(&r); break;
        case T_TELEPORT: teleport_case(&r); break;
        default: roster_case(&r); break;
        }
    }
    for (int k = 0; k < 3; k++) { free(flag_live[k]); free(flag_mask[k]); }
    int bad = 0;
    fprintf(stderr, "fuzz_state seed=0x%llx cases=%u\n", (unsigned long long)seed_value, cases);
    for (int t = 0; t < T_COUNT; t++) {
        fprintf(stderr, "  %-10s tried %7u accepted %7u\n", targets[t].name, targets[t].tried, targets[t].accepted);
        if (!targets[t].accepted || targets[t].accepted == targets[t].tried) bad = 1;
    }
    fprintf(stderr, "  reach: steer %u frame %u rate %u motion %u/%u inbox %u enemy sends %u drops %u refused %u\n",
            reach.steer_active, reach.frame_write, reach.rate_write, reach.motion_accepted, reach.motion_sampled,
            reach.inbox_pushed, reach.enemy_sent, reach.drops, reach.outgoing_refused);
    if (!reach.steer_active || !reach.frame_write || !reach.rate_write || !reach.motion_accepted || !reach.motion_sampled ||
        !reach.inbox_pushed || !reach.enemy_sent || !reach.drops || !reach.outgoing_refused) bad = 1;
    if (bad) FUZZ_FAIL("a target never accepted or never rejected input, or a deep path was never reached (vacuous fuzz)");
    fprintf(stderr, "fuzz_state OK\n");
    return 0;
}
