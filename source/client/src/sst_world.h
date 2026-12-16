// Shared world policy and enemy reconciliation. No game pointers or engine dependencies here.
#pragma once
#include "sst_net.h"
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { SST_WORLD_STORY, SST_WORLD_ITEM, SST_WORLD_SCENE, SST_WORLD_DUNGEON,
       SST_WORLD_KINDS, SST_WORLD_BITS = 26 * 128, SST_WORLD_BYTES = SST_WORLD_BITS / 8 };
bool sst_world_flag_allowed(unsigned kind, unsigned bit);
// A teammate's story flag is not written while the local inventory is temporary (items taken
// away, as in the Bokoblin Base): it could end the sequence before the items are returned. The
// flag stays pending and is applied once the inventory is normal. Local flags are still sent.
bool sst_world_apply_held(unsigned kind, bool normal_inventory);
// Test-only: extra story IDs to share for a live check (SST_STORY_TRIAL="340,341", at most 16,
// the same list on every client). Reward-reserved and encounter IDs are refused. A bad list
// shares nothing extra. Returns the number of IDs admitted. Call before flags are exchanged.
unsigned sst_world_story_trial(const char *list);
// Opt-in, off by default (SST_QUEST_HOLD="476", "324,677", "750,794" or "all"; docs/world-sync.md):
// the "collected" story flag of a carried quest item (324 propeller, 476 Beedle's cage, 677 water
// basin, 750/794 Life Tree seedling and fruit, both released by 21/462) is neither sent nor applied
// until one of its completion flags is set locally. 750 and 794 are enabled together or not at all. A holder
// who leaves mid-step then leaves teammates on the uncollected state, not on a flag without the
// item. A bad list holds nothing. Returns the number of holds enabled.
#define SST_QUEST_HOLD_DONE 2
unsigned sst_world_quest_hold(const char *list);
// Completion flag `slot` (0..SST_QUEST_HOLD_DONE-1) that releases held flag `id`; zero when the
// ID is not held or the slot is empty. Slot 0 is non-zero for every held ID.
unsigned sst_world_quest_release(unsigned id, unsigned slot);
// The bridge reports each pass whether held flag `id` is waiting right now (set here, or received,
// with no completion flag yet). Thread safe. True only when it starts waiting, so the caller logs
// once per wait (the engine also notes it in sst-netdiag.log, flag IDs only). The count of waiting flags is
// appended to sst_world_status when non-zero. Cleared by sst_world_reset; sst_world_quest_hold clears rows it no longer holds.
bool sst_world_quest_held(unsigned id, bool held);
unsigned sst_world_quest_held_count(void);
// Opt-in, off by default (SST_SHARE_GATE=1, docs/world-sync.md "Gate of Time"): share the Gate of
// Time group, story 340 (gate raised), 132 (second Imprisoned beaten) and 341 (gate opened). Any
// value but "1" leaves the policy unchanged. Returns whether it is on. Call before flags are exchanged.
bool sst_world_share_gate(const char *value);
bool sst_world_song(unsigned item);
bool sst_world_boolean_definition(uint8_t word, uint8_t shift_width, unsigned words);
bool sst_world_boss_profile(uint16_t profile);
bool sst_world_boss_actor(uint16_t profile, uint8_t actor_room, uint8_t current_room);
bool sst_world_boss_stage(const char *stage);
bool sst_world_trial_stage(const char *stage);
bool sst_world_enemy_profile(uint16_t profile);
bool sst_world_same_area(const SstScene *a, const SstScene *b);
// Verified SSHD 1.0.0 title backgrounds (F000 room 0, layer/entrance 28/48 or 26/55). They host a
// real dPlayer while FileMgr may still hold the previously loaded save; sst_game_read_local rejects them.
bool sst_world_title_scene(const SstScene *s);
// Scene-flag sampling restarts for a new player instance, stage or layer. A room change inside
// one stage keeps that stage's flag table, so a switch set during the room change stays visible.
bool sst_world_scene_reprime(const SstScene *before, uint32_t before_load, const SstScene *now, uint32_t now_load);
// Save-file epoch. The title screen latches it; the first ready non-title frame releases it.
// Retained per-file proof (held songs/sword, deferred shop/pouch receipts, the pre-sync backup)
// must be dropped on both edges and must not be observed while latched.
typedef struct { bool latched; } SstFileEpoch;
typedef enum { SST_FILE_KEEP, SST_FILE_TITLE, SST_FILE_RELEASED } SstFileEvent;
SstFileEvent sst_world_file_epoch(SstFileEpoch *e, bool title, bool gameplay_ready);
// Opt-in save binding (SST_SAVE_BIND=1 or the sst_save_bind setting; default off). The session
// binds to the save file in play when this player joined. Loading a different file while still
// in that session pauses story/scene/item progress sharing for this player, both ways, until the
// bound file is loaded again or the player joins again (a new sst_net_start; automatic
// reconnects keep the binding). `file` is an opaque identity of the save in play, 0 = unknown.
// An unknown file never binds (the guard stays open); once bound, an unknown file pauses.
typedef enum { SST_BIND_OFF, SST_BIND_WAITING, SST_BIND_BOUND, SST_BIND_PAUSED } SstBindState;
typedef struct { uint32_t join, file; bool bound, paused; } SstSaveBind;
// file_known: `file` describes the save now in play (false on the title screen and while loading;
// the previous answer is kept). join: sst_net_join_serial().
SstBindState sst_save_bind_update(SstSaveBind *b, bool enabled, bool online, uint32_t join,
                                  bool file_known, uint32_t file);
// Identity of the save in play: where its in-memory image `mem` sits inside the on-disk save
// image `disk` (all slots), found by comparing 32-byte chunks that are not one repeated byte.
// Returns offset + 1 of the best-matching position, or 0 when fewer than min_percent of those
// chunks match anywhere (a new game not saved yet, long unsaved play, or an unreadable image). Equal best positions
// (copied files) resolve to `prefer` (a previous result) when it is one of them, else the lowest.
uint32_t sst_save_locate(const uint8_t *mem, size_t n, const uint8_t *disk, size_t m,
                         unsigned min_percent, uint32_t prefer, unsigned *matched, unsigned *distinct);
// Guest thread -> render/UI thread (Multiplayer tab line and the in-game notice).
void sst_world_save_guard_set(SstBindState state);
SstBindState sst_world_save_guard(void);
#define SST_SAVE_BIND_PAUSED_TEXT "World sync paused: this is not the save file you joined with. " \
    "Load that file again, or disconnect and join again to share with this one."
typedef enum {
    SST_CATCHUP_READY, SST_CATCHUP_UNAVAILABLE, SST_CATCHUP_OTHER_TEAM,
    SST_CATCHUP_NO_AREA, SST_CATCHUP_BOSS, SST_CATCHUP_STALE,
    SST_CATCHUP_DEFEATED, SST_CATCHUP_INVALID_HEALTH, SST_CATCHUP_MENU, SST_CATCHUP_BUSY, SST_CATCHUP_TRIAL
} SstCatchupStatus;
SstCatchupStatus sst_world_catchup_status(const SstPlayer *peer, const char *team, uint64_t now_ms);
const char *sst_world_catchup_text(SstCatchupStatus status);
// Recovery destinations must be fresh, living teammates in ordinary gameplay.
bool sst_world_catchup_allowed(const SstPlayer *peer, const char *team, uint64_t now_ms);
// The button may request fresh state even if the displayed pose from another area is old.
bool sst_world_catchup_request_allowed(const SstPlayer *peer, const char *team);
uint64_t sst_world_enemy_key(uint16_t profile, uint16_t object_id, uint32_t params);

typedef struct {
    uint8_t known[SST_WORLD_KINDS][SST_WORLD_BYTES];
    uint8_t pending[SST_WORLD_KINDS][SST_WORLD_BYTES];
    uint8_t scene_receipts[SST_WORLD_BYTES]; // receipt bits never travel as ordinary switches
} SstWorld;
void sst_world_protect_scene(SstWorld *world, unsigned bit);
// Returns true only for newly admitted, set-only progress. Clear/unknown flags never propagate.
bool sst_world_receive(SstWorld *w, unsigned kind, unsigned bit, unsigned value);
bool sst_world_learn(SstWorld *w, unsigned kind, unsigned bit);
bool sst_world_pending(const SstWorld *w, unsigned kind, unsigned bit);
void sst_world_applied(SstWorld *w, unsigned kind, unsigned bit);
void sst_world_announce(const SstWorld *w);
// With SST_SHARE_GATE on, a teammate's 340, 132 or 341 stays pending (not written) until 340 is
// known here; 340 and 341 also wait until 132 is set in this save (`own_prereq`, read from the save,
// not a received copy), so 340 never lands alone and strands the player before the second
// Imprisoned. IDs are walked in ascending order, so 132, 340 and 341 land in one pass. Always
// false when off, for other IDs and other kinds.
// Always on: a teammate's 342/345 (Sealed Temple last layer, set by the scene after the statue
// falls) stay pending until 341 (gate opened) is set in this save, so a receiver who has not
// reached the gate keeps its temple layer. `own_prereq` is whether the save has
// sst_world_held_until(kind, bit) set (the engine reads it; 132 for 340/341, 341 for 342/345).
// Also always on: a teammate's 36 (Fi / Hero's Tunic) stays pending until 39 (Wing Ceremony done)
// is set in this save (docs/world-sync.md "Layer-selecting flags audit (2026-12-16)"), or until 17,
// 22 or a shared 132 is set here (known and not pending): Skyloft then never loads the ceremony.
// Always on: a teammate's 200 (Levias' first talk) waits until 341 and 132 are set in this save and
// 19 or 369 is known here (local or received; the talk is then unreachable); 368 waits for 200 here.
// For 200 `own_prereq` is true only when both held_until and held_also are set (engine 0146).
// Always on (docs/world-sync.md "Event self-skip audit"): a teammate's 583 waits for 15 set in this
// save; a teammate's 80 waits for 82 set in this save, or for 18 set here (known, not pending).
bool sst_world_gate_held(const SstWorld *w, unsigned kind, unsigned bit, bool own_prereq);
// The story ID that must be set in this save before a teammate's copy of `bit` is written, or 0.
unsigned sst_world_held_until(unsigned kind, unsigned bit);
// A second story ID that must also be set in this save (132 for 200), or 0.
unsigned sst_world_held_also(unsigned kind, unsigned bit);

// Scene-switch rise filter shared by live and offline sampling: only rises against a primed
// baseline count, and nothing rises during a boss/miniboss encounter or Silent Realm trial.
// Receiver trace line for an applied scene switch (SST_TRACE): "[sst-world] applied kind=2 id=<id>
// table=<id/128> bit=<id%128> wrote=<0|1>\n". Returns its length, or 0 (empty text) if id is out of range
// or it does not fit.
int sst_world_scene_applied_line(char *out, size_t cap, unsigned id, bool wrote);
uint16_t sst_world_scene_rose(uint16_t before, uint16_t now, bool primed, bool encounter);
// SST_TRACE scene-switch diagnostics (engine tables()). Why a received switch is still pending: the
// first failing apply gate (progress sync off or file bind paused, encounter, Silent Realm trial,
// cutscene/dialogue, pause menu, unsafe action), then another live table, then no save backup.
// NONE means it may be applied now; apply is exactly hold == NONE.
typedef enum { SST_SCENE_HOLD_NONE, SST_SCENE_HOLD_PROGRESS, SST_SCENE_HOLD_BOSS, SST_SCENE_HOLD_TRIAL,
               SST_SCENE_HOLD_EVENT, SST_SCENE_HOLD_PAUSED, SST_SCENE_HOLD_ACTION, SST_SCENE_HOLD_TABLE,
               SST_SCENE_HOLD_BACKUP, SST_SCENE_HOLD_COUNT } SstSceneHold;
SstSceneHold sst_world_scene_hold(bool progress, bool boss, bool trial, bool event, bool paused, bool safe_action);
const char *sst_world_scene_hold_name(SstSceneHold hold); // "event", "table", ...; "?" if out of range
// "[sst-world] <verb> kind=2 id=<id> table=<t> bit=<b>\n" for verb "sent" or "received"; held lines
// append " reason=<name>". Return the length, or 0 (empty text) for a bad id/verb or if it does not fit.
int sst_world_scene_trace_line(char *out, size_t cap, const char *verb, unsigned id);
int sst_world_scene_held_line(char *out, size_t cap, unsigned id, SstSceneHold hold);
// Rate limit for held lines: true only when the id's hold reason differs from the last one noted
// (so once per id and reason). NONE (applied/released) forgets the id, so a later hold logs again.
typedef struct { uint8_t reason[SST_WORLD_BITS]; } SstSceneHeldLog;
bool sst_scene_held_note(SstSceneHeldLog *log, unsigned id, SstSceneHold hold);
// Offline scene catch-up. While disconnected the bridge keeps sampling the merged saved|live
// scene tables with the live gates (readiness, encounter, receipt protection) and accumulates
// rises here instead of sending them. Only armed (online at least once in this save-file epoch)
// trackers accumulate, so solo play before the first connection and saved tables are never sent.
// The next online, non-encounter tables() pass flushes the queue through sst_world_learn.
typedef struct {
    uint8_t rose[SST_WORLD_BYTES];
    bool armed;
} SstSceneCatchup;
void sst_scene_catchup_reset(SstSceneCatchup *c); // save-file epoch edge and runtime reset
void sst_scene_catchup_arm(SstSceneCatchup *c);   // an online tables() pass ran in this epoch
bool sst_scene_catchup_pending(const SstSceneCatchup *c);
// One offline sample. `base` is the caller's live baseline (updated in place, exactly as the
// live pass would); returns the number of newly queued bits.
unsigned sst_scene_catchup_observe(SstSceneCatchup *c, uint16_t base[26][8], bool primed,
                                   const uint16_t now[26][8], bool encounter);
// Online flush: queued bits still owned in `now` and admitted by sst_world_learn (policy,
// receipt protection, not already known) are passed to send(). Empties the queue.
typedef void (*SstSceneCatchupSend)(unsigned bit, void *user);
unsigned sst_scene_catchup_flush(SstSceneCatchup *c, SstWorld *w, const uint16_t now[26][8],
                                 SstSceneCatchupSend send, void *user);

#define SST_ENEMIES 256
typedef struct {
    bool used, seen, provisional, defeat_clear;
    uint64_t key;
    uint32_t instance;
    uint16_t profile, health;
} SstEnemyTrack;
typedef struct {
    SstScene scene;
    uint32_t load, sequence;
    // IDs outlive the concurrent roster. Fixed u16 coverage avoids exhausted sender
    // slots after repeated joins, without forgetting old duplicate/generation guards.
    // Keep this state static or on the heap (about 526 KiB including actor records).
    uint8_t sender[65536 / 8];
    uint32_t received[65536];
    uint32_t sender_generation[65536];
    SstEnemyTrack actors[SST_ENEMIES];
    // key hash -> actors[] index + 1; a hint checked on use (zeroed or stale is valid), see observe_enemy.
    uint16_t hint[4 * SST_ENEMIES];
} SstEnemies;
typedef void (*SstEnemySend)(const SstEnemyEvent *, void *);
void sst_enemies_begin(SstEnemies *s, const SstScene *scene, uint32_t load);
// Called BEFORE receiving damage, on the guest thread; records local hits only.
void sst_enemies_observe(SstEnemies *s, uint64_t key, uint32_t instance, uint16_t profile,
                         uint16_t health, SstEnemySend send, void *user);
// Runtime observation also announces each newly spawned placed actor once. Peers with
// lower health answer that snapshot, including retained defeats in the same area visit.
// A first zero is provisional: wait for a positive native baseline before publishing
// its health or treating a later zero as a confirmed local defeat.
void sst_enemies_observe_live(SstEnemies *s, uint64_t key, uint32_t instance, uint16_t profile,
                             uint16_t health, SstEnemySend send, void *user);
// Returns the actor to mutate, with its reconciled health. Duplicates and other rooms are ignored.
SstEnemyTrack *sst_enemies_receive(SstEnemies *s, const SstEnemyEvent *event);
SstEnemyTrack *sst_enemies_exchange(SstEnemies *s, const SstEnemyEvent *event,
                                  SstEnemySend reply, void *user);
void sst_enemies_announce(SstEnemies *s, SstEnemySend send, void *user);
// A native defeat bit can confirm a removed actor if this same instance was
// previously seen alive with the bit clear. Missing actors alone prove nothing.
void sst_enemies_defeat_flags(SstEnemies *s, const uint8_t *flags, size_t size,
                              SstEnemySend send, void *user);

// Hold same-visit damage while native menus/events suspend actor mutation. Bounded FIFO;
// the caller clears it for offline/disabled/boss/trial states, and begins every valid tick.
#define SST_ENEMY_PENDING 512
typedef struct {
    SstScene scene;
    uint32_t load;
    unsigned count;
    bool overflow;
    SstEnemyEvent events[SST_ENEMY_PENDING];
    uint32_t instances[SST_ENEMY_PENDING];
} SstEnemyInbox;
void sst_enemy_inbox_begin(SstEnemyInbox *q, const SstScene *scene, uint32_t load);
bool sst_enemy_inbox_push(SstEnemyInbox *q, const SstEnemyEvent *event, uint32_t instance);
// Delivers in arrival order, clears the FIFO, and returns whether a refresh is needed.
typedef void (*SstHeldEnemyFn)(const SstEnemyEvent *, uint32_t instance, void *);
bool sst_enemy_inbox_flush(SstEnemyInbox *q, SstHeldEnemyFn apply, void *user);


// Render/UI -> guest-thread mailbox. Boss sync is permanently disabled.
typedef enum { SST_RECOVER_NONE, SST_RECOVER_SYNC, SST_RECOVER_RELOAD, SST_RECOVER_PEER } SstRecovery;
void sst_world_configure(bool progress, bool enemies);
void sst_world_options(bool *progress, bool *enemies);
// Repeated state refreshes preserve a queued navigation and its original deadline.
bool sst_world_merge_request(SstRecovery *pending, uint16_t *target, SstRecovery action, uint16_t peer);
void sst_world_request(SstRecovery action, uint16_t peer);
SstRecovery sst_world_take_request(uint16_t *peer);
void sst_world_status_set(bool boss, unsigned applied, unsigned enemies, const char *message);
void sst_world_status(char *out, size_t cap, bool *boss);
typedef enum { SST_REWARDS_READY, SST_REWARDS_OFFLINE, SST_REWARDS_LOADING,
    SST_REWARDS_DISABLED, SST_REWARDS_BOSS, SST_REWARDS_EVENT, SST_REWARDS_ACTION, SST_REWARDS_MENU, SST_REWARDS_TRIAL } SstRewardPause;
typedef struct {
    unsigned pending, other_dungeon, full_keys, conflicts, quest_choice, quest_ambiguous, pouch_wait, shop_wait, shop_order, sword_wait, song_wait;
    SstRewardPause pause;
} SstRewardStatus;
void sst_world_rewards_set(SstRewardStatus status);
SstRewardStatus sst_world_rewards(void);
bool sst_world_in_boss(void);
void sst_world_set_event(bool active);
uint8_t sst_world_pose_flags(void); // bit 7: boss encounter; bit 6: event/cutscene/native menu active
void sst_world_reset(void);
#ifdef __cplusplus
}
#endif
