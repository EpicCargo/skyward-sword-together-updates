// Small on-screen co-op notices: link lost / reconnecting / reconnected, teammate joined / left.
// Pure state machine, no network or UI code: the caller samples the thread-safe sst_net_* snapshot
// once per frame on ONE thread (the engine's render thread) and passes it in with the clock. The
// network thread never touches this state, so it needs no lock. No wire protocol is involved.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "sst_net.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SST_NOTICE_SHOW_MS 4000      // visible time, counted from the first drawable frame
#define SST_NOTICE_FADE_MS 500       // fade out over the last part of the visible time
#define SST_NOTICE_LEAVE_SETTLE_MS 1500 // a roster drop must survive this long to be a real "left"
                                       // (covers a teammate's 1 s reconnect backoff)
#define SST_NOTICE_LINK_GRACE_MS 1000 // a link loss waits this long before it is shown: a quick
                                      // drop-and-restore becomes one "dropped briefly" notice
#define SST_NOTICE_FLAP_QUIET_MS 30000 // after a "dropped briefly" notice, further quick drops are silent
#define SST_NOTICE_REJOIN_MS 10000   // a teammate back this soon after "left" is "back", not "joined"
#define SST_NOTICE_ROSTER_SETTLE_MS 250 // peers listed right after a handshake (host JOIN replay) are not news
#define SST_NOTICE_UNSHOWN_MS 15000  // drop a notice that never became drawable (title, long loads)
#define SST_NOTICE_CATCHUP_SLOW_MS 1500 // in-game wait before a catch-up is announced
#define SST_NOTICE_CATCHUP_STALL_MS 250 // the game has not drained for this long: not waiting on the catch-up
#define SST_NOTICE_MAX 4
#define SST_NOTICE_TEXT 200

typedef enum {
    SST_NOTICE_NONE,
    SST_NOTICE_LINK_LOST,     // lost (or retries stopped) without automatic reconnect
    SST_NOTICE_RECONNECTING,  // lost; auto-reconnect is retrying
    SST_NOTICE_RECONNECTED,   // handshake completed again after an announced loss
    SST_NOTICE_PEER_JOINED,
    SST_NOTICE_PEER_LEFT,
    SST_NOTICE_JOIN_FAILED,   // a join that never reached ONLINE failed (retrying, or rejected for good)
    SST_NOTICE_UDP_BLOCKED,   // online, but the host never answered UDP: movement uses TCP
    SST_NOTICE_CATCHING_UP,   // a handshake catch-up has kept gameplay waiting SST_NOTICE_CATCHUP_SLOW_MS
    SST_NOTICE_CAUGHT_UP,     // that announced catch-up completed
    SST_NOTICE_SAVE_PAUSED,   // opt-in save binding: progress sharing paused in a different save file
    SST_NOTICE_SAVE_RESUMED,  // the bound file is back (or the player joined again) after an announced pause
} SstNoticeKind;

typedef struct { uint16_t id; char name[SST_STR]; } SstNoticePeer;

// One frame's view of the link. Fill status/failure/why from one sst_net_diag() snapshot.
// Roster changes (joined/left) seen while !in_game are dropped, not deferred: a join on the title
// screen is stale by the time gameplay starts. Link notices are deferred until drawable, and a
// notice deferred for SST_NOTICE_UNSHOWN_MS is dropped. While in_game with the menu open, roster
// notices are deferred like link notices.
typedef struct {
    SstStatus status;
    SstNetFailure failure;    // != NONE while ONLINE: the connection is being torn down
    char why[160];            // sst_net last error text (the reason shown in the Multiplayer tab)
    uint32_t generation;      // sst_net_generation(); changes on every handshake
    bool roster_valid;        // false: the generation moved while sampling; skip the roster diff
    int peer_count;
    SstNoticePeer peers[SST_MAX_PLAYERS];
    bool in_game;             // gameplay is running (not title/file select/loading); menu state ignored
    bool drawable;            // in_game, notices enabled and the menu is closed
    bool held;                // a cutscene, dialogue, native pause menu or death screen covers the
                              // HUD: notices wait (they are not dropped) until it ends
    unsigned udp_state;       // optional: sst_net_diag().udp_state (SstUdpState); 0 = off/unknown
    SstNetCatchup catchup;    // optional: sst_net_diag().catchup; all zero = no catch-up notices
    bool save_paused;         // optional: sst_world_save_guard() == SST_BIND_PAUSED
} SstNoticeSample;

typedef struct {
    SstNoticeKind kind;
    uint16_t peer;
    uint64_t born_ms, shown_ms; // shown_ms: first drawable frame, 0 until then
    uint64_t hold_until_ms;     // not shown before this (link-loss grace)
    char text[SST_NOTICE_TEXT];
} SstNotice;

typedef struct {
    bool started, drawable, in_game;
    SstStatus status;
    uint32_t generation;
    bool lost;                // a loss was announced; the next handshake says "reconnected"
    SstNetFailure join_failure; // failure class last announced for a join that has not reached ONLINE
    bool udp_noticed;         // UDP_BLOCKED already announced for this session (kept across reconnects)
    uint64_t lost_at_ms;      // when the announced loss happened
    uint64_t blip_ms;         // last "dropped briefly" notice (0: none)
    struct { uint16_t id; uint64_t at_ms; } left[SST_MAX_PLAYERS]; // recent "left" notices, for "is back"
    uint64_t roster_settle_ms; // until then, peers appearing after a handshake are part of its roster
    int peer_count;
    SstNoticePeer peers[SST_MAX_PLAYERS];
    struct { SstNoticePeer peer; uint64_t at_ms; bool used; } leaving[SST_MAX_PLAYERS];
    // Catch-up being followed: announced only after SST_NOTICE_CATCHUP_SLOW_MS of gameplay spent
    // waiting for it (time on the title screen or loading does not count), and "caught up" only
    // follows an announced one, so quick catch-ups stay silent.
    uint32_t catchup_serial;
    uint64_t catchup_wait_ms;  // in-game time spent waiting so far
    uint64_t catchup_last_ms;  // previous in-game sample while waiting (0: none)
    bool catchup_announced, catchup_closed;
    bool catchup_moving;       // last sample: the host is still sending, or the game is draining
    bool save_paused;          // a save-binding pause was announced and is still on
    int count;
    SstNotice notices[SST_NOTICE_MAX]; // oldest first
} SstNoticeState;

void sst_notice_init(SstNoticeState *s);
// Feed one sample. Call every frame, including while nothing is drawable.
void sst_notice_observe(SstNoticeState *s, const SstNoticeSample *sample, uint64_t now_ms);
// Copies the notices to draw this frame and returns how many: problems (link lost, join failed,
// UDP blocked) first, then the rest, each oldest first. Only returns anything when the last
// sample was drawable. When the queue is full, a new notice replaces the oldest one of the same
// or lower priority, so news never pushes out an unseen problem.
int sst_notice_visible(const SstNoticeState *s, uint64_t now_ms, SstNotice *out, int max);
// 1..0 opacity for a visible notice (fades over the last SST_NOTICE_FADE_MS).
float sst_notice_alpha(const SstNotice *n, uint64_t now_ms);
// True for kinds that report a problem (drawn first, kept over news when the queue is full).
bool sst_notice_is_problem(SstNoticeKind kind);
// True while anything is waiting or visible (the renderer must run its overlay pass).
bool sst_notice_pending(const SstNoticeState *s);

#ifdef __cplusplus
}
#endif
