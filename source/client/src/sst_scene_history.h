// Proof of scene changes already admitted by co-op, never a save-table snapshot.
#pragma once
#include "sst_world.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t bits[SST_WORLD_BYTES];
    bool dirty;
} SstSceneHistory;
typedef enum { SST_HISTORY_OK, SST_HISTORY_MISSING, SST_HISTORY_INVALID, SST_HISTORY_IO } SstHistoryResult;

// Only admitted, applied, non-receipt scene flags can become durable proof.
bool sst_scene_history_record(SstSceneHistory *history, const SstWorld *world, unsigned bit);
// A later policy/metadata decision can revoke old proof, never broaden it.
unsigned sst_scene_history_prune(SstSceneHistory *history, const SstWorld *world);
// Learn only proof still present in the local save. Does not queue local mutations.
unsigned sst_scene_history_recover(const SstSceneHistory *history,
                                  const uint8_t owned[SST_WORLD_BYTES], SstWorld *world);
// Fixed-size, versioned, checksummed file. Invalid/error loads leave memory unchanged.
SstHistoryResult sst_scene_history_load(SstSceneHistory *history, const char *path);
// Exclusive temporary file and atomic replacement; failures preserve the previous file.
bool sst_scene_history_save(SstSceneHistory *history, const char *path);

// Outage carry (docs/world-sync.md "Game restarted during an outage"). While the link is down the
// bridge keeps a small file next to the scene history with what a game restart would otherwise
// lose: offline scene rises not announced yet (plus whether catch-up was armed) and teammates'
// flags received but not applied yet, with the session they came from. Fixed size (about 2.6 KiB),
// versioned and checksummed; only reviewed shared bits are kept, so it can never grow or widen policy.
#define SST_OUTAGE_SESSION 400
typedef struct {
    uint8_t rose[SST_WORLD_BYTES];
    uint8_t pending[SST_WORLD_KINDS][SST_WORLD_BYTES];
    char session[SST_OUTAGE_SESSION]; // sst_net_session_key of the session ("" = never connected)
    uint8_t armed;
} SstOutageCarry;
// What a restart would lose now. Deterministic (zero padding), so memcmp detects a change.
void sst_outage_capture(SstOutageCarry *o, const SstSceneCatchup *c, const SstWorld *w, const char *session);
// Restored pending flags not handed to the world yet stay in the next file too.
void sst_outage_merge_pending(SstOutageCarry *dst, const SstOutageCarry *restored);
bool sst_outage_empty(const SstOutageCarry *o); // nothing queued, nothing pending, not armed
// New process, first ready gameplay frame: queue the carried rises and restore the arming. The
// flush still sends only bits set in the loaded save that pass sst_world_learn.
unsigned sst_outage_restore_scenes(const SstOutageCarry *o, SstSceneCatchup *c);
// First online pass: only when `session` is the carried one, the pending flags re-enter through
// sst_world_receive (policy, receipts) and are applied and announced like any received flag.
unsigned sst_outage_restore_pending(const SstOutageCarry *o, const char *session, SstWorld *w);
SstHistoryResult sst_outage_load(SstOutageCarry *o, const char *path);
bool sst_outage_save(const SstOutageCarry *o, const char *path); // atomic, like the history
bool sst_outage_remove(const char *path);                         // true if gone afterwards
#ifdef __cplusplus
}
#endif
