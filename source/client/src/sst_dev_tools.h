// Session-only developer controls. UI queues intent; only the game thread mutates the player.
#pragma once
#include "sst_net.h"
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct { bool moon_jump, noclip; float flight_speed; } SstDevControls;
typedef enum { SST_DEV_NONE, SST_DEV_DESTINATION, SST_DEV_PEER } SstDevRequestKind;
typedef struct {
    SstDevRequestKind kind; size_t destination; uint16_t peer; uint32_t serial;
    uint32_t connection_generation,presence_generation,peer_scene_generation;
    uint64_t queued_ms;
    SstScene peer_scene;
} SstDevRequest;
typedef struct {
    bool available, busy;
    uint32_t completed, rejected;
    char message[192];
} SstDevStatus;
SstDevControls sst_dev_controls(void);
void sst_dev_set_controls(SstDevControls controls);
bool sst_dev_queue_destination(size_t index);
bool sst_dev_queue_peer(uint16_t peer);
bool sst_dev_take_request(SstDevRequest *out);
SstDevStatus sst_dev_status(void);
void sst_dev_report(bool available, bool busy, const char *message);
void sst_dev_finish(bool success, const char *message);
void sst_dev_reset(void);
// Camera-relative free-flight displacement in world units. No guest pointers or writes.
bool sst_dev_flight_delta(const float view[12], int32_t x, int32_t y,
                         bool up, bool down, bool boost, float speed, double seconds, float out[3]);
// Moon jump, noclip and Teleport anywhere are available to every player (owner decision 2026-12-13,
// docs/debug-switches.md). Always true; engine patch 0125 still asks before drawing and applying them.
bool sst_dev_tools_unlocked(void);
// Test-only dev command 'sceneflag [<table 0-25>] <bit 0-127> <0|1>' (docs/debug-switches.md). Same gate as
// 'storyflag': LOCKED unless LARECOMP_DEBUG_DATA is set, so a release session never parses it. Without a
// table the request is for the live table (SST_SCENEFLAG_LIVE_TABLE); the engine refuses any other table
// than the live one. Outputs are written only on OK.
enum { SST_SCENEFLAG_LIVE_TABLE = 26 };
typedef enum { SST_SCENEFLAG_OK, SST_SCENEFLAG_LOCKED, SST_SCENEFLAG_USAGE } SstSceneflagParse;
SstSceneflagParse sst_dev_parse_sceneflag(const char *line, unsigned *table, unsigned *bit, unsigned *value);
// Debug, test and diagnostic environment switches a play session should not carry.
enum { SST_SWITCH_LOG = 1,       // extra log lines only
       SST_SWITCH_HEAVY = 2,     // can lower the frame rate
       SST_SWITCH_PROGRESS = 4,  // can change this save or what the team shares
       SST_SWITCH_TEST = 8 };    // scripted input, fault injection or test plumbing
typedef struct { const char *name; uint8_t risk; } SstDebugSwitch;
size_t sst_debug_switch_count(void);
const SstDebugSwitch *sst_debug_switch_at(size_t index);
// Names of the switches set in the environment, space separated (bounded by cap); returns how many
// are set and ORs their classes into *risk.
unsigned sst_debug_switches_active(char *names, size_t cap, unsigned *risk);
// One warning line for the log and ESC > Developer; empty and 0 when no switch is set.
unsigned sst_debug_switches_banner(char *text, size_t cap);
#ifdef __cplusplus
}
#endif
