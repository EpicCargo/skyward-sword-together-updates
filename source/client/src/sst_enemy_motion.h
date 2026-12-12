// Regular enemy movement reconciliation. Native AI/animation remain in the local game.
#pragma once
#include "sst_world.h"
#ifdef __cplusplus
extern "C" {
#endif

#define SST_MOTION_CAPABLE 0x20
#define SST_MOTION_FRESH_MS 1500
#define SST_MOTION_TIMEOUT_MS 500
#define SST_MOTION_FUTURE_MS 50 // tolerate a network stamp just newer than this native-frame clock
// Follower smoothing (session 008). The sender emits about every 133 ms (100 ms gate on a
// 33 ms tick). The interpolation window follows the measured inter-arrival time, clamped.
#define SST_MOTION_INTERVAL_DEFAULT_MS 133
#define SST_MOTION_INTERP_MIN_MS 80
#define SST_MOTION_INTERP_MAX_MS 200
#define SST_MOTION_EXTRAP_MS 150    // bounded dead reckoning after the window, then hold
#define SST_MOTION_HANDOFF_MS 400   // previous owner may finish its in-flight tracks
#define SST_MOTION_SNAP_DISTANCE 1000.0f // larger jumps are teleports, not motion
bool sst_motion_valid(const SstEnemyMotion *m);
// Follower reconciliation (skel59). Native AI/animation keep driving the enemy; the
// owner's transform only corrects drift, so animation matches the movement it plays.
#define SST_MOTION_DEADZONE 60.0f   // native and owner agree closely enough: leave native alone
#define SST_MOTION_HARD_SNAP 450.0f // diverged too far (other target, knockback): adopt owner
#define SST_MOTION_PULL 0.15f       // per-tick fraction of the remaining offset
typedef enum { SST_MOTION_KEEP, SST_MOTION_NUDGE, SST_MOTION_SNAP } SstMotionReconcile;
SstMotionReconcile sst_motion_reconcile(const float native[3], const float target[3], float out[3]);
// Shared ownership rule (identical on host and clients): the lowest player id in the same team
// and exact stage/room/layer whose pose is fresh (<= 1500 ms), alive and motion-capable
// (pose flags & 0xe0 == 0x20: not boss, not event/menu, motion enabled).
bool sst_motion_eligible(uint8_t pose_flags, uint16_t health, uint64_t pose_ms, uint64_t now);
typedef struct {
    uint16_t id;
    const char *team;
    const SstScene *scene;
    uint64_t pose_ms;   // local receive time of the candidate's newest pose
    uint8_t pose_flags; // SstPose.equip_flags; only bits 5-7 matter here
    uint16_t health;
} SstMotionCandidate;
uint16_t sst_motion_pick_owner(const SstMotionCandidate *c, int count, const char *team,
                               const SstScene *area, uint64_t now);
// Sticky election: the incumbent (the player whose motion was accepted in this area within
// SST_MOTION_INCUMBENT_MS) keeps ownership while it stays eligible, so a lower ID that returns
// from a pause, cutscene or another room does not take over with stale enemies and snap everyone.
// Otherwise the lowest eligible ID, as before. incumbent 0 = none.
#define SST_MOTION_INCUMBENT_MS 1000
uint16_t sst_motion_pick_owner_sticky(const SstMotionCandidate *c, int count, const char *team,
                                      const SstScene *area, uint64_t now, uint16_t incumbent);
// Lowest eligible ID in this area. Players in other teams, cutscenes, bosses or with movement off
// cannot own the stream. A stale owner is replaced without moving anyone's player character.
uint16_t sst_motion_owner(uint16_t mine, bool eligible, const SstScene *area, const char *team,
                          const SstPlayer *players, int count, uint64_t now);
uint16_t sst_motion_owner_sticky(uint16_t mine, bool eligible, const SstScene *area, const char *team,
                                 const SstPlayer *players, int count, uint64_t now, uint16_t incumbent);
// Client join window. A client that just became eligible in an area (arrival, respawn, or any
// return while the game keeps calling the election) first listens for SST_MOTION_JOIN_MS before
// electing itself, so it learns the current owner from relayed movement instead of claiming the
// enemies with stale positions. *since/*since_area hold the window's start (0 = not eligible);
// returns true while this client is listening. Its own live incumbency never listens.
#define SST_MOTION_JOIN_MS 1200
bool sst_motion_join_listening(uint64_t *since, SstScene *since_area, uint16_t mine, bool eligible,
                               const SstScene *area, uint64_t now, uint16_t incumbent);
// A same-team roster player in this exact area whose state is unknown: it has not posed yet (it
// joined or entered the area and its first pose is still on the way), or its last pose is older
// than SST_MOTION_FRESH_MS. The second case is a return to a room the teammate never left: poses
// are relayed only inside one area, so the roster still holds the pose from the earlier visit.
// Such a teammate may be the owner or the lower ID, so a listening client is not alone.
bool sst_motion_area_pending(uint16_t mine, const SstScene *area, const char *team,
                             const SstPlayer *players, int count, uint64_t now);
// The client election with the join window. While listening the client defers to any other eligible
// player. With nobody else eligible it owns at once only when truly alone: if teammates are already
// in the area but have not posed (or not since this client came back), it waits out the window
// (owner 0), so whoever poses first does not win over a lower ID that joined together with it and
// then hold the area through incumbency, and a returning client does not claim over the owner.
uint16_t sst_motion_join_owner(uint16_t mine, bool eligible, bool listening, const SstScene *area,
                               const char *team, const SstPlayer *players, int count, uint64_t now,
                               uint16_t incumbent);
typedef struct {
    bool used, has_target, has_local, has_rate;
    uint64_t key;
    uint64_t base_ms;    // local time the current interpolation segment started
    uint64_t received_ms; // network receive time of the newest sample (500 ms timeout clock)
    uint32_t instance, sequence;
    uint32_t presence_generation;
    uint32_t interval_ms; // smoothed inter-arrival, clamped to the interpolation range
    uint16_t profile, from;
    float start[3], target[3], velocity[3];
    float rate[3];       // measured units per ms between the last two samples (extrapolation)
    float local[3];      // native transform observed while no remote sample was live
    int16_t start_rot[3], target_rot[3], local_rot[3];
} SstMotionTrack;
#define SST_MOTION_HINTS 1024u // power of two, 4x SST_ENEMIES
typedef struct {
    SstScene scene;
    uint32_t load;
    uint16_t owner, previous_owner;
    uint64_t owner_since_ms;
    unsigned owner_changes, accepted, rejected; // diagnostics
    SstMotionTrack actors[SST_ENEMIES];
    // Lookup hints: key hash -> actors[] index + 1 (0 = none). Only a hint: every hit is checked
    // against actors[], and a miss falls back to the full scan, so a zeroed or stale table is valid.
    uint16_t hint[SST_MOTION_HINTS];
} SstMotionState;
// Tracks survive an owner change (handoff): only a new load or area wipes them.
void sst_motion_begin(SstMotionState *s, const SstScene *scene, uint32_t load, uint16_t owner);
void sst_motion_begin_at(SstMotionState *s, const SstScene *scene, uint32_t load, uint16_t owner, uint64_t now);
void sst_motion_observe(SstMotionState *s, uint64_t key, uint32_t instance, uint16_t profile);
// Also records the native transform, so a follower's first remote sample blends from it.
void sst_motion_observe_at(SstMotionState *s, uint64_t key, uint32_t instance, uint16_t profile,
                           const float pos[3], const int16_t rot[3]);
bool sst_motion_receive(SstMotionState *s, const SstEnemyMotion *m, uint64_t now);
bool sst_motion_sample(const SstMotionState *s, uint64_t key, uint32_t instance, uint64_t now,
                        float pos[3], int16_t rot[3], float velocity[3]);
// The track a follower applies to actor (key, instance): used, has a target, same key and instance.
// Exactly the first match of a scan over actors[] (hinted O(1), full scan on a hint miss). No
// liveness check: sst_motion_sample still decides whether it is fresh enough to show.
const SstMotionTrack *sst_motion_track(const SstMotionState *s, uint64_t key, uint32_t instance);
void sst_motion_configure(bool enabled);
bool sst_motion_enabled(void);
#ifdef __cplusplus
}
#endif
