// This PC's LAN addresses for the Multiplayer tab (sst_netaddr.h). Local display only: nothing here
// is sent, logged or written to diagnostics.
#include "sst_netaddr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#else
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <time.h>
#endif

SstNetAddrKind sst_netaddr_kind(const uint8_t ip[4]) {
    if (ip[0] == 10) return SST_NETADDR_PRIVATE;
    if (ip[0] == 172 && (ip[1] & 0xF0) == 16) return SST_NETADDR_PRIVATE;
    if (ip[0] == 192 && ip[1] == 168) return SST_NETADDR_PRIVATE;
    if (ip[0] == 100 && (ip[1] & 0xC0) == 64) return SST_NETADDR_TAILSCALE;
    return SST_NETADDR_SKIP;
}

// 0: private on a real adapter, 1: Tailscale, 2: private on a virtual switch, -1: never shown.
static int tier(const SstNetAddr *a) {
    if (!a->up || a->loopback) return -1;
    switch (sst_netaddr_kind(a->ip)) {
    case SST_NETADDR_PRIVATE: return a->virt ? 2 : 0;
    case SST_NETADDR_TAILSCALE: return 1;
    default: return -1;
    }
}

size_t sst_netaddr_format(const SstNetAddr *list, size_t n, uint16_t port, char *out, size_t cap) {
    if (!out || !cap) return 0;
    out[0] = 0;
    const SstNetAddr *shown[SST_NETADDR_MAX_SHOWN];
    size_t count = 0, len = 0;
    for (int t = 0; t <= 2 && count < SST_NETADDR_MAX_SHOWN; t++) {
        if (t == 2 && count) break;  // virtual switches only when nothing better exists
        for (size_t i = 0; i < n && count < SST_NETADDR_MAX_SHOWN; i++) {
            if (tier(&list[i]) != t) continue;
            bool dup = false;
            for (size_t j = 0; j < count; j++) dup |= !memcmp(shown[j]->ip, list[i].ip, 4);
            if (dup) continue;
            const uint8_t *ip = list[i].ip;
            char entry[48];
            int w = snprintf(entry, sizeof entry, "%s%u.%u.%u.%u:%u%s", count ? " or " : "", ip[0], ip[1], ip[2], ip[3],
                             (unsigned)port, t == 1 ? " (Tailscale)" : "");
            if (w < 0 || (size_t)w >= cap - len) return count;  // whole entries only
            memcpy(out + len, entry, (size_t)w + 1);
            len += (size_t)w;
            shown[count++] = &list[i];
        }
    }
    return count;
}

const char *sst_netaddr_cached(SstNetAddrCache *c, uint16_t port, uint64_t now_ms, SstNetAddrCollect collect) {
    bool refresh = !c->valid || now_ms < c->at_ms || now_ms - c->at_ms >= SST_NETADDR_REFRESH_MS;
    if (refresh) {
        size_t n = collect ? collect(c->list, SST_NETADDR_SCAN) : 0;
        c->n = n < SST_NETADDR_SCAN ? n : SST_NETADDR_SCAN;
        c->at_ms = now_ms;
    }
    if (refresh || !c->valid || c->port != port) {
        sst_netaddr_format(c->list, c->n, port, c->text, sizeof c->text);
        c->port = port;
        c->valid = true;
    }
    return c->text;
}

#ifdef _WIN32
size_t sst_netaddr_collect(SstNetAddr *out, size_t cap) {
    ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS;
    ULONG size = 16384;
    IP_ADAPTER_ADDRESSES *head = NULL;
    ULONG rc = ERROR_BUFFER_OVERFLOW;
    for (int tries = 0; tries < 3 && rc == ERROR_BUFFER_OVERFLOW; tries++) {
        free(head);
        head = (IP_ADAPTER_ADDRESSES *)malloc(size);
        if (!head) return 0;
        rc = GetAdaptersAddresses(AF_INET, flags, NULL, head, &size);
    }
    size_t n = 0;
    if (rc == NO_ERROR) {
        for (IP_ADAPTER_ADDRESSES *a = head; a && n < cap; a = a->Next) {
            for (IP_ADAPTER_UNICAST_ADDRESS *u = a->FirstUnicastAddress; u && n < cap; u = u->Next) {
                if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
                const struct sockaddr_in *sin = (const struct sockaddr_in *)u->Address.lpSockaddr;
                SstNetAddr *e = &out[n++];
                memcpy(e->ip, &sin->sin_addr, 4);
                e->up = a->OperStatus == IfOperStatusUp;
                e->loopback = a->IfType == IF_TYPE_SOFTWARE_LOOPBACK;
                // Hyper-V/WSL vEthernet and similar host-only switches have no default gateway.
                e->virt = a->FirstGatewayAddress == NULL;
            }
        }
    }
    free(head);
    return n;
}

static uint64_t now_ms(void) { return (uint64_t)GetTickCount64(); }
#else
static bool virtual_switch(const char *name) {
    static const char *const prefixes[] = {"docker", "br-", "veth", "virbr", "vmnet", "vboxnet", "cni", "flannel", "lxc"};
    for (size_t i = 0; name && i < sizeof prefixes / sizeof prefixes[0]; i++)
        if (!strncmp(name, prefixes[i], strlen(prefixes[i]))) return true;
    return false;
}

size_t sst_netaddr_collect(SstNetAddr *out, size_t cap) {
    struct ifaddrs *head = NULL;
    if (getifaddrs(&head) != 0) return 0;
    size_t n = 0;
    for (struct ifaddrs *a = head; a && n < cap; a = a->ifa_next) {
        if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET) continue;
        const struct sockaddr_in *sin = (const struct sockaddr_in *)(const void *)a->ifa_addr;
        SstNetAddr *e = &out[n++];
        memcpy(e->ip, &sin->sin_addr, 4);
        e->up = (a->ifa_flags & IFF_UP) && (a->ifa_flags & IFF_RUNNING);
        e->loopback = (a->ifa_flags & IFF_LOOPBACK) != 0;
        e->virt = virtual_switch(a->ifa_name);
    }
    freeifaddrs(head);
    return n;
}

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}
#endif

const char *sst_netaddr_lan_text(uint16_t port) {
    static SstNetAddrCache cache;  // UI thread only
    return sst_netaddr_cached(&cache, port, now_ms(), sst_netaddr_collect);
}
