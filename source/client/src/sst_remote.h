// Render-thread snapshot shared by the world renderer and labels.
// Threads (tests/remote_thread_test.c runs this under TSan, `make tsan-test`):
// - Render thread only (the guest thread that runs backend_execute and backend_present; the
//   Vulkan backend is single-owner too): sst_remote_frame, sst_remote_network_sample,
//   sst_remote_sample, sst_remote_carry_drawn, sst_remote_body_drawn/body_shown (display_mu),
//   sst_remote_reset. They share the unlocked
//   interpolation state (slots, last_local, frame_*); calling one from another thread races.
//   Exception, engine side: menu_keyboard_run (name entry) re-presents from the game thread, and
//   backend_present then runs sst_frame and, if g_kbd leaves 1 mid-frame, sst_overlay_draw there.
// - Any thread: sst_remote_displayed, sst_remote_carry_displayed (display_mu snapshot).
// - sst_remote_reset also runs from RT_ON_RESET on the main thread, after every guest thread
//   has been joined.
#pragma once
#include "sst_net.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    uint16_t id;
    char name[SST_STR];
    SstPose pose;
    uint32_t presence_generation; // local incarnation, never a wire field
    uint32_t tick_a, tick_c; // displayed bracket of wire ticks (streamed skeleton interpolation)
    float tick_t;
} SstRemote;
// Drop stale/invalid poses, reset interpolation on scene changes and reclaim departed slots.
int sst_remote_sample(const SstScene *local, const SstPlayer *players, int count, double now_ms,
                      SstRemote *out, int capacity);
void sst_remote_reset(void);
// Render thread: update once per presented-frame identity, independently of
// avatar geometry and name labels. NULL scene clears the snapshot. After this
// lifecycle starts, network_sample only copies this frame's immutable result.
void sst_remote_frame(const SstScene *local, uint64_t frame);
int sst_remote_network_sample(const SstScene *local, SstRemote *out, int capacity);
// Immutable copy of the render thread's most recent interpolated pose. Safe on
// the guest thread; never advances or reads the mutable interpolation buffers.
bool sst_remote_displayed(const SstScene *scene, uint16_t id, uint32_t presence,
                          SstPose *out);
// Renderer receipt for an actually emitted skinned carry body. NULL rendered
// invalidates a previously drawn carry when replay becomes unavailable/neutral.
// A prepared/network pose alone cannot authorize a held native object.
void sst_remote_carry_drawn(const SstScene *scene, const SstRemote *source,
                           const SstPose *rendered);
bool sst_remote_carry_displayed(const SstScene *scene, uint16_t id, uint32_t presence,
                              SstPose *out);
// Renderer receipt for an actually emitted skinned body draw of this peer (streamed skeleton or
// replay fallback), from the same draw site as sst_remote_carry_drawn. Sampling alone is no body:
// a peer that keeps sending poses while its skeleton is stale and the replay has no clip draws
// nothing. sst_remote_body_shown is true while the last receipt for this id and presence (same
// link generation and frame scene) is at most SST_REMOTE_TAG_GRACE_MS old; the name tag uses it so
// the tag follows the drawn body and frame-to-frame gaps do not flicker it. Render thread.
#define SST_REMOTE_TAG_GRACE_MS 250
void sst_remote_body_drawn(const SstScene *scene, const SstRemote *source);
// exec.c draw site: which emitted peer body draws carry that receipt. fp_replay is the first-person
// world replay; forced is a source74 forced Link draw (drawn while the local player is in first
// person); visible_pass is a colour/depth-writing pass; own_fp is the local first-person action.
// A natural depth-only or first-person own-Link pass is no visible body; every other draw is.
static inline bool sst_remote_body_receipt(bool fp_replay, bool forced, bool visible_pass, bool own_fp) {
    return fp_replay || forced || (visible_pass && !own_fp);
}
bool sst_remote_body_shown(const SstScene *scene, uint16_t id, uint32_t presence);
// Opt-in "hide teammates during my cutscenes" (SST_HIDE_PEERS_IN_EVENTS / Multiplayer tab).
// The game tick reports hide = opt-in && local scripted event (cutscene or NPC dialogue; not the
// map/inventory pause or a trial stage), and false on every tick it cannot read Link. While set
// and fresh, sst_remote_network_sample returns no peers (bodies and labels snap out); the pose
// buffers keep running, so peers snap back on the first frame after it clears. A report older
// than SST_REMOTE_EVENT_HIDE_MS counts as cleared, so a missed update never keeps peers hidden.
// Any thread (atomics). Guest-thread state (sst_remote_displayed, carry receipts) is unchanged.
#define SST_REMOTE_EVENT_HIDE_MS 500
void sst_remote_set_event_hide(bool hide);
bool sst_remote_event_hidden(void);
#ifdef __cplusplus
}
#endif
