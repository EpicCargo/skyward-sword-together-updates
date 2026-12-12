// Player-facing teammate summary for the Multiplayer tab: area name, distance and status.
// Pure: derived only from the SstPlayer snapshot already received (SCENE + POSE), so it needs no
// wire fields and no protocol change. Any thread; no locks, allocation or I/O.
#pragma once
#include "sst_net.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

// A same-area pose older than this means the teammate stopped sending: a dropped link that has
// not timed out yet, a reconnect in progress or a long load. Poses normally arrive at ~30 Hz.
#define SST_TEAMMATE_SILENT_MS 3000u
// Game units per metre for the distance readout (Link is about 1.8 m and ~180 units tall).
#define SST_TEAMMATE_UNITS_PER_M 100.0f

typedef enum {
    SST_TEAMMATE_PLAYING,      // same area, fresh pose, normal play
    SST_TEAMMATE_CARRYING,     // same area, holding a pot/barrel (pose context bits)
    SST_TEAMMATE_EVENT,        // same area, cutscene/dialogue or game map/inventory (bit 6)
    SST_TEAMMATE_BOSS,         // boss encounter (bit 7, or a catalogued boss arena elsewhere)
    SST_TEAMMATE_TRIAL,        // Silent Realm trial stage
    SST_TEAMMATE_DEFEATED,     // same area, health 0
    SST_TEAMMATE_SILENT,       // same area but no pose for SST_TEAMMATE_SILENT_MS
    SST_TEAMMATE_ELSEWHERE,    // another area: poses are area scoped, so no live state
    SST_TEAMMATE_NOT_IN_GAME,  // connected, no area yet (title screen or first load)
    SST_TEAMMATE_LINK_DOWN     // your own link is not online; the roster may be out of date
} SstTeammateStatus;

typedef struct {
    SstTeammateStatus status;
    bool same_area;      // same stage, room and layer as you
    bool has_distance;   // same area, both positions known; distance_m is valid
    float distance_m;
} SstTeammateView;

// local_scene/local_pos may be NULL when you are not in gameplay. now_ms uses sst_now_ms().
SstTeammateView sst_teammate_view(const SstPlayer *peer, bool online, const SstScene *local_scene,
                                  const float local_pos[3], uint64_t now_ms);
// Short, stable English text for the status ("Playing", "In a cutscene or menu", ...).
const char *sst_teammate_status_text(SstTeammateStatus status);

#ifdef __cplusplus
}
#endif
