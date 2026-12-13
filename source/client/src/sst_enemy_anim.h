// Regular-enemy animation/action-state sync (optional ENEMY_ANIM 0x35).
// See docs/enemy-animation-sync.md. Pure policy and wire codec: no game pointers here. The
// engine bridge reads/writes the native fields and calls these functions on the guest thread.
#pragma once
#include "sst_world.h"
#ifdef __cplusplus
extern "C" {
#endif

#define SST_ANIM_TYPE 0x35
#define SST_ANIM_WIRE_SUFFIX 41 // bytes after stage/room/layer
#define SST_ANIM_WIRE_MAX (1 + 7 + 2 + SST_ANIM_WIRE_SUFFIX)
#define SST_ANIM_MAX_SPEED 600.0f   // frames per second, either direction
#define SST_ANIM_MAX_FRAME 65536.0f

// Owner cadence: changes are sent at once (at most one per actor per native tick), unchanged
// actors are refreshed so late joiners and dropped packets converge.
#define SST_ANIM_REFRESH_MS 250
#define SST_ANIM_MIN_GAP_MS 30
#define SST_ANIM_OBSERVE_GAP_MS 250   // owner observations further apart do not measure a speed
// Follower steering.
#define SST_ANIM_TIMEOUT_MS 600       // stop steering without fresh data (native AI continues)
// Predict the owner frame for as long as steer() accepts a sample (timeout + latency compensation).
// A shorter cap made one lost 250 ms refresh pull followers several frames behind the owner.
#define SST_ANIM_EXTRAP_MS (SST_ANIM_TIMEOUT_MS + SST_ANIM_LATENCY_MAX_MS)
#define SST_ANIM_FUTURE_MS 50         // network stamp slightly newer than the game clock
#define SST_ANIM_HANDOFF_MS 400       // previous owner may finish in-flight tracks
// Frame steering uses hysteresis so a follower does not write on every tick (each native setFrame
// also re-syncs the actor's sound source): an error above the dead zone starts a correction, which
// continues until the error is back inside SST_ANIM_FRAME_RELEASE; then nothing is written until the
// error leaves the dead zone again.
#define SST_ANIM_FRAME_DEADZONE 1.5f  // frames: engage threshold; inside it an idle track is left alone
#define SST_ANIM_FRAME_RELEASE 0.5f   // frames: a correction stops once the error is this small
#define SST_ANIM_FRAME_SNAP 10.0f     // frames: beyond this, jump instead of nudging
#define SST_ANIM_FRAME_PULL 0.6f      // per-write fraction of the frame error while correcting
#define SST_ANIM_FRAME_STEP_MAX 2.0f  // frames: largest single NUDGE (the old 25% pull peaked at 2.1)
#define SST_ANIM_FRAME_EPSILON 0.01f  // frames: a write closer than this to native changes nothing
#define SST_ANIM_FRAME_REPEAT_MS 300  // an identical frame target may be proposed again after this
#define SST_ANIM_SWITCH_COOLDOWN_MS 200 // re-force the same owner clip at most this often
#define SST_ANIM_STATE_HOLD_MS 100    // owner state must persist this long before mirroring
#define SST_ANIM_STATE_COOLDOWN_MS 500
#define SST_ANIM_BLEND_FRAMES 4.0f    // suggested native blend for a clip change
#define SST_ANIM_LATENCY_MAX_MS 150   // cap on the configured one-way latency compensation

bool sst_anim_valid(const SstEnemyAnim *a);
// Body without the relay's sender ID. Returns bytes written, 0 if invalid or too small.
size_t sst_anim_encode(const SstEnemyAnim *a, uint8_t *out, size_t cap);
// Exact-length decode of a body without sender ID; validates the result.
bool sst_anim_decode(const uint8_t *body, size_t n, SstEnemyAnim *out);

// What the bridge reads from one native enemy each tick.
typedef struct {
    uint32_t state, clip; // opaque references, 0 = unknown/unreadable
    uint8_t mode;
    float frame, length;
    float rate; // AnmObj update rate (+0x2C); the sender clamps anything outside 0.25..4 to 0 = unknown
} SstAnimNative;
bool sst_anim_native_valid(const SstAnimNative *n);

// ---- Owner side --------------------------------------------------------------------------
typedef struct {
    bool used, has_prev, has_speed, speed_pending; // pending: a new clip's first rate not yet sent
    uint64_t key;
    uint32_t instance, sequence;
    uint16_t profile;
    SstAnimNative prev;
    uint64_t prev_ms, sent_ms;
    uint8_t state_serial, clip_serial;
    float speed;
} SstAnimSource;
// Lookup hints: key hash -> actors[] index + 1 (0 = none), as SstMotionState. Every hit is checked
// against actors[] and a miss falls back to the full scan, so a zeroed or stale table is valid.
#define SST_ANIM_HINTS 1024u // power of two, 4x SST_ENEMIES
typedef struct {
    SstScene scene;
    uint32_t load;
    SstAnimSource actors[SST_ENEMIES];
    uint16_t hint[SST_ANIM_HINTS];
} SstAnimSender;
void sst_anim_sender_begin(SstAnimSender *s, const SstScene *scene, uint32_t load);
// Menu/event pause: forget observations and rates but keep each actor's sequence and serials, so
// followers (which still hold the last sample) accept the next packet on resume. The engine does
// not call this while another player owns the area; observe() handles that gap by itself
// (SST_ANIM_OBSERVE_GAP_MS): serials and change detection continue, only the speed is re-measured.
void sst_anim_sender_pause(SstAnimSender *s);
// Feed one native observation. Returns true and fills *out when a packet should be sent now.
bool sst_anim_sender_observe(SstAnimSender *s, uint64_t key, uint32_t instance, uint16_t profile,
                             const SstAnimNative *native, uint64_t now, SstEnemyAnim *out);

// ---- Follower side -----------------------------------------------------------------------
typedef struct {
    bool used, has_target, has_applied_clip, has_applied_state;
    uint64_t key;
    uint32_t instance, presence_generation;
    uint16_t profile;
    SstEnemyAnim target;      // newest owner sample; target.received_ms is its arrival time
    uint64_t state_since_ms;  // local time the current (state, state_serial) was first seen
    uint64_t applied_clip_ms, applied_state_ms;
    uint8_t applied_clip_serial, applied_state_serial;
    uint32_t applied_clip, applied_state;
    // Rate mirroring (sst_anim_rate_to_write): what we last wrote for which owner clip instance.
    bool has_applied_rate;
    uint8_t rate_clip_serial;
    uint32_t rate_clip;
    float applied_rate;
    uint64_t applied_rate_ms, rate_hold_until_ms;
    // Frame-write hysteresis and repeat guard (per owner clip instance).
    bool correcting, has_frame_cmd;
    float frame_cmd;          // last NUDGE/SET_FRAME target (wrapped/clamped): not re-proposed
    uint64_t frame_cmd_ms;    // within SST_ANIM_FRAME_REPEAT_MS
} SstAnimTrack;
// How far the follower may override its local AI (engine capability, see the design note).
typedef enum {
    SST_ANIM_POLICY_FRAMES, // only re-phase the clip native AI already plays (no clip changes)
    SST_ANIM_POLICY_CLIPS,  // also force the owner's clip; ignores AI state (may fight local AI)
    SST_ANIM_POLICY_STATES, // mirror the owner's AI state first, then clips/frames once states agree
    SST_ANIM_POLICY_LOOPS,  // like FRAMES, but only looping clips: one-shots (attack, damage) stay
                            // entirely with the local AI, so no write crosses a frame it tests for
} SstAnimPolicy;
typedef struct {
    SstScene scene;
    uint32_t load;
    SstAnimPolicy policy;     // survives begin(); default (zero) is FRAMES
    unsigned latency_ms;      // one-way delay estimate (RTT/2) added to frame prediction; survives begin()
    uint16_t owner, previous_owner;
    uint64_t owner_since_ms;
    unsigned accepted, rejected, clip_switches, frame_snaps, state_changes; // diagnostics
    unsigned frame_nudges, oneshot_skips;                                    // diagnostics
    unsigned rate_writes, rate_overrides;                                    // diagnostics
    SstAnimTrack actors[SST_ENEMIES];
    uint16_t hint[SST_ANIM_HINTS]; // see SstAnimSender
} SstAnimState;
// Same lifetime rules as SstMotionState: a new load/area wipes tracks, an owner change keeps them.
void sst_anim_begin_at(SstAnimState *s, const SstScene *scene, uint32_t load, uint16_t owner, uint64_t now);
void sst_anim_observe(SstAnimState *s, uint64_t key, uint32_t instance, uint16_t profile);
bool sst_anim_receive(SstAnimState *s, const SstEnemyAnim *a, uint64_t now);
// Owner frame predicted `age_ms` after the sample: wraps loops, clamps one-shots.
float sst_anim_predict(const SstEnemyAnim *a, uint64_t age_ms);
// Signed shortest frame error target-native (wrapped for loops).
float sst_anim_frame_error(float target, float native, float length, bool loop);

typedef enum {
    SST_ANIM_NONE,      // no live owner data: leave native AI/animation alone
    SST_ANIM_KEEP,      // native already matches
    SST_ANIM_NUDGE,     // same clip, small drift: write frame
    SST_ANIM_SET_FRAME, // same clip, large drift or restart: write frame
    SST_ANIM_SET_CLIP,  // different clip: native setAnm(clip, mode, blend) then frame
} SstAnimAction;
typedef struct {
    SstAnimAction action;
    bool change_state;    // owner's state differs persistently: mirror it (engine phase 2)
    uint32_t state, clip;
    uint8_t mode;
    float frame, blend, speed;
} SstAnimCommand;
// Decide what to do with one native enemy this tick. Records applied clips/states in the track
// so a native that refuses or overrides a change is not forced again every tick. NONE unless the
// sample came from the elected owner (or the previous one within SST_ANIM_HANDOFF_MS). A one-shot
// the owner has finished never moves the follower's frame (KEEP): it would skip a local run.
SstAnimCommand sst_anim_steer(SstAnimState *s, uint64_t key, uint32_t instance,
                              const SstAnimNative *native, uint64_t now);

void sst_anim_configure(bool enabled);
bool sst_anim_enabled(void);

// ---- Engine bridge helpers (pure; the engine supplies guest reads) --------------------------
// Per-profile native layout (offsets inside the actor, SSHD 1.0.0). Only profiles listed in
// sst_enemy_anim_layouts.inc that pass sst_anim_layout_valid() are ever read or written by the
// bridge. Add a row only once a profile's offsets are confirmed live (probe 0060 plus its
// initializeState_* code); never add a guessed row.
typedef struct {
    uint16_t profile;
    uint32_t wrapper;      // d3d::AnmMdlWrapper (m3d::mdlAnmChr) holding the body animation
    uint32_t state_id;     // sStateMgr_c::mpStateID (manager +0x60)
    uint32_t state_owner;  // mFactory.mState.mpOwner (manager +0x20): must equal the actor
    const char *state_class; // state names must be "<state_class>::StateID_<name>"
    const char *evidence;  // where the offsets were confirmed (required)
} SstAnimLayout;
#define SST_ANIM_ACTOR_SPAN 0x10000u // offsets must lie inside this much of the actor
#define SST_ANIM_MGR_OWNER 0x20      // sStateMgr_c: mpOwner and mpStateID offsets
#define SST_ANIM_MGR_STATE 0x60
// Structural checks of one row: regular (non-boss) enemy profile, 8-aligned non-zero offsets inside
// SST_ANIM_ACTOR_SPAN, mpStateID - mpOwner == 0x40, the wrapper's read range (through the anmChr_c
// mode word) clear of the state manager, "dAc..._c" class name and a non-empty evidence note.
bool sst_anim_layout_valid(const SstAnimLayout *l);
unsigned sst_anim_layout_count(void);                  // rows in the table (valid or not)
const SstAnimLayout *sst_anim_layout_at(unsigned i);   // NULL past the end
unsigned sst_anim_layout_problems(void);               // invalid rows + duplicate profiles (0 = good)
const SstAnimLayout *sst_anim_layout(uint16_t profile); // NULL: profile not supported (or its row invalid)
// Offsets inside the HD mdlAnmChr wrapper / anmChr_c record / nw4r AnmObjChrRes.
#define SST_ANIM_WRAP_MDL_FILE 0x08 // ResFile mMdlFile
#define SST_ANIM_WRAP_ANM_FILE 0x10 // ResFile mAnmFile
#define SST_ANIM_WRAP_ANM 0x58      // anmChr_c mAnm
#define SST_ANIM_REC_OBJ 0x08       // banm_c::mpAnmObj
#define SST_ANIM_REC_END 0x48       // fanm_c::mEndFrame
#define SST_ANIM_REC_MODE 0x54      // fanm_c::mPlayState (u8)
#define SST_ANIM_OBJ_FRAME 0x28     // AnmObjChrRes FrameCtrl frame (what GetFrame returns)
#define SST_ANIM_OBJ_RATE 0x2c      // AnmObjChrRes FrameCtrl update rate
#define SST_ANIM_OBJ_RES 0x40       // AnmObjChrRes ResAnmChr (points at "CHR0")
// Accepts exactly "<cls>::StateID_<name>" with [A-Za-z0-9_] parts.
bool sst_anim_state_name_ok(const char *name, const char *cls);
// Clip reference: CHR0 offset inside mAnmFile, or bit31|offset inside mMdlFile; 0 = unprovable.
uint32_t sst_anim_clip_ref(uint64_t chr0, uint64_t anm_file, uint64_t mdl_file);
// "frames" (default/NULL/empty), "loops", "clips", "states"; false for anything else.
bool sst_anim_policy_parse(const char *text, SstAnimPolicy *out);
// Final frame for the native setFrame of a NUDGE/SET_FRAME command. False when nothing should be
// written: another action, a different clip/mode/length than native, or a non-finite result.
// Loops wrap into [0,length), one-shots clamp to [0,length-1] like fanm_c::play. Also false when the
// result is within SST_ANIM_FRAME_EPSILON of the native frame (a no-op write still re-syncs sound).
bool sst_anim_frame_to_write(const SstAnimCommand *c, const SstAnimNative *native, float *out);
// Rate mirroring (engine: AnmMdlWrapper::setRate; opt-in setting or SST_ENEMY_RATE=1). The wire carries the
// owner's native AnmObj rate (+0x2C, frames per game frame); followers copy it directly, so an owner
// whose game runs below 30 fps does not slow followers down. Only when the owner rate is unknown (0)
// is the wall-clock speed (frames per second) converted at SST_ANIM_RATE_FPS as a fallback.
#define SST_ANIM_RATE_FPS 30.0f          // native rate 1.0 == this many frames per second
#define SST_ANIM_RATE_DEADBAND 0.02f     // |owner rate - native rate| below this: leave it
#define SST_ANIM_RATE_MIN 0.25f
#define SST_ANIM_RATE_MAX 4.0f
#define SST_ANIM_RATE_COOLDOWN_MS 500    // at most one setRate per actor per this
#define SST_ANIM_RATE_SETTLE_MS 500      // new owner clip: let the owner's speed EMA settle first
#define SST_ANIM_RATE_HOLD_MS 2000       // native AI changed the rate under us: back off this long
// Rate for setRate after a KEEP/NUDGE/SET_FRAME command of the same looping clip and mode as native.
// Target: owner native rate when known, else owner speed / SST_ANIM_RATE_FPS.
// False when nothing should be written: other action/clip/mode, target <= 0 or out of range,
// within the dead band, settling, cooldown, or backing off because native AI rewrote the rate since our
// last write (that write is then forgotten, so native AI wins for SST_ANIM_RATE_HOLD_MS).
// Records the write in the track; call setRate only when it returns true.
bool sst_anim_rate_to_write(SstAnimState *s, uint64_t key, uint32_t instance, const SstAnimCommand *c,
                            const SstAnimNative *native, float native_rate, uint64_t now, float *out);
// The bridge did not make the write (dry run, failed re-validation): forget it without counting a
// native override, and wait SST_ANIM_RATE_HOLD_MS before proposing it again.
void sst_anim_rate_unapply(SstAnimState *s, uint64_t key, uint32_t instance, uint64_t now);
// Rate mirroring was switched off (setting or SST_ENEMY_RATE) while anim sync stays on: forget every
// track's rate bookkeeping so a later re-enable starts fresh (no false native-override hold). A rate
// already written stays on the enemy until native AI sets its own, as when the owner stops sending.
void sst_anim_rate_forget(SstAnimState *s);
// Anim sync is off (or this client is neither owner nor follower): pause the sender (sequences and
// serials kept, so followers accept its next packet) and drop every follower track and target, so
// nothing stale is steered after a re-enable. Keeps the policy. NULL arguments are ignored.
void sst_anim_reset(SstAnimSender *tx, SstAnimState *rx);
#ifdef __cplusplus
}
#endif
