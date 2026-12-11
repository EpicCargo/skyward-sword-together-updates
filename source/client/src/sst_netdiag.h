// Network diagnostics log: a small ring of state-transition lines appended to sst-netdiag.log.
// The launcher's Save diagnostics ships that file (redacted); the ESC "Copy diagnostics" text
// stays the live snapshot. Lines are recorded on any thread without touching the disk; only
// sst_netdiag_flush (the network thread) writes, with no lock held, and drops lines when the
// write fails. Nothing personal is ever recorded: no host address, port is the only endpoint
// detail; no room, team or player name; no free text received from the host.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SST_NETDIAG_LINES 128
#define SST_NETDIAG_LINE 128
#define SST_NETDIAG_ROTATE_BYTES (256u * 1024u)
#define SST_NETDIAG_RTT_PERIOD_MS 30000u
#define SST_NETDIAG_FLUSH_MS 1000u
#define SST_NETDIAG_FILE "sst-netdiag.log"

// Host rejection classes; the host's text itself is never logged.
typedef enum { SST_NETDIAG_REJECT_NONE, SST_NETDIAG_REJECT_FULL, SST_NETDIAG_REJECT_PROTOCOL,
               SST_NETDIAG_REJECT_OTHER } SstNetDiagReject;

// One view of the client state; sst_netdiag_note logs only the fields that changed.
typedef struct {
    uint8_t status;         // SstStatus
    uint8_t phase;          // SstNetPhase
    uint8_t failure;        // SstNetFailure (logged when failure_serial advances)
    uint8_t udp_state;      // SstUdpState
    uint8_t reject;         // SstNetDiagReject
    bool auto_reconnect;
    unsigned failure_serial; // advances on every recorded failure, so a repeated class is logged again
    unsigned attempts;       // TCP connect attempts this session
    unsigned retry_in_s;     // backoff wait while phase is BACKOFF
    int roster;              // remote players visible (count only)
} SstNetDiagSnap;

// Thread safe; never touches the disk. now_ms is sst_now_ms().
void sst_netdiag_note(const SstNetDiagSnap *snap, uint64_t now_ms);
void sst_netdiag_rtt(unsigned rtt_ms);  // one round-trip sample for the 30 s summary
void sst_netdiag_event(const char *fmt, ...)
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;
// Forget the previous snapshot (a new session): the next note logs every field once.
void sst_netdiag_session(void);

// Network thread only. Appends pending lines when force, when SST_NETDIAG_FLUSH_MS passed since the
// last flush, or when the ring is half full. Returns false when pending lines were dropped.
bool sst_netdiag_flush(uint64_t now_ms, bool force);

// Log file. NULL: SST_NETDIAG_LOG from the environment ("off" or "0" disables; empty or unset means
// SST_NETDIAG_FILE in the working directory, which the engine makes the data folder). "" disables.
void sst_netdiag_set_path(const char *path);
// Tests: drop the ring, counters and path override.
void sst_netdiag_reset(void);
typedef struct { unsigned recorded, written, dropped_write, dropped_ring, rotations; } SstNetDiagStats;
SstNetDiagStats sst_netdiag_stats(void);
const char *sst_netdiag_failure_name(unsigned failure);

#ifdef __cplusplus
}
#endif
