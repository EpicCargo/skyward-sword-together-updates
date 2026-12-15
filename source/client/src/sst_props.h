// Bounded reviewed carried-object transport/state. No assets or native addresses.
#pragma once
#include "sst_net.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SST_PROPS 32
#define SST_PROP_PROFILE 0x1f0
#define SST_PROP_BIG_PROFILE 0x1f1
#define SST_PROP_BARREL_PROFILE 0x209
#define SST_PROP_FRESH_MS 1500
#define SST_PROP_WIRE_MAX 110
// Legacy0x32/0x34 carry only CARRY/PLACE. Phases3..6 travel only in the optional
// 0x36 lifecycle message (see sst_prop_event_encode) so older hosts never see them.
typedef enum {
    SST_PROP_CARRY = 1, SST_PROP_PLACE = 2,
    SST_PROP_THROW = 3,  // owner's in-flight sample after release; carries velocity
    SST_PROP_BREAK = 4,  // destroyed; a tombstone until every player leaves the area
    SST_PROP_DROP = 5,   // owner left the area while holding: restore pre-lift rest placement
    SST_PROP_REVOKE = 6  // host-only: this acquisition lost arbitration; release natively
} SstPropPhase;
typedef struct {
    uint16_t placed_id, profile;
    uint32_t params;
    uint8_t room, layer;
} SstPropKey;
typedef struct SstProp {
    SstScene scene;
    SstPropKey key;
    uint32_t sequence, pose_tick;
    SstPropPhase phase;
    float origin[3];
    int16_t yaw;
    float matrix[12], pos[3];
    int16_t rot[3];
    float velocity[3]; // THROW only (world units/s); zero otherwise; never sent on0x32/0x34
    uint16_t holder; // REVOKE only: host-chosen winning holder; zero otherwise
    uint16_t from; // transport-authenticated sender; never serialized
    uint32_t presence_generation; // transport-local sender incarnation; never serialized
    uint64_t received_ms; // transport-local arrival clock; never serialized
} SstProp;
bool sst_prop_key_equal(const SstPropKey *a, const SstPropKey *b);
// Exact reviewed profiles. Barrel low nibble0/F is Normal; NPC quest modes
// (params bits6..7 <=1), bomb, Type2 and Kraken barrels remain excluded.
bool sst_prop_profile_allowed(uint16_t profile, uint32_t params);
bool sst_prop_valid(const SstProp *p);
// Little-endian body; exact consumed length is required. Decode leaves output unchanged on error.
size_t sst_prop_encode(const SstProp *p, uint8_t *out, size_t capacity);
bool sst_prop_decode(const uint8_t *data, size_t size, SstProp *out);

typedef struct { bool seen; uint32_t sequence; } SstPropSequence;
typedef struct {
    bool used, has_target;
    SstProp target;
    uint32_t owner_generation;
    uint64_t received_ms, thrown_ms;
    SstPropSequence senders[SST_MAX_PLAYERS];
} SstPropTrack;
typedef struct { bool used, active; uint16_t id; uint32_t generation; } SstPropPeer;
typedef struct { uint16_t id; uint32_t generation; } SstPropPresence;
typedef struct {
    bool initialized, roster_bound;
    SstScene scene;
    uint32_t generation; // receiver's area/load incarnation, not sent
    SstPropPeer peers[SST_MAX_PLAYERS];
    SstPropTrack props[SST_PROPS];
} SstPropState;
void sst_props_reset(SstPropState *s);
// Changing room/layer/stage or local incarnation drops every target and replay watermark.
void sst_props_begin(SstPropState *s, const SstScene *scene, uint32_t generation);
// Bind the complete authenticated current-area roster, including the local sender.
// Unknown/departed incarnations cannot allocate slots after this call. Reordering
// preserves current streams' targets/watermarks; replacement clears only retired
// streams. Invalid input leaves state unchanged. An explicit roster authorizes its
// entries; packet updates alone never reauthorize a forgotten or departed peer.
bool sst_props_roster(SstPropState *s, const SstPropPresence *live, size_t count);
// Caller authenticates sender/team/scene incarnation. source_generation is the local presence
// incarnation attached by transport, never a field trusted from the wire. Lowest fresh carrying
// sender wins conflicts. PLACE needs the current owner or no target (initial announcement);
// a new CARRY may acquire a placed vase. Sequence is monotonic per sender and exact prop key.
bool sst_props_update(SstPropState *s, uint16_t sender, uint32_t source_generation,
                      const SstProp *p, uint64_t now_ms);
// CARRY expires after 1500ms; accepted PLACE lasts until begin/reset/forget or new acquisition.
// Legacy view: only CARRY/PLACE targets, so an existing bridge never misreads a lifecycle
// phase as a placement. THROW/BREAK/DROP read through sst_props_get_any.
bool sst_props_get(const SstPropState *s, const SstPropKey *key, uint64_t now_ms, SstProp *out);
// Marks this sender incarnation disconnected; late packets from it cannot reactivate targets.
void sst_props_forget(SstPropState *s, uint16_t sender, uint32_t source_generation);

// ---- Optional0x36 lifecycle extension (throw / break / room-change drop / host arbitration) ----
#define SST_PROP_EVENT_WIRE_MAX (SST_PROP_WIRE_MAX + 12)
#define SST_PROP_FLIGHT_MAX_MS 4000 // a THROW stream older than this without LAND/BREAK is ignored
#define SST_PROP_PREDICT_MS 100     // extrapolation horizon between flight samples
#define SST_PROP_CONTEST_MS 250     // near-simultaneous lift window: lowest ID wins
#define SST_PROP_REVOKE_MS 250      // per-contender REVOKE resend spacing
#define SST_PROP_HOLDS 128
// Conservative per-class validation bounds. These are wire-safety limits, NOT measured
// native physics; docs/object-sync-next.md lists the native values still to observe.
typedef struct {
    uint16_t profile;
    float hold_reach;    // max |object - holder origin| while CARRY
    float throw_reach;   // max |object - thrower origin| during THROW
    float throw_speed;   // max |velocity| (units/s)
} SstPropAdapter;
bool sst_prop_adapter(uint16_t profile, uint32_t params, SstPropAdapter *out);
// Validates phases THROW/BREAK/DROP/REVOKE plus PLACE (host snapshots only). Velocity must be
// zero except for THROW; holder must be zero except for REVOKE.
bool sst_prop_event_valid(const SstProp *p);
// Body = legacy layout with the event phase byte, then THROW velocity f32x3 or REVOKE holder u16.
size_t sst_prop_event_encode(const SstProp *p, uint8_t *out, size_t capacity);
bool sst_prop_event_decode(const uint8_t *data, size_t size, SstProp *out);
// Ballistic presentation between THROW samples, clamped to SST_PROP_PREDICT_MS past arrival.
// gravity is native world units/s^2 (negative Y); pass 0 for linear extrapolation.
bool sst_prop_flight_position(const SstProp *sample, uint64_t now_ms, float gravity, float out[3]);
// Any-phase view: CARRY/THROW while fresh; PLACE/DROP/BREAK persist until begin/reset.
bool sst_props_get_any(const SstPropState *s, const SstPropKey *key, uint64_t now_ms, SstProp *out);
// Host-originated (sender0) snapshot for a late arrival: BREAK always wins over a non-held
// target; PLACE only fills a key with no target. Live held streams are never overridden.
bool sst_props_snapshot(SstPropState *s, const SstProp *p, uint64_t now_ms);

// Sender-side ledger of this client's own outgoing object streams.
#define SST_PROP_LOCAL 8
typedef struct {
    bool used, revoked;
    SstPropKey key;
    uint32_t acquired; // sequence of the CARRY that began the current acquisition
    SstProp last;      // last event allowed onto the wire
} SstPropLocalTrack;
typedef struct {
    bool initialized;
    SstScene scene;
    SstPropLocalTrack tracks[SST_PROP_LOCAL];
} SstPropLocal;
void sst_prop_local_reset(SstPropLocal *l);
// Call before sending any own event. False means do not send: the acquisition was revoked and
// the native release is still pending (CARRY/THROW), or the revoked loser's PLACE/DROP/BREAK
// which must not move/destroy the winner's object (this also ends the revoked acquisition).
bool sst_prop_local_outgoing(SstPropLocal *l, const SstProp *p);
// Host REVOKE (sender0). True exactly once per affected acquisition: the caller must release the
// native held object now; later outgoing for that acquisition is suppressed.
bool sst_prop_local_revoke(SstPropLocal *l, const SstProp *revoke, uint16_t mine);
// The holder's own receiver state refused its CARRY (`refused`, already passed to outgoing()) and
// `active` is what that state holds for the key (sst_props_get_any). A resumed carrier (it paused;
// a teammate lifted the parked object and it has the higher ID, or a teammate broke it) sends
// nothing that reaches the host, so no REVOKE comes: the claim yields here instead. A claim that
// began in an earlier sample yields to a teammate's CARRY/THROW or to a BREAK. A fresh lift yields
// only to a teammate's live CARRY (taken out of the hands of a lower ID); during a teammate's
// THROW or after a BREAK it is just refused. True exactly once per held, unrevoked claim,
// with the same result as a REVOKE: the caller releases the native held object (a broken object is
// then deleted by the BREAK), and outgoing() suppresses the rest of the acquisition.
bool sst_prop_local_yield(SstPropLocal *l, const SstProp *refused, const SstProp *active, uint16_t mine);
// Before announcing a different area: emits DROP (sequence last+1) for every held, unrevoked
// key of the old area, then clears the ledger and adopts next. Returns the DROP count.
size_t sst_prop_local_leave(SstPropLocal *l, const SstScene *next, SstProp *drops, size_t capacity);
// Local defeat (health reached 0 while carrying): DROP (sequence last+1, last in-hand pose) for
// every held, unrevoked key and forget those tracks. The area and revoked tracks stay, so the
// Continue reload's leave() sends no second DROP. Returns the DROP count.
size_t sst_prop_local_release(SstPropLocal *l, SstProp *drops, size_t capacity);
// Local defeat latch. Kept apart from SstPropLocal, which leave/generation/offline resets wipe.
typedef struct { bool defeated; } SstPropDefeat;
// Feed every world tick with the FileMgr health. True exactly once when a readable health
// (max_health != 0) reaches 0; unreadable frames neither fire nor re-arm; health > 0 re-arms.
bool sst_prop_defeat_step(SstPropDefeat *d, bool readable, uint16_t health, uint16_t max_health);
// While defeated, CARRY/THROW must not reach the wire (no re-acquire after the defeat DROP).
// PLACE/BREAK of the natively released object still pass.
bool sst_prop_defeat_allows(const SstPropDefeat *d, SstPropPhase phase);

// Host arbitration: one holder per team/area/key, bounded, fail-open when full.
typedef struct {
    bool used, broken, has_settled;
    char team[SST_STR];
    SstScene scene; // normalized area
    SstPropKey key;
    uint16_t holder, revoked, placer;
    uint64_t acquired_ms, last_ms, revoked_ms;
    SstProp last;    // holder's latest accepted CARRY/THROW (REVOKE source)
    SstProp settled; // latest accepted PLACE or BREAK (late-arrival snapshot)
} SstPropHold;
typedef struct { SstPropHold holds[SST_PROP_HOLDS]; } SstPropArbiter;
typedef struct {
    bool forward;      // relay this event to the team/area
    bool revoke;       // send revoke_event (sender0) to revoke_to
    uint16_t revoke_to;
    SstProp revoke_event;
} SstPropVerdict;
typedef struct { char team[SST_STR]; SstScene scene; } SstPropSeat;
void sst_prop_arbiter_reset(SstPropArbiter *a);
// Caller has authenticated sender/team/area/pose. Rules: a fresh holder keeps the object; a
// lower-ID CARRY within SST_PROP_CONTEST_MS of acquisition takes it over (matching receivers'
// lowest-ID rule); every losing CARRY/THROW is suppressed and revoked. Non-holder
// PLACE/DROP/BREAK of a held object are suppressed. BREAK tombstones drop all later events.
SstPropVerdict sst_prop_arbitrate(SstPropArbiter *a, const char *team, uint16_t from,
                                  const SstProp *p, uint64_t now_ms);
// Holder left the area/session: holds end; settled placements and tombstones stay.
void sst_prop_arbiter_release(SstPropArbiter *a, uint16_t id);
// Forget every entry whose team/area has no occupant (native objects respawn on reload).
void sst_prop_arbiter_prune(SstPropArbiter *a, const SstPropSeat *occupied, size_t count);
// Sender0 PLACE/BREAK snapshots for an arrival into team/area.
void sst_prop_arbiter_snapshots(const SstPropArbiter *a, const char *team, const SstScene *scene,
                                void (*fn)(const SstProp *, void *), void *user);

#ifdef __cplusplus
}
#endif
