// Late-joiner deadlock audit (docs/co-op-playthrough.md "Open before a full playthrough", segment 1;
// docs/world-sync.md "Late joiner story application"). A fresh save joins a team that is far ahead:
// past the Fire Sanctuary, past Sky Keep, or finished. The receiver gets the whole shared story
// burst at once, the bridge pass below (a copy of the engine's logical_flags for the story kind)
// writes what its holds allow, and the receiver then plays its local-only steps in vanilla order.
// A step can be played only if the stage layer it needs is still the one the game would load
// (first-match LYSE rows, docs/world-sync.md). Pass: every hold is released, no ID stays pending,
// and every step the receiver must play could be played.
//
// Static evidence used (docs/world-sync.md, lepelog/skywardsword-tools 3567e74):
// - LYSE first match, day layers: F000 17->8 22->6 132->4 131->4 36->4 27->3 29->10 else 1;
//   F020 36->2 31->1 27->3 else 2; F401 134->6 133->5 175->3 200->4 13->3 141->2 36->1 else 0;
//   F402 342->7 133->6 175->6 200->5 132->4 13->3 140->2 138->1 else 0. 703-705 (minigame) and
//   night rows are left out: none of them is set in these runs.
// - Wing Ceremony: F000 room 0 EVNT 13 sets 39; its actors (Groose NpcRvl, NpcSkn) exist only on
//   F000 layer 3. Layers 6-9 (17/22) hold neither them nor the Instructor. The race is F020 layer 1
//   (31, Instructor talk 108-ShinkanA node 37).
// - First dive: both 198 setters are 107_50 on F020 layer 2 and 107_51 on F000 layer 4.
// - Gate: the Ballad pedestal (SwHrp) is on F402 layer 2 only; the raise sets 340 and 796; the
//   second Imprisoned (BBigBo2) is on F401 layer 3 (13 or 175); 132 puts F402 on layer 4 (open
//   gate), whose strike sets 341; 342 (layer 7) is the ending's temple.
// Assumptions (the docs do not settle them; each is a live check):
// - A1 Flying needs only 27 (Loftwing rescued, shared); nothing else reads 39.
// - A2 The first trip to the surface needs 198 (docs: without it "the receiver cannot dive").
// - A3 Playing the Ballad at the pedestal raises the gate (340 + 796) for a receiver of 141. If the
//   raise is instead part of Impa's 141 event (Gate of Time live check step 2), a receiver of 141
//   cannot raise it under the default policy and only SST_SHARE_GATE=1 opens its gate.
// - A4 The receiver can reach and beat its own Fire Sanctuary boss (13) and its own Tentalus, whose
//   Nayru's flame scene sets 15 (B301's loadzone to it is disabled by 583, so a teammate's 583 waits
//   for 15, docs/world-sync.md "Event self-skip audit"); dungeon layers after shared post-boss flags
//   are the separate "skipped boss" risk 5.
// - A5 Late joiners get the personal transactions: Hylia trial grant (209 + item 180, releases 22;
//   grant_trial) and the 477 crystal pack (releases 476 under SST_QUEST_HOLD). The key-piece counter
//   (releases 120) is taken as full: pieces are shared by receipt, but whether a late joiner's
//   counter reaches five is not shown in the docs. Harp and Ballad (items 16, 186) arrive as items.
//   So this test does not show 120, 22 or 476 releasing on their own.
// - A6 175 (Goron hint, set and cleared by flows) is not set on a fresh save.
// - A7 Story order of the team: past Fire Sanctuary = 340 raised, before Imprisoned 2 and the Song
//   of the Hero; past Sky Keep = 17/22 set, before the statue falls (484/342/345). Shared IDs not
//   named in the cut lists are sent as well; only the IDs above pick a modelled layer.
// - A9 Tadtones: F103_1 picks 80->2 200->1; on layer 1 its ScChangs 0xFC49/0xFC4B lead to the Water
//   Dragon's scene (EVNT 0: sets 80 and 82, the local tadtone scroll) and are disabled by 80. Mid
//   Song of the Hero = past Levias (200, 368), the Eldin part (19) and the Water Dragon's scene (80,
//   81), before the tadtones are collected (18) and the other parts (16, 21, 369).
// - A8 Not modelled: F400 (Behind the Temple; an unheld 16 puts a fresh save on 7), Imprisoned 1
//   (131, personal, optional here), Skyview/Earth Temple and the other dungeons. The Instructor and
//   ceremony actors are read from F000 room 0 only.
// Cost of the fix this test pins: a joiner to a team with 17 or 22 never plays its own Wing
// Ceremony; 39 stays clear in that save.
#include "../src/sst_world.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { IDS = 1202, END = IDS, SLOTS = IDS + 1 }; // END: the receiver reached the ending
enum Stage { PAST_FS, MID_SOTH, PAST_SKY_KEEP, FINISHED };
static const char *stage_name[] = {"past Fire Sanctuary", "mid Song of the Hero", "past Sky Keep", "finished"};

typedef struct { short flag, layer; } Row;
static int layer(const bool *wrote, const Row *rows, int fallback) {
    for (; rows->flag >= 0; rows++) if (wrote[rows->flag]) return rows->layer;
    return fallback;
}
static const Row F000[] = {{17, 8}, {22, 6}, {132, 4}, {131, 4}, {36, 4}, {27, 3}, {29, 10}, {-1, 0}};
static const Row F020[] = {{36, 2}, {31, 1}, {27, 3}, {-1, 0}};
static const Row F401[] = {{134, 6}, {133, 5}, {175, 3}, {200, 4}, {13, 3}, {141, 2}, {36, 1}, {-1, 0}};
static const Row F402[] = {{342, 7}, {133, 6}, {175, 6}, {200, 5}, {132, 4}, {13, 3}, {140, 2}, {138, 1}, {-1, 0}};
#define SKYLOFT(w) layer(w, F000, 1)
#define SKY(w) layer(w, F020, 2)
#define GROUNDS(w) layer(w, F401, 0)
#define TEMPLE(w) layer(w, F402, 0)

// Local steps in vanilla order: the flags they set and whether this save can play them now.
typedef struct { const char *name; short sets[2]; bool (*can)(const bool *w); } Step;
static bool can_instructor(const bool *w) { return SKYLOFT(w) == 3; }
static bool can_ceremony(const bool *w) { return SKYLOFT(w) == 3 && w[31] && SKY(w) == 1; }
static bool can_dive(const bool *w) { return w[27] && (SKY(w) == 2 || SKYLOFT(w) == 4); }
static bool can_raise(const bool *w) { return w[198] && TEMPLE(w) == 2; }
static bool can_fire_sanctuary(const bool *w) { return w[198]; }
static bool can_nayru_flame(const bool *w) { return w[198] && !w[583]; } // B301 ScChang 0xFC12
static bool can_imprisoned2(const bool *w) { return w[796] && GROUNDS(w) == 3; }
static bool can_open_gate(const bool *w) { return w[132] && TEMPLE(w) == 4; }
static bool can_tadtone_scene(const bool *w) { return w[200] && !w[80]; } // F103_1 layer 1, ScChang 0xFC49
static bool can_ending(const bool *w) { return w[198] && w[17] && w[341] && w[342] && TEMPLE(w) == 7; }
static const Step steps[] = {
    {"Instructor talk", {31, -1}, can_instructor},
    {"Wing Ceremony", {39, -1}, can_ceremony},
    {"first dive", {198, -1}, can_dive},
    {"gate raise", {340, 796}, can_raise},
    {"Nayru's flame", {15, 583}, can_nayru_flame},
    {"Fire Sanctuary boss", {13, -1}, can_fire_sanctuary},
    {"Imprisoned 2", {132, -1}, can_imprisoned2},
    {"gate opened", {341, -1}, can_open_gate},
    {"ending", {END, -1}, can_ending},
    {"Water Dragon's tadtone scene", {80, 82}, can_tadtone_scene},
};

// The engine's story pass (runtime/hle/sst_world.c logical_flags, engine 0147), with the save as
// wrote[]. 120 and 22 are the engine's own gates (A5); the quest hold and the per-ID holds are the
// client functions the engine calls.
static bool trial_granted, keys_complete;
static bool bridge_pass(SstWorld *w, bool *wrote) {
    bool changed = false;
    for (unsigned id = 0; id < IDS; id++) {
        if (!sst_world_flag_allowed(SST_WORLD_STORY, id)) continue;
        if (id == 120 && !keys_complete) continue;
        if (id == 22 && !(trial_granted && wrote[209])) continue;
        if (sst_world_quest_release(id, 0)) {
            bool done = false;
            for (unsigned slot = 0, flag; slot < SST_QUEST_HOLD_DONE && (flag = sst_world_quest_release(id, slot)); slot++)
                done |= wrote[flag];
            sst_world_quest_held(id, !done && (wrote[id] || sst_world_pending(w, SST_WORLD_STORY, id)));
            if (!done) continue;
        }
        if (wrote[id]) sst_world_learn(w, SST_WORLD_STORY, id);
        if (!sst_world_pending(w, SST_WORLD_STORY, id)) continue;
        unsigned need = sst_world_held_until(SST_WORLD_STORY, id), also = sst_world_held_also(SST_WORLD_STORY, id);
        bool own = need && wrote[need] && (!also || wrote[also]);
        if (sst_world_gate_held(w, SST_WORLD_STORY, id, own)) continue;
        sst_world_applied(w, SST_WORLD_STORY, id);
        if (!wrote[id]) { wrote[id] = true; changed = true; }
    }
    return changed;
}

// IDs a team at this stage has not set yet (A7).
static bool not_yet(enum Stage stage, unsigned id) {
    static const unsigned after_fs[] = {132, 341, 200, 368, 19, 80, 81, 16, 18, 21, 462, 369, 22, 17, 728, 729, 730,
        694, 695, 696, 697, 698, 699, 701, 1098, 1120, 484, 342, 345, 349, 350, 798, 750, 794};
    enum { MID_SOTH_FROM = 7 }; // a mid-Song team has set after_fs[0..6]
    static const unsigned after_sky_keep[] = {484, 342, 345, 349, 798};
    if (stage == PAST_FS) for (unsigned i = 0; i < sizeof after_fs / sizeof *after_fs; i++) if (after_fs[i] == id) return true;
    if (stage == MID_SOTH) for (unsigned i = MID_SOTH_FROM; i < sizeof after_fs / sizeof *after_fs; i++) if (after_fs[i] == id) return true;
    if (stage == PAST_SKY_KEEP) for (unsigned i = 0; i < sizeof after_sky_keep / sizeof *after_sky_keep; i++) if (after_sky_keep[i] == id) return true;
    return false;
}

static unsigned failures;
static void run(enum Stage stage, bool share_gate, bool quest_hold) {
    char label[96];
    snprintf(label, sizeof label, "%s%s%s", stage_name[stage], share_gate ? ", SST_SHARE_GATE=1" : "",
             quest_hold ? ", SST_QUEST_HOLD=all" : "");
    assert(sst_world_share_gate(share_gate ? "1" : NULL) == share_gate);
    assert(quest_hold ? sst_world_quest_hold("all") == 5 : sst_world_quest_hold(NULL) == 0);
    sst_world_reset();
    static SstWorld w; memset(&w, 0, sizeof w);
    bool wrote[SLOTS] = {0}, arrived[IDS] = {0}, played[sizeof steps / sizeof *steps] = {0};
    // The far-ahead host's burst: every shared story ID it has set. A quest-held "collected" flag
    // is sent only once the host has its completion (sender side of SST_QUEST_HOLD; the host
    // handed Beedle the cage, 477).
    for (unsigned id = 0; id < IDS; id++) {
        if (!sst_world_flag_allowed(SST_WORLD_STORY, id) || not_yet(stage, id)) continue;
        bool done = !sst_world_quest_release(id, 0);
        for (unsigned slot = 0, flag; !done && slot < SST_QUEST_HOLD_DONE && (flag = sst_world_quest_release(id, slot)); slot++)
            done = flag == 477 || (sst_world_flag_allowed(SST_WORLD_STORY, flag) && !not_yet(stage, flag));
        if (done) arrived[id] = sst_world_receive(&w, SST_WORLD_STORY, id, 1);
    }
    // Personal transactions that reach a late joiner (A5).
    trial_granted = keys_complete = true;
    wrote[209] = stage >= PAST_SKY_KEEP; wrote[477] = true;
    // Bridge passes to a fixpoint, then the first local step the save can play, until neither moves.
    for (bool moved = true; moved;) {
        while (bridge_pass(&w, wrote)) {}
        moved = false;
        for (unsigned s = 0; s < sizeof steps / sizeof *steps && !moved; s++) {
            if (played[s] || wrote[steps[s].sets[0]] || !steps[s].can(wrote)) continue;
            played[s] = moved = true;
            for (unsigned i = 0; i < 2 && steps[s].sets[i] >= 0; i++) wrote[steps[s].sets[i]] = true;
        }
    }
    bool ok = true;
    for (unsigned id = 0; id < IDS; id++)
        if (sst_world_pending(&w, SST_WORLD_STORY, id) || (arrived[id] && !wrote[id])) {
            fprintf(stderr, "[%s] story %u still held (F000 %d, F020 %d, F401 %d, F402 %d)\n", label, id,
                    SKYLOFT(wrote), SKY(wrote), GROUNDS(wrote), TEMPLE(wrote));
            ok = false;
        }
    if (sst_world_quest_held_count()) { fprintf(stderr, "[%s] quest hold still waiting\n", label); ok = false; }
    // What the receiver must have reached: its own gate (or the shared group), the first dive, the
    // ceremony while Skyloft can still load it, and the ending once the team finished.
    static const unsigned must[] = {198, 340, 132, 341};
    for (unsigned i = 0; i < sizeof must / sizeof *must; i++)
        if (!wrote[must[i]]) { fprintf(stderr, "[%s] cannot reach story %u\n", label, must[i]); ok = false; }
    if (stage == PAST_FS && !wrote[39]) { fprintf(stderr, "[%s] Wing Ceremony (39) not playable\n", label); ok = false; }
    if (stage == FINISHED && !wrote[END]) { fprintf(stderr, "[%s] ending not reachable\n", label); ok = false; }
    // The receiver's own Wing Ceremony and Imprisoned 2 are skipped only when nothing could start them.
    if (!played[4]) { fprintf(stderr, "[%s] Nayru's flame (15) not playable\n", label); ok = false; }
    // The tadtone scroll (82) comes only from the Water Dragon's scene; it is needed until 18.
    if (wrote[80] && !wrote[18] && !wrote[82]) { fprintf(stderr, "[%s] tadtone scroll (82) not playable\n", label); ok = false; }
    if (wrote[39] != played[1] || (!share_gate && !played[6])) { fprintf(stderr, "[%s] local step set by a teammate\n", label); ok = false; }
    printf("%s: %s\n", label, ok ? "ok" : "DEADLOCK");
    failures += !ok;
}

int main(void) {
    for (int stage = PAST_FS; stage <= FINISHED; stage++)
        for (int share = 0; share < 2; share++)
            for (int hold = 0; hold < 2; hold++) run((enum Stage)stage, share, hold);
    assert(!sst_world_share_gate(NULL) && sst_world_quest_hold(NULL) == 0);
    if (failures) { fprintf(stderr, "joiner_deadlock_test: %u configuration(s) deadlock\n", failures); return 1; }
    puts("joiner_deadlock_test: ok");
    return 0;
}
