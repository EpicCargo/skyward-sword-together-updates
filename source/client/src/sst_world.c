#include "sst_world.h"
#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "sst_story_policy.inc"

bool sst_world_song(unsigned item) { return item>=186 && item<=193; }
bool sst_world_boolean_definition(uint8_t word, uint8_t sw, unsigned words) {
    return word < words && (sw & 15) == 0; // low nibble is width minus one
}
static uint8_t story_trial[(1202 + 7) / 8]; // set once at start-up, before the bridge runs
static bool story_encounter(unsigned b) {
    return b == 5 || b == 7 || b == 11 || b == 13 || b == 15 || b == 136 || b == 288 || b == 775;
}
unsigned sst_world_story_trial(const char *list) {
    uint8_t next[sizeof story_trial] = {0}; unsigned count = 0;
    memset(story_trial, 0, sizeof story_trial);
    if (!list || !*list) return 0;
    for (const char *p = list;;) {
        unsigned id = 0, digits = 0;
        for (; *p >= '0' && *p <= '9' && digits < 5; p++, digits++) id = id * 10 + (unsigned)(*p - '0');
        if (!digits || id >= 1202 || count == 16 || sst_chest_quest_reserved(id) ||
            sst_chest_trial_reserved(id) || story_encounter(id)) return 0;
        next[id / 8] |= (uint8_t)(1u << (id % 8)); count++;
        if (!*p) break;
        if (*p++ != ',') return 0;
    }
    memcpy(story_trial, next, sizeof story_trial);
    return count;
}
// "Collected" flags of carried quest items and the completion flags that release them. The
// completion flags reach every player (shared, or set by the 477 crystal-pack transaction).
static const struct { uint16_t collected, done[SST_QUEST_HOLD_DONE]; } quest_holds[] = {
    {324, {325, 661}}, // windmill propeller -> windmill repaired
    {476, {477, 0}},   // Beedle's insect cage -> cage handed over (personal crystal pack)
    {677, {187, 0}},   // water basin -> big frog watered
    {750, {21, 462}},  // Life Tree seedling dug -> Thunder Dragon healed with the fruit
    {794, {21, 462}},  // Life Tree grown cutscene (after planting; fruit to pick) -> the same dragon step
};
static uint8_t quest_hold_on; // bit per quest_holds row; zero (off) by default
static uint8_t quest_held;    // bit per quest_holds row waiting for completion now; guarded by mu
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static unsigned quest_hold_parse(const char *list) {
    enum { ROWS = sizeof quest_holds / sizeof *quest_holds };
    uint8_t next = 0; unsigned count = 0;
    quest_hold_on = 0;
    if (!list || !*list) return 0;
    if (!strcmp(list, "all")) { quest_hold_on = (1u << ROWS) - 1; return ROWS; }
    for (const char *p = list;;) {
        unsigned id = 0, digits = 0, row = 0;
        for (; *p >= '0' && *p <= '9' && digits < 5; p++, digits++) id = id * 10 + (unsigned)(*p - '0');
        while (row < ROWS && quest_holds[row].collected != id) row++;
        if (!digits || row == ROWS || (next & (1u << row))) return 0;
        next |= (uint8_t)(1u << row); count++;
        if (!*p) break;
        if (*p++ != ',') return 0;
    }
    // Rows 3 and 4 (Life Tree 750, 794) go together: 750 alone would send 794 while 750 waits.
    if (!(next & (1u << 3)) != !(next & (1u << 4))) return 0;
    quest_hold_on = next;
    return count;
}
unsigned sst_world_quest_hold(const char *list) {
    unsigned count = quest_hold_parse(list);
    pthread_mutex_lock(&mu); quest_held &= quest_hold_on; pthread_mutex_unlock(&mu); // rows no longer held
    return count;
}
unsigned sst_world_quest_release(unsigned id, unsigned slot) {
    if (slot >= SST_QUEST_HOLD_DONE || !quest_hold_on) return 0; // off by default: the per-flag walk asks for every ID
    for (unsigned row = 0; row < sizeof quest_holds / sizeof *quest_holds; row++)
        if (quest_holds[row].collected == id) return quest_hold_on & (1u << row) ? quest_holds[row].done[slot] : 0;
    return 0;
}
bool sst_world_quest_held(unsigned id, bool held) {
    unsigned row = 0;
    while (row < sizeof quest_holds / sizeof *quest_holds && quest_holds[row].collected != id) row++;
    if (row == sizeof quest_holds / sizeof *quest_holds || !(quest_hold_on & (1u << row))) return false;
    uint8_t bit = (uint8_t)(1u << row);
    pthread_mutex_lock(&mu);
    bool was = quest_held & bit;
    quest_held = held ? quest_held | bit : quest_held & (uint8_t)~bit;
    pthread_mutex_unlock(&mu);
    return held && !was;
}
unsigned sst_world_quest_held_count(void) {
    pthread_mutex_lock(&mu);
    unsigned n = 0;
    for (uint8_t bits = quest_held & quest_hold_on; bits; bits &= (uint8_t)(bits - 1)) n++;
    pthread_mutex_unlock(&mu);
    return n;
}
// Opt-in Gate of Time group (SST_SHARE_GATE=1): 340 raised, 132 second Imprisoned beaten, 341 opened.
static uint8_t story_gate[(1202 + 7) / 8]; // set once at start-up, before the bridge runs; zero = off
static bool gate_id(unsigned b) { return b == 132 || b == 340 || b == 341; }
static bool world_known(const SstWorld *w, unsigned b) { return w->known[SST_WORLD_STORY][b / 8] & (1u << (b % 8)); }
bool sst_world_share_gate(const char *value) {
    bool on = value && !strcmp(value, "1");
    memset(story_gate, 0, sizeof story_gate);
    if (on) for (unsigned b = 0; b < 1202; b++) if (gate_id(b)) story_gate[b / 8] |= (uint8_t)(1u << (b % 8));
    return on;
}
// Endgame temple pair (always shared): 345/342 are set by the scene after the statue falls, which a
// receiver of 17/484 never plays; 342 picks the Sealed Temple's last layer, so it waits for 341.
static bool temple_pair(unsigned b) { return b == 342 || b == 345; }
// Layer-selecting flags audit (docs/world-sync.md, 2026-12-16), always shared: 36 (Fi / Hero's
// Tunic; Skyloft layer 4, Sky layer 2) is set only by the statue scene after the sword pull, and the
// pedestal reads 3, so a receiver of 3 never plays it. It waits for the receiver's own Wing
// Ceremony (39), so a player still before the ceremony keeps the race layers.
static unsigned layer_hold(unsigned b) { return b == 36 ? 39 : 0; }
// Event self-skip audit (docs/world-sync.md, 2026-12-16), always shared: B301's only loadzone to
// Nayru's flame (ScChang 0xFC12) is disabled by 583, and that scene alone sets 15 (Beat Sandship).
// A teammate's 583 waits for the receiver's own 15; the White Sword travels as a sword tier.
// The Flooded Great Tree's ScChangs 0xFC49/0xFC4B to the Water Dragon's scene are disabled by 80,
// and that scene alone sets 82 (tadtone music scroll, local). A teammate's 80 waits for the
// receiver's own 82, or for 18 (all tadtones collected) set here: nothing is left to collect.
static unsigned scene_hold(unsigned b) { return b == 583 ? 15 : b == 80 ? 82 : 0; }
// A shared story flag set in this save: known (learned or received) and no longer pending.
static bool set_here(const SstWorld *w, unsigned b) {
    return world_known(w, b) && !(w->pending[SST_WORLD_STORY][b / 8] & (1u << (b % 8)));
}
// 36 also lands once the ceremony can no longer load here: F000 picks 17 (8/9), 22 (6/7) or, with
// SST_SHARE_GATE, 132 (4/5) above 27 (ceremony day, 3), and neither the ceremony (39) nor the race
// exists on those layers. Without 36 the Sky stays on 3 and both first-dive setters (198: F020
// layer 2, F000 layer 4) are gone: a fresh save joining a team past Sky Keep could never dive
// (client/tests/joiner_deadlock_test.c).
static bool ceremony_gone(const SstWorld *w) { return set_here(w, 17) || set_here(w, 22) || set_here(w, 132); }
// Levias pair (always shared): 200 is set only by Levias' first talk, which is unreachable once 19
// or 369 is set. It ranks above 132 and 341 in the Sealed Grounds/Temple tables, so it waits for
// the gate (341, or the closed-gate layer is skipped) and Imprisoned 2 (132, or its fight is) in
// this save, and for 19/369. 368 (soup delivered) follows 200, never alone.
unsigned sst_world_held_until(unsigned k, unsigned b) {
    if (k != SST_WORLD_STORY) return 0;
    if (temple_pair(b) || b == 200) return 341;
    if (b == 368) return 200;
    if (layer_hold(b)) return layer_hold(b);
    if (scene_hold(b)) return scene_hold(b);
    return b == 340 || b == 341 ? 132 : 0;
}
unsigned sst_world_held_also(unsigned k, unsigned b) {
    return k == SST_WORLD_STORY && b == 200 ? 132 : 0;
}
bool sst_world_gate_held(const SstWorld *w, unsigned k, unsigned b, bool own_prereq) {
    if (k == SST_WORLD_STORY && temple_pair(b)) return !own_prereq; // the gate is open in this save
    if (k == SST_WORLD_STORY && layer_hold(b)) return !own_prereq && !ceremony_gone(w); // done, or unplayable
    if (k == SST_WORLD_STORY && b == 200) return !own_prereq || !(world_known(w, 19) || world_known(w, 369));
    if (k == SST_WORLD_STORY && b == 368) return !own_prereq;
    if (k == SST_WORLD_STORY && b == 80) return !own_prereq && !set_here(w, 18); // scroll scene played, or done
    if (k == SST_WORLD_STORY && scene_hold(b)) return !own_prereq; // the flame scene is done here
    if (k != SST_WORLD_STORY || b >= 1202 || !(story_gate[b / 8] & (1u << (b % 8)))) return false;
    if (!world_known(w, 340)) return true;  // nothing lands before the raise is known
    return b != 132 && !own_prereq;        // 340 and 341 follow 132 into this save
}
bool sst_world_apply_held(unsigned k, bool normal_inventory) {
    return k == SST_WORLD_STORY && !normal_inventory;
}
bool sst_world_flag_allowed(unsigned k, unsigned b) {
    // Pure terms: the bitmap first, so the reserved-ID switches run only for policy-shared IDs.
    if (k == SST_WORLD_STORY) return b < 1202 && ((story_policy[b / 8] | story_trial[b / 8] | story_gate[b / 8]) & (1u << (b % 8))) &&
        !sst_chest_quest_reserved(b) && !sst_chest_trial_reserved(b);
    if (k == SST_WORLD_ITEM) {
        if (b >= 510) return false;
        if (sst_world_song(b)) return true;
        if (sst_chest_tool_gift(b)) return true;
        // Permanent equipment only. Pouch contents, bottles, materials, ammo, currency and counters
        // need item-grant transactions, and must never be treated as boolean ownership.
        switch (b) {
        case 9: case 10: case 11: case 12: case 13: case 14: case 15: case 16:
        case 56: case 68:
        case 95: case 96: case 97: case 98: case 99:
        case 112:
        case 138: case 177: case 178: case 179:
            return true;
        default: return false;
        }
    }
    // Only changes observed outside encounters enter the scene cache. Save-file snapshots are
    // deliberately not announced: a dungeon's scene table can also contain boss-room bits.
    // Sky Keep (table 20) stays per player: its sliding-room panel sets and clears door scene
    // flags from the player's own room layout, and only rises travel (docs/world-sync.md).
    // 18*128+0x55 is Tentalus' heart container collected flag; the container also stands on the
    // Sandship deck (D301, not a boss stage), so it would rise there and hide a receiver's own.
    if (k == SST_WORLD_SCENE)
        return b < SST_WORLD_BITS && b / 128 != 20 && b != 18 * 128 + 0x55 && !sst_chest_key_piece(SST_TBOX_CHESTS + b) &&
            !sst_chest_heart_pickup(SST_TBOX_CHESTS + b) &&
            !sst_chest_crystal_pickup(SST_TBOX_CHESTS + b) &&
            !sst_chest_saved_reward(SST_TBOX_CHESTS + b);
    // Dungeon items require their native reward transaction and receipt. Raw ownership copying
    // could otherwise grant a map/key while leaving its chest collectible. Kind 3 is reserved.
    return false;
}
bool sst_world_trial_stage(const char *s) {
    return !strcmp(s, "S000") || !strcmp(s, "S100") || !strcmp(s, "S200") || !strcmp(s, "S300");
}
bool sst_world_boss_stage(const char *s) {
    // B-prefixed arenas and scripted endgame areas. Overworld encounters are also detected by
    // their actors, so the ordinary Sealed Temple (F402) remains available for story progress.
    return s[0] == 'B' || !strcmp(s, "F403") || !strcmp(s, "F406");
}
bool sst_world_boss_profile(uint16_t p) {
    return (p >= 0xa5 && p <= 0xa9) || (p >= 0xb8 && p <= 0xba) ||
           (p >= 0xc3 && p <= 0xc5) || p == 0x147 || p == 0x14c || p == 0x14d ||
           (p >= 0x192 && p <= 0x198) || (p >= 0x19d && p <= 0x1a2) ||
           p == 0x167 || p == 0x168 || p == 0x171 || p == 0x18d || p == 0xab;
}
bool sst_world_boss_actor(uint16_t profile, uint8_t actor_room, uint8_t current_room) {
    // Some dungeons instantiate actors in multiple rooms. An unloaded room's miniboss must not
    // suspend ordinary co-op throughout the dungeon. Room -1 denotes a stage-wide actor.
    return sst_world_boss_profile(profile) && (actor_room == current_room || actor_room == 0xff);
}
bool sst_world_enemy_profile(uint16_t p) {
    switch (p) {
    case 0x14f: case 0x156: case 0x158: case 0x15a: case 0x15c:
    case 0x15f: case 0x162: case 0x163: case 0x164: case 0x166:
    case 0x169: case 0x16a: case 0x16d: case 0x16e: case 0x170:
    case 0x173: case 0x174: case 0x175: case 0x176: case 0x177:
    case 0x178: case 0x179: case 0x17a: case 0x17b: case 0x17c:
    case 0x17e: case 0x17f: case 0x180: case 0x181: case 0x182: case 0x184:
    case 0x185: case 0x186: case 0x187: case 0x188: case 0x18a:
    case 0x18b: case 0x18c: case 0x18e: case 0x190: return true;
    default: return false;
    }
}
bool sst_world_same_area(const SstScene *a, const SstScene *b) {
    return !strcmp(a->stage, b->stage) && a->room == b->room && a->layer == b->layer;
}
bool sst_world_title_scene(const SstScene *s) {
    return s && !strcmp(s->stage, "F000") && s->room == 0 &&
        ((s->layer == 28 && s->entrance == 48) || (s->layer == 26 && s->entrance == 55));
}
bool sst_world_scene_reprime(const SstScene *before, uint32_t before_load, const SstScene *now, uint32_t now_load) {
    return before_load != now_load || strcmp(before->stage, now->stage) || before->layer != now->layer;
}
SstFileEvent sst_world_file_epoch(SstFileEpoch *e, bool title, bool gameplay_ready) {
    if (title) {
        if (e->latched) return SST_FILE_KEEP;
        e->latched = true; return SST_FILE_TITLE;
    }
    if (e->latched && gameplay_ready) { e->latched = false; return SST_FILE_RELEASED; }
    return SST_FILE_KEEP;
}
SstBindState sst_save_bind_update(SstSaveBind *b, bool enabled, bool online, uint32_t join,
                                  bool file_known, uint32_t file) {
    if (!enabled) { memset(b, 0, sizeof *b); return SST_BIND_OFF; }
    if (join != b->join) { b->join = join; b->bound = b->paused = false; b->file = 0; }
    if (file_known) {
        if (!b->bound && online && file) { b->bound = true; b->file = file; }
        b->paused = b->bound && file != b->file;
    }
    return b->paused ? SST_BIND_PAUSED : b->bound ? SST_BIND_BOUND : SST_BIND_WAITING;
}
enum { SAVE_CHUNK = 32, SAVE_PROBES = 16, SAVE_PER_PROBE = 8, SAVE_CANDIDATES = 1 + SAVE_PROBES * SAVE_PER_PROBE };
static bool save_chunk_plain(const uint8_t *p) {
    for (unsigned i = 1; i < SAVE_CHUNK; i++) if (p[i] != p[0]) return false;
    return true;
}
uint32_t sst_save_locate(const uint8_t *mem, size_t n, const uint8_t *disk, size_t m,
                         unsigned min_percent, uint32_t prefer, unsigned *matched, unsigned *distinct) {
    if (matched) *matched = 0;
    if (distinct) *distinct = 0;
    if (!mem || !disk || n < SAVE_CHUNK || m < n || m - n >= UINT32_MAX - 1) return 0;
    size_t chunks = n / SAVE_CHUNK, bases[SAVE_CANDIDATES]; unsigned d = 0, count = 0;
    for (size_t c = 0; c < chunks; c++) d += !save_chunk_plain(mem + c * SAVE_CHUNK);
    if (distinct) *distinct = d;
    if (d < 8) return 0; // nothing that could tell two files apart
    if (prefer && prefer - 1 <= m - n) bases[count++] = prefer - 1;
    // Candidate positions: wherever a few evenly spread distinctive chunks occur on disk, in
    // ascending order, at most SAVE_PER_PROBE new ones per chunk. Only bases 0..m-n can hold the
    // whole file, so only that window is searched. A sparse save is mostly zero bytes: memchr
    // anchors on the chunk byte that is rarest on disk (any byte of a full match must match), not
    // on its first byte, which visits the same matches in the same order with far fewer memcmps.
    size_t histogram[256] = {0};
    for (size_t i = 0; i < m; i++) histogram[disk[i]]++;
    unsigned step = d > SAVE_PROBES ? d / SAVE_PROBES : 1, seen = 0, probes = 0;
    for (size_t c = 0; c < chunks && probes < SAVE_PROBES; c++) {
        const uint8_t *p = mem + c * SAVE_CHUNK; size_t off = c * SAVE_CHUNK; unsigned found = 0;
        if (save_chunk_plain(p) || seen++ % step) continue;
        probes++;
        unsigned j = 0;
        for (unsigned k = 1; k < SAVE_CHUNK; k++) if (histogram[p[k]] < histogram[p[j]]) j = k;
        // Bases off .. off + (m - n): the anchor byte of such a match lies in [first, last].
        const uint8_t *first = disk + off + j, *last = disk + off + (m - n) + j;
        for (const uint8_t *a = first; found < SAVE_PER_PROBE && a <= last &&
             (a = memchr(a, p[j], (size_t)(last - a) + 1)) != NULL; a++) {
            const uint8_t *q = a - j;
            if (memcmp(q, p, SAVE_CHUNK)) continue;
            size_t pos = (size_t)(q - disk);
            bool known = false;
            for (unsigned i = 0; i < count; i++) known |= bases[i] == pos - off;
            if (!known) { bases[count++] = pos - off; found++; }
        }
    }
    // Which chunks score: distinctive ones (a bitmap for files up to 64 KiB, else checked inline).
    enum { PLAIN_CAP = 2048 };
    uint8_t plain[PLAIN_CAP / 8];
    bool cached = chunks <= PLAIN_CAP;
    if (cached) {
        memset(plain, 0, sizeof plain);
        for (size_t c = 0; c < chunks; c++) if (save_chunk_plain(mem + c * SAVE_CHUNK)) plain[c / 8] |= (uint8_t)(1u << (c % 8));
    }
    unsigned best = 0, preferred = 0; size_t best_base = 0;
    for (unsigned i = 0; i < count; i++) {
        unsigned score = 0;
        for (size_t c = 0; c < chunks; c++) {
            const uint8_t *p = mem + c * SAVE_CHUNK;
            bool is_plain = cached ? (plain[c / 8] >> (c % 8)) & 1 : save_chunk_plain(p);
            score += !is_plain && !memcmp(p, disk + bases[i] + c * SAVE_CHUNK, SAVE_CHUNK);
        }
        if (prefer && bases[i] == prefer - 1) preferred = score;
        if (score > best || (score == best && bases[i] < best_base)) { best = score; best_base = bases[i]; }
    }
    if (matched) *matched = best;
    if (!best || (uint64_t)best * 100 < (uint64_t)d * min_percent) return 0;
    return prefer && preferred == best ? prefer : (uint32_t)best_base + 1;
}
bool sst_world_catchup_request_allowed(const SstPlayer *p, const char *team) {
    if (!p || !team || !p->active || !p->id || strcmp(p->team, team)) return false;
    size_t n = strnlen(p->scene.stage, SST_STR);
    if (n < 2 || n > 7 || (p->scene.stage[0] != 'F' && p->scene.stage[0] != 'D') ||
        sst_world_boss_stage(p->scene.stage)) return false;
    for (size_t i = 1; i < n; i++)
        if (!isalnum((unsigned char)p->scene.stage[i]) && p->scene.stage[i] != '_') return false;
    return true;
}
SstCatchupStatus sst_world_catchup_status(const SstPlayer *p, const char *team, uint64_t now) {
    if (!p || !team || !p->active || !p->id) return SST_CATCHUP_UNAVAILABLE;
    if (strcmp(p->team, team)) return SST_CATCHUP_OTHER_TEAM;
    size_t n = strnlen(p->scene.stage, SST_STR);
    if (n < 2 || n > 7) return SST_CATCHUP_NO_AREA;
    if (sst_world_trial_stage(p->scene.stage)) return SST_CATCHUP_TRIAL;
    if (sst_world_boss_stage(p->scene.stage)) return SST_CATCHUP_BOSS;
    if (!sst_world_catchup_request_allowed(p, team)) return SST_CATCHUP_NO_AREA;
    // Cross-area poses can be old. Do not present their old health/action as current.
    if (!p->has_pose || now < p->pose_time_ms || now - p->pose_time_ms > 2000) return SST_CATCHUP_STALE;
    if (!p->pose.health) return SST_CATCHUP_DEFEATED;
    if (p->pose.health > p->pose.max_health || p->pose.max_health > 80) return SST_CATCHUP_INVALID_HEALTH;
    if (p->pose.equip_flags & 0x80) return SST_CATCHUP_BOSS;
    if (p->pose.equip_flags & 0x40) return SST_CATCHUP_MENU;
    if (p->pose.action != 0 && p->pose.action != 2 && p->pose.action != 3) return SST_CATCHUP_BUSY;
    return SST_CATCHUP_READY;
}
const char *sst_world_catchup_text(SstCatchupStatus status) {
    switch (status) {
    case SST_CATCHUP_READY: return "Ready";
    case SST_CATCHUP_OTHER_TEAM: return "Different team";
    case SST_CATCHUP_NO_AREA: return "Not in a playable area";
    case SST_CATCHUP_BOSS: return "Boss fight";
    case SST_CATCHUP_STALE: return "Needs fresh teammate state";
    case SST_CATCHUP_DEFEATED: return "Defeated";
    case SST_CATCHUP_INVALID_HEALTH: return "Invalid teammate health";
    case SST_CATCHUP_MENU: return "Event or game menu";
    case SST_CATCHUP_BUSY: return "Waiting for normal movement";
    case SST_CATCHUP_TRIAL: return "Silent Realm trial";
    default: return "Teammate unavailable";
    }
}
bool sst_world_catchup_allowed(const SstPlayer *p, const char *team, uint64_t now) {
    return sst_world_catchup_status(p, team, now) == SST_CATCHUP_READY;
}
uint64_t sst_world_enemy_key(uint16_t p, uint16_t id, uint32_t params) {
    return (uint64_t)params << 32 | (uint64_t)p << 16 | id;
}
bool sst_world_learn(SstWorld *w, unsigned k, unsigned b) {
    if (!sst_world_flag_allowed(k, b)) return false;
    if (k == SST_WORLD_SCENE && (w->scene_receipts[b / 8] & (1u << (b % 8)))) return false;
    uint8_t *v = &w->known[k][b / 8], m = 1u << (b % 8);
    if (*v & m) return false;
    *v |= m; return true;
}
bool sst_world_receive(SstWorld *w, unsigned k, unsigned b, unsigned v) {
    if (v != 1 || !sst_world_flag_allowed(k, b)) return false;
    if (k == SST_WORLD_SCENE && (w->scene_receipts[b / 8] & (1u << (b % 8)))) return false;
    // Queue even known bits: a reload/rollback may have cleared the local copy.
    w->known[k][b / 8] |= 1u << (b % 8);
    w->pending[k][b / 8] |= 1u << (b % 8);
    return true;
}
void sst_world_protect_scene(SstWorld *w, unsigned b) {
    if (b >= SST_WORLD_BITS) return;
    uint8_t mask = 1u << (b % 8);
    w->scene_receipts[b / 8] |= mask;
    w->known[SST_WORLD_SCENE][b / 8] &= ~mask;
    w->pending[SST_WORLD_SCENE][b / 8] &= ~mask;
}
bool sst_world_pending(const SstWorld *w, unsigned k, unsigned b) {
    return sst_world_flag_allowed(k, b) && (w->pending[k][b / 8] & (1u << (b % 8)));
}
void sst_world_applied(SstWorld *w, unsigned k, unsigned b) {
    if (sst_world_flag_allowed(k, b)) w->pending[k][b / 8] &= ~(1u << (b % 8));
}
void sst_world_announce(const SstWorld *w) {
    for (unsigned k = 0; k < SST_WORLD_KINDS; k++)
        for (unsigned b = 0; b < SST_WORLD_BITS; b++)
            if (w->known[k][b / 8] & (1u << (b % 8))) sst_net_send_flag(k, b, 1);
}
int sst_world_scene_applied_line(char *out, size_t cap, unsigned id, bool wrote) {
    if (!out || !cap) return 0;
    out[0] = 0;
    if (id >= 26 * 128) return 0;
    int n = snprintf(out, cap, "[sst-world] applied kind=%u id=%u table=%u bit=%u wrote=%u\n",
                     (unsigned)SST_WORLD_SCENE, id, id / 128, id % 128, wrote ? 1u : 0u);
    if (n < 0 || (size_t)n >= cap) { out[0] = 0; return 0; }
    return n;
}
SstSceneHold sst_world_scene_hold(bool progress, bool boss, bool trial, bool event, bool paused, bool safe_action) {
    if (!progress) return SST_SCENE_HOLD_PROGRESS;
    if (boss) return SST_SCENE_HOLD_BOSS;
    if (trial) return SST_SCENE_HOLD_TRIAL;
    if (event) return SST_SCENE_HOLD_EVENT;
    if (paused) return SST_SCENE_HOLD_PAUSED;
    return safe_action ? SST_SCENE_HOLD_NONE : SST_SCENE_HOLD_ACTION;
}
const char *sst_world_scene_hold_name(SstSceneHold hold) {
    static const char *const names[SST_SCENE_HOLD_COUNT] = {
        "none", "progress", "boss", "trial", "event", "paused", "action", "table", "backup"};
    return (unsigned)hold < SST_SCENE_HOLD_COUNT ? names[hold] : "?";
}
static int scene_line(char *out, size_t cap, const char *verb, unsigned id, const char *reason) {
    if (!out || !cap) return 0;
    out[0] = 0;
    if (id >= SST_WORLD_BITS || !verb) return 0;
    int n = snprintf(out, cap, "[sst-world] %s kind=%u id=%u table=%u bit=%u%s%s\n", verb,
                     (unsigned)SST_WORLD_SCENE, id, id / 128, id % 128, reason ? " reason=" : "", reason ? reason : "");
    if (n < 0 || (size_t)n >= cap) { out[0] = 0; return 0; }
    return n;
}
int sst_world_scene_trace_line(char *out, size_t cap, const char *verb, unsigned id) {
    if (verb && strcmp(verb, "sent") && strcmp(verb, "received")) verb = NULL;
    return scene_line(out, cap, verb, id, NULL);
}
int sst_world_scene_held_line(char *out, size_t cap, unsigned id, SstSceneHold hold) {
    if (hold == SST_SCENE_HOLD_NONE || (unsigned)hold >= SST_SCENE_HOLD_COUNT) { if (out && cap) out[0] = 0; return 0; }
    return scene_line(out, cap, "held", id, sst_world_scene_hold_name(hold));
}
bool sst_scene_held_note(SstSceneHeldLog *log, unsigned id, SstSceneHold hold) {
    if (!log || id >= SST_WORLD_BITS || (unsigned)hold >= SST_SCENE_HOLD_COUNT) return false;
    if (log->reason[id] == (uint8_t)hold) return false;
    log->reason[id] = (uint8_t)hold;
    return hold != SST_SCENE_HOLD_NONE;
}
uint16_t sst_world_scene_rose(uint16_t before, uint16_t now, bool primed, bool encounter) {
    return primed && !encounter ? (uint16_t)(now & ~before) : 0;
}
void sst_scene_catchup_reset(SstSceneCatchup *c) { memset(c, 0, sizeof *c); }
void sst_scene_catchup_arm(SstSceneCatchup *c) { c->armed = true; }
bool sst_scene_catchup_pending(const SstSceneCatchup *c) {
    for (unsigned i = 0; i < SST_WORLD_BYTES; i++) if (c->rose[i]) return true;
    return false;
}
unsigned sst_scene_catchup_observe(SstSceneCatchup *c, uint16_t base[26][8], bool primed,
                                   const uint16_t now[26][8], bool encounter) {
    unsigned queued = 0;
    for (unsigned t = 0; t < 26; t++) for (unsigned w = 0; w < 8; w++) {
        uint16_t rose = c->armed ? sst_world_scene_rose(base[t][w], now[t][w], primed, encounter) : 0;
        for (unsigned bit = 0; bit < 16; bit++) {
            unsigned id = t * 128 + w * 16 + bit; uint8_t mask = (uint8_t)(1u << (id % 8));
            if (!(rose & (1u << bit)) || (c->rose[id / 8] & mask)) continue;
            c->rose[id / 8] |= mask; queued++;
        }
        base[t][w] = now[t][w]; // encounter rises are absorbed, exactly like the live pass
    }
    return queued;
}
unsigned sst_scene_catchup_flush(SstSceneCatchup *c, SstWorld *w, const uint16_t now[26][8],
                                 SstSceneCatchupSend send, void *user) {
    unsigned sent = 0;
    for (unsigned id = 0; id < SST_WORLD_BITS; id++) {
        uint8_t mask = (uint8_t)(1u << (id % 8));
        if (!(c->rose[id / 8] & mask)) continue;
        c->rose[id / 8] &= (uint8_t)~mask;
        // A reload without saving can drop an offline switch; only still-owned bits travel.
        if (!(now[id / 128][(id % 128) / 16] & (1u << (id % 16)))) continue;
        if (sst_world_learn(w, SST_WORLD_SCENE, id)) { if (send) send(id, user); sent++; }
    }
    return sent;
}

void sst_enemies_begin(SstEnemies *s, const SstScene *scene, uint32_t load) {
    if (!sst_world_same_area(scene, &s->scene) || s->load != load) {
        // Sequence numbers remain monotonic while actor records reset for a new room visit.
        uint32_t seq = s->sequence;
        memset(s, 0, sizeof *s); s->sequence = seq; s->scene = *scene; s->load = load;
    }
    for (int i = 0; i < SST_ENEMIES; i++) s->actors[i].seen = false;
}
static void enemy_send(SstEnemies *s, SstEnemyTrack *a, unsigned damage, bool snapshot,
                       SstEnemySend send, void *user) {
    SstEnemyEvent e = {.scene = s->scene, .key = a->key, .sequence = ++s->sequence,
        .profile = a->profile, .damage = damage, .health = a->health, .snapshot = snapshot};
    send(&e, user);
}
// A used track's key is unique in actors[] (a track is only created when no used track has the key),
// so a hint whose track holds the key is the match the first-match scan would return; on a miss the
// scan runs as before. 4 probes in a table 4x the actor count keep misses to newly seen actors.
#define ENEMY_HINTS (sizeof ((SstEnemies *)0)->hint / sizeof *((SstEnemies *)0)->hint)
static unsigned enemy_hint_bucket(uint64_t key) { return (unsigned)((key * 0x9e3779b97f4a7c15ull) >> 40) % ENEMY_HINTS; }
static SstEnemyTrack *enemy_hinted(SstEnemies *s, uint64_t key) {
    unsigned b = enemy_hint_bucket(key);
    for (unsigned p = 0; p < 4; p++) {
        unsigned h = s->hint[(b + p) % ENEMY_HINTS];
        if (h && h <= SST_ENEMIES && s->actors[h - 1].used && s->actors[h - 1].key == key) return &s->actors[h - 1];
    }
    return NULL;
}
static void enemy_remember(SstEnemies *s, uint64_t key, unsigned index) {
    unsigned b = enemy_hint_bucket(key), victim = b;
    for (unsigned p = 0; p < 4; p++) {
        unsigned at = (b + p) % ENEMY_HINTS, h = s->hint[at];
        if (h == index + 1) return;
        if (!h || h > SST_ENEMIES || !s->actors[h - 1].used) { victim = at; break; }
    }
    s->hint[victim] = (uint16_t)(index + 1);
}
static void observe_enemy(SstEnemies *s, uint64_t key, uint32_t instance, uint16_t profile,
                          uint16_t hp, SstEnemySend send, void *user, bool birth) {
    if (!sst_world_enemy_profile(profile) || hp > 1000) return;
    SstEnemyTrack *a = enemy_hinted(s, key), *slot = NULL;
    if (!a)
        for (int i = 0; i < SST_ENEMIES; i++) {
            if (s->actors[i].used && s->actors[i].key == key) { a = &s->actors[i]; break; }
            if (!s->actors[i].used) slot = &s->actors[i];
        }
    if (!a) a = slot;
    if (!a) return;
    enemy_remember(s, key, (unsigned)(a - s->actors));
    if (!a->used || a->instance != instance) {
        *a = (SstEnemyTrack){.used = true, .seen = true, .key = key, .instance = instance,
                             .profile = profile, .health = hp, .provisional = birth && !hp};
        if (birth && send && !a->provisional) enemy_send(s, a, 0, true, send, user);
        return;
    }
    a->seen = true;
    if (a->provisional) {
        if (birth && !hp) return;
        a->provisional=false; a->health=hp;
        if (birth && send) enemy_send(s,a,0,true,send,user);
        return;
    }
    unsigned damage = hp < a->health ? a->health - hp : 0;
    a->health = hp;
    if (damage && send) enemy_send(s, a, damage, false, send, user);
}
void sst_enemies_observe(SstEnemies *s, uint64_t key, uint32_t instance, uint16_t profile,
                         uint16_t hp, SstEnemySend send, void *user) {
    observe_enemy(s,key,instance,profile,hp,send,user,false);
}
void sst_enemies_observe_live(SstEnemies *s, uint64_t key, uint32_t instance, uint16_t profile,
                             uint16_t hp, SstEnemySend send, void *user) {
    if (!instance || (uint16_t)(key >> 16) != profile || (uint16_t)key == 0xffff ||
        sst_world_boss_stage(s->scene.stage) || sst_world_trial_stage(s->scene.stage)) return;
    observe_enemy(s,key,instance,profile,hp,send,user,true);
}
static SstEnemyTrack *receive_enemy(SstEnemies *s, const SstEnemyEvent *e, SstEnemySend reply, void *user) {
    if (!e->from || !sst_world_same_area(&s->scene, &e->scene) || !sst_world_enemy_profile(e->profile) ||
        e->health > 1000 || e->damage > 1000 || (e->snapshot && e->damage)) return NULL;
    unsigned n=e->from; uint8_t mask=(uint8_t)(1u << (n & 7));
    if (s->sender[n / 8] & mask) {
        int32_t generation = (int32_t)(e->presence_generation - s->sender_generation[n]);
        if (generation < 0 || (!generation && (int32_t)(e->sequence - s->received[n]) <= 0)) return NULL;
    }
    s->sender[n / 8] |= mask; s->received[n] = e->sequence;
    s->sender_generation[n] = e->presence_generation;
    for (int i = 0; i < SST_ENEMIES; i++) {
        SstEnemyTrack *a = &s->actors[i];
        if (!a->used || a->key != e->key || a->profile != e->profile) continue;
        if (a->provisional) return NULL;
        // A deleted actor's confirmed zero-health record remains useful until this visit ends.
        // Answer only a strictly higher snapshot; equal/lower replies cannot form an echo loop.
        if (reply && e->snapshot && e->health > a->health && (a->seen || !a->health))
            enemy_send(s,a,0,true,reply,user);
        if (!a->seen) return NULL;
        uint16_t hp = e->snapshot ? a->health : (e->damage < a->health ? a->health - e->damage : 0);
        if (e->health < hp) hp = e->health;
        if (hp >= a->health) return NULL;
        a->health = hp; // baseline follows the remote write, so it cannot echo as a local hit
        return a;
    }
    return NULL;
}
SstEnemyTrack *sst_enemies_receive(SstEnemies *s, const SstEnemyEvent *e) {
    return receive_enemy(s,e,NULL,NULL);
}
SstEnemyTrack *sst_enemies_exchange(SstEnemies *s, const SstEnemyEvent *e, SstEnemySend reply, void *user) {
    if ((uint16_t)(e->key >> 16) != e->profile || (uint16_t)e->key == 0xffff ||
        sst_world_boss_stage(e->scene.stage) || sst_world_trial_stage(e->scene.stage)) return NULL;
    return receive_enemy(s,e,reply,user);
}
void sst_enemies_announce(SstEnemies *s, SstEnemySend send, void *user) {
    for (int i = 0; i < SST_ENEMIES; i++)
        if (s->actors[i].used && !s->actors[i].provisional && (s->actors[i].seen || !s->actors[i].health))
            enemy_send(s, &s->actors[i], 0, true, send, user);
}

void sst_enemies_defeat_flags(SstEnemies *s, const uint8_t *flags, size_t size,
                              SstEnemySend send, void *user) {
    if (!flags || size != 8192 || !send ||
        (s->scene.stage[0]!='D' && s->scene.stage[0]!='F') ||
        sst_world_boss_stage(s->scene.stage) || sst_world_trial_stage(s->scene.stage)) return;
    for (unsigned i=0; i<SST_ENEMIES; i++) {
        SstEnemyTrack *a=&s->actors[i]; unsigned id=(uint16_t)a->key;
        if (!a->used || a->provisional || !a->health || id==0xffff ||
            (uint16_t)(a->key>>16)!=a->profile || !sst_world_enemy_profile(a->profile)) continue;
        unsigned word=id/16;
        bool defeated=((flags[2*word] | (unsigned)flags[2*word+1]<<8) & (1u<<(id%16)))!=0;
        if (a->seen) {
            if (!defeated) a->defeat_clear=true;
        } else if (defeated && a->defeat_clear) {
            a->health=0; a->defeat_clear=false;
            // The native flag proves defeat, not an observed amount of damage.
            enemy_send(s,a,0,true,send,user);
        }
    }
}


void sst_enemy_inbox_begin(SstEnemyInbox *q, const SstScene *scene, uint32_t load) {
    if (q->load != load || !sst_world_same_area(&q->scene, scene)) {
        memset(q, 0, sizeof *q); q->scene = *scene; q->load = load;
    }
}
bool sst_enemy_inbox_push(SstEnemyInbox *q, const SstEnemyEvent *e, uint32_t instance) {
    if (!instance || !e->from || !sst_world_same_area(&q->scene, &e->scene) ||
        !sst_world_enemy_profile(e->profile) || (uint16_t)(e->key >> 16) != e->profile ||
        (uint16_t)e->key == 0xffff || e->health > 1000 || e->damage > 1000 ||
        (e->snapshot && e->damage) || sst_world_boss_stage(e->scene.stage) ||
        (e->scene.stage[0] != 'D' && e->scene.stage[0] != 'F')) return false;
    for (unsigned i = 0; i < q->count; i++)
        if (q->events[i].from == e->from && q->events[i].presence_generation == e->presence_generation &&
            q->events[i].sequence == e->sequence) return false;
    if (q->count == SST_ENEMY_PENDING) { q->overflow = true; return false; }
    q->instances[q->count] = instance; q->events[q->count++] = *e; return true;
}
bool sst_enemy_inbox_flush(SstEnemyInbox *q, SstHeldEnemyFn apply, void *user) {
    for (unsigned i = 0; i < q->count; i++) apply(&q->events[i], q->instances[i], user);
    bool overflow = q->overflow; q->count = 0; q->overflow = false; return overflow;
}

static bool progress_enabled = true, enemies_enabled = true, boss_active, event_active;
static SstRecovery request;
static uint16_t request_peer;
static char message[240] = "Waiting for gameplay";
static unsigned applied_count, enemy_count;
static SstRewardStatus reward_status = {.pause = SST_REWARDS_OFFLINE};
void sst_world_rewards_set(SstRewardStatus s) {
    pthread_mutex_lock(&mu); reward_status = s; pthread_mutex_unlock(&mu);
}
SstRewardStatus sst_world_rewards(void) {
    pthread_mutex_lock(&mu); SstRewardStatus s = reward_status; pthread_mutex_unlock(&mu); return s;
}
static SstBindState save_guard;
void sst_world_save_guard_set(SstBindState state) { pthread_mutex_lock(&mu); save_guard = state; pthread_mutex_unlock(&mu); }
SstBindState sst_world_save_guard(void) { pthread_mutex_lock(&mu); SstBindState s = save_guard; pthread_mutex_unlock(&mu); return s; }
void sst_world_configure(bool p, bool e) { pthread_mutex_lock(&mu); progress_enabled = p; enemies_enabled = e; pthread_mutex_unlock(&mu); }
void sst_world_options(bool *p, bool *e) { pthread_mutex_lock(&mu); *p = progress_enabled; *e = enemies_enabled; pthread_mutex_unlock(&mu); }
bool sst_world_merge_request(SstRecovery *pending, uint16_t *target, SstRecovery r, uint16_t peer) {
    if (r < SST_RECOVER_SYNC || r > SST_RECOVER_PEER || (r == SST_RECOVER_PEER && !peer)) return false;
    if (r == SST_RECOVER_SYNC && *pending != SST_RECOVER_NONE) return false;
    if (r != SST_RECOVER_PEER) peer = 0;
    if (*pending == r && *target == peer) return false;
    *pending = r; *target = peer; return true;
}
void sst_world_request(SstRecovery r, uint16_t peer) {
    pthread_mutex_lock(&mu); sst_world_merge_request(&request, &request_peer, r, peer); pthread_mutex_unlock(&mu);
}
SstRecovery sst_world_take_request(uint16_t *peer) {
    pthread_mutex_lock(&mu); SstRecovery r = request; *peer = request_peer; request = SST_RECOVER_NONE; pthread_mutex_unlock(&mu); return r;
}
void sst_world_status_set(bool boss, unsigned applied, unsigned enemies, const char *msg) {
    pthread_mutex_lock(&mu); boss_active = boss; applied_count = applied; enemy_count = enemies;
    if (msg) snprintf(message, sizeof message, "%s", msg);
    pthread_mutex_unlock(&mu);
}
void sst_world_status(char *out, size_t cap, bool *boss) {
    pthread_mutex_lock(&mu);
    int n = snprintf(out, cap, "%s | %u progress changes, %u enemies", message, applied_count, enemy_count);
    unsigned held = 0;
    for (uint8_t bits = quest_held & quest_hold_on; bits; bits &= (uint8_t)(bits - 1)) held++;
    // A held quest-item flag can wait forever if completion never comes; say so (SST_QUEST_HOLD).
    if (held && n >= 0 && (size_t)n < cap)
        snprintf(out + n, cap - (size_t)n, " | %u quest item%s held until completion", held, held == 1 ? "" : "s");
    if (boss) *boss = boss_active;
    pthread_mutex_unlock(&mu);
}
bool sst_world_in_boss(void) { pthread_mutex_lock(&mu); bool b = boss_active; pthread_mutex_unlock(&mu); return b; }
void sst_world_set_event(bool active) { pthread_mutex_lock(&mu); event_active = active; pthread_mutex_unlock(&mu); }
uint8_t sst_world_pose_flags(void) {
    pthread_mutex_lock(&mu); uint8_t f = (boss_active ? 0x80 : 0) | (event_active ? 0x40 : 0); pthread_mutex_unlock(&mu); return f;
}
void sst_world_reset(void) {
    pthread_mutex_lock(&mu); request = SST_RECOVER_NONE; boss_active = event_active = false;
    applied_count = enemy_count = 0; save_guard = SST_BIND_OFF; quest_held = 0;
    snprintf(message, sizeof message, "Waiting for gameplay"); pthread_mutex_unlock(&mu);
    sst_world_rewards_set((SstRewardStatus){.pause = SST_REWARDS_OFFLINE});
}
