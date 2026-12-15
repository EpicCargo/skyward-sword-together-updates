// This PC's LAN addresses for the Multiplayer tab's hosting line ("Same network: 192.168.1.20:7623").
// Shown only locally: never sent over the network, logged or put in the diagnostics ZIP.
#ifndef SST_NETADDR_H
#define SST_NETADDR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SST_NETADDR_MAX_SHOWN 2
#define SST_NETADDR_SCAN 16          // adapter addresses looked at per refresh
#define SST_NETADDR_REFRESH_MS 10000 // the adapter list is read at most this often

// One IPv4 address of a network adapter, as the OS reports it.
typedef struct {
    uint8_t ip[4];
    bool up;          // adapter is up/running
    bool loopback;    // loopback adapter
    bool virt;        // known virtual switch (Hyper-V/WSL vEthernet, docker, ...): shown only if nothing better
} SstNetAddr;

typedef enum { SST_NETADDR_SKIP = 0, SST_NETADDR_PRIVATE, SST_NETADDR_TAILSCALE } SstNetAddrKind;

// RFC 1918 -> PRIVATE, 100.64.0.0/10 (Tailscale, CGNAT) -> TAILSCALE, else SKIP.
SstNetAddrKind sst_netaddr_kind(const uint8_t ip[4]);

// Up, non-loopback private addresses first (virtual switches last), then Tailscale; duplicates
// dropped, at most SST_NETADDR_MAX_SHOWN. Writes "192.168.1.20:7623 or 100.101.2.3:7623 (Tailscale)";
// "" when none qualifies. Returns how many addresses were written.
size_t sst_netaddr_format(const SstNetAddr *list, size_t n, uint16_t port, char *out, size_t cap);

typedef size_t (*SstNetAddrCollect)(SstNetAddr *out, size_t cap);

typedef struct {
    bool valid;
    uint64_t at_ms;
    uint16_t port;
    size_t n;
    SstNetAddr list[SST_NETADDR_SCAN];
    char text[96];
} SstNetAddrCache;

// Cached text for port: collect() runs only on first use or when SST_NETADDR_REFRESH_MS passed.
const char *sst_netaddr_cached(SstNetAddrCache *cache, uint16_t port, uint64_t now_ms, SstNetAddrCollect collect);

// The OS adapter list (GetAdaptersAddresses on Windows, getifaddrs elsewhere).
size_t sst_netaddr_collect(SstNetAddr *out, size_t cap);

// UI thread: this PC's LAN address text for the hosting port, or "" (then show the ipconfig hint).
const char *sst_netaddr_lan_text(uint16_t port);

#ifdef __cplusplus
}
#endif

#endif
