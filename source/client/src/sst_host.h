// Player-hosted session. The hosting game joins this listener over loopback; three friends
// connect to the host's address. No separate server process is needed.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define SST_COOP_PLAYERS 4
// port=0 chooses an available port. Binds IPv4 on all interfaces unless SST_HOST_BIND is provided.
bool sst_host_start(uint16_t port, const char *room, char *why, size_t why_size);
void sst_host_stop(void);
uint16_t sst_host_port(void); // zero when stopped
const char *sst_host_address(void); // bound IPv4 address, empty when stopped; inspect with hosting UI

// Host controls. Safe from any thread; the host thread applies requests within one poll (~10 ms).
// The wire protocol is unchanged: removal and refusal are ordinary ERROR frames, which clients
// treat as final (no auto-reconnect). Only "Session full" is retried by clients.
#define SST_HOST_KICK_TEXT "Removed by the host"
#define SST_HOST_LOCKED_TEXT "Session locked by the host"
#define SST_HOST_TEXT 64 // == SST_STR
typedef struct {
    uint16_t id;
    char name[SST_HOST_TEXT], team[SST_HOST_TEXT];
    char stage[SST_HOST_TEXT]; // empty until the player reports an area
    uint8_t room, layer;
    uint64_t connected_ms; // age of this player's current connection
} SstHostPlayer;
// Joined players, including the hosting game's own loopback player (compare with sst_net_my_id()).
// A player being removed is no longer listed. Returns the count copied (0 when not hosting).
size_t sst_host_players(SstHostPlayer *out, size_t max);
// Sends ERROR "Removed by the host" (": reason" appended when given) and closes the connection.
// The player (its session, or a session new to the host under the same name + team, since a manual
// Join picks a new session) is refused with the same text for SST_HOST_KICK_HOLD_MS, including a
// client that missed the ERROR (full send queue). A session the host already knows as another
// player is never refused for sharing the name (unnamed clients all join as "Player"). The hold
// then lapses: Remove is not a ban. False when the ID is not a listed player, hosting is stopped
// or too many removals are pending.
#define SST_HOST_KICK_HOLD_MS 180000
bool sst_host_kick(uint16_t id, const char *reason);
// Locked: new players get ERROR "Session locked by the host" (final). Players joined when the
// lock was set may still reconnect (a dropped link, the host's own client: matched by session),
// except removed ones. A manual Join again (a new session) is matched by name + team and admitted
// in place of an admitted player who is not connected, or whose connection has sent nothing for
// SST_HOST_REJOIN_SILENT_MS (a link that died without a close): that connection is closed and the
// new one keeps its ID. A connected player heard from more recently is never replaced by a
// same-named newcomer. Each admitted entry then follows the new session. A join refused for
// another reason (session full) takes nobody's place and closes nobody.
#define SST_HOST_REJOIN_SILENT_MS 12000 // over two 5 s client PINGs, so a client on a loading screen is never replaced
void sst_host_lock(bool locked);
bool sst_host_locked(void);

#ifdef __cplusplus
}
#endif
