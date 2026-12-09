// Regular-enemy animation/action-state sync (optional ENEMY_ANIM 0x35).
// See docs/enemy-animation-sync.md. Pure policy and wire codec: no game pointers here. The
// engine bridge reads/writes the native fields and calls these functions on the guest thread.
#pragma once
#include "sst_world.h"
#ifdef __cplusplus
extern "C" {
#endif

#define SST_ANIM_TYPE 0x35
#define SST_ANIM_WIRE_SUFFIX 37 // bytes after stage/room/layer
#define SST_ANIM_WIRE_MAX (1 + 7 + 2 + SST_ANIM_WIRE_SUFFIX)
#define SST_ANIM_MAX_SPEED 600.0f   // frames per second, either direction
#define SST_ANIM_MAX_FRAME 65536.0f

// Owner cadence: changes are sent at once (at most one per actor per native tick), unchanged
// actors are refreshed so late joiners and dropped packets converge.
#define SST_ANIM_REFRESH_MS 250
#define SST_ANIM_MIN_GAP_MS 30
// Follower steering.
#define SST_ANIM_TIMEOUT_MS 600       // stop steering without fresh data (native AI continues)
#define SST_ANIM_EXTRAP_MS 400        // predict the owner frame for at most this long
#define SST_ANIM_FUTURE_MS 50         // network stamp slightly newer than the game clock
#define SST_ANIM_HANDOFF_MS 400       // previous owner may finish in-flight tracks
#define SST_ANIM_FRAME_DEADZONE 1.5f  // frames: native close enough, leave it alone
#define SST_ANIM_FRAME_SNAP 10.0f     // frames: beyond this, jump instead of nudging
#define SST_ANIM_FRAME_PULL 0.25f     // per-tick fraction of the remaining frame error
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
typedef struct {
    SstScene scene;
    uint32_t load;
    SstAnimSource actors[SST_ENEMIES];
} SstAnimSender;
void sst_anim_sender_begin(SstAnimSender *s, const SstScene *scene, uint32_t load);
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
} SstAnimTrack;
// How far the follower may override its local AI (engine capability, see the design note).
typedef enum {
    SST_ANIM_POLICY_FRAMES, // only re-phase the clip native AI already plays (no clip changes)
    SST_ANIM_POLICY_CLIPS,  // also force the owner's clip; ignores AI state (may fight local AI)
    SST_ANIM_POLICY_STATES, // mirror the owner's AI state first, then clips/frames once states agree
} SstAnimPolicy;
typedef struct {
    SstScene scene;
    uint32_t load;
    SstAnimPolicy policy;     // survives begin(); default (zero) is FRAMES
    unsigned latency_ms;      // one-way delay estimate (RTT/2) added to frame prediction; survives begin()
    uint16_t owner, previous_owner;
    uint64_t owner_since_ms;
    unsigned accepted, rejected, clip_switches, frame_snaps, state_changes; // diagnostics
    SstAnimTrack actors[SST_ENEMIES];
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
// so a native that refuses or overrides a change is not forced again every tick.
SstAnimCommand sst_anim_steer(SstAnimState *s, uint64_t key, uint32_t instance,
                              const SstAnimNative *native, uint64_t now);

void sst_anim_configure(bool enabled);
bool sst_anim_enabled(void);
#ifdef __cplusplus
}
#endif
