// sst_netaddr: which adapter addresses the Multiplayer tab shows, their format, and the refresh cache.
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/sst_netaddr.h"

static SstNetAddr A(int a, int b, int c, int d) {
    SstNetAddr x = {{(uint8_t)a, (uint8_t)b, (uint8_t)c, (uint8_t)d}, true, false, false};
    return x;
}

static void expect(const SstNetAddr *l, size_t n, uint16_t port, size_t count, const char *text) {
    char out[96];
    memset(out, 'x', sizeof out);
    size_t got = sst_netaddr_format(l, n, port, out, sizeof out);
    if (got != count || strcmp(out, text)) {
        fprintf(stderr, "netaddr_test: got %zu \"%s\", want %zu \"%s\"\n", got, out, count, text);
        assert(0);
    }
}

static void kinds(void) {
    static const struct { uint8_t ip[4]; SstNetAddrKind k; } t[] = {
        {{10, 0, 0, 1}, SST_NETADDR_PRIVATE},      {{10, 255, 255, 255}, SST_NETADDR_PRIVATE},
        {{172, 16, 0, 1}, SST_NETADDR_PRIVATE},    {{172, 31, 255, 1}, SST_NETADDR_PRIVATE},
        {{172, 15, 0, 1}, SST_NETADDR_SKIP},       {{172, 32, 0, 1}, SST_NETADDR_SKIP},
        {{192, 168, 1, 20}, SST_NETADDR_PRIVATE},  {{192, 169, 1, 20}, SST_NETADDR_SKIP},
        {{100, 64, 0, 1}, SST_NETADDR_TAILSCALE},  {{100, 127, 255, 254}, SST_NETADDR_TAILSCALE},
        {{100, 63, 0, 1}, SST_NETADDR_SKIP},       {{100, 128, 0, 1}, SST_NETADDR_SKIP},
        {{127, 0, 0, 1}, SST_NETADDR_SKIP},        {{169, 254, 3, 4}, SST_NETADDR_SKIP},
        {{8, 8, 8, 8}, SST_NETADDR_SKIP},          {{0, 0, 0, 0}, SST_NETADDR_SKIP},
        {{224, 0, 0, 1}, SST_NETADDR_SKIP},        {{255, 255, 255, 255}, SST_NETADDR_SKIP},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) assert(sst_netaddr_kind(t[i].ip) == t[i].k);
}

static void filtering(void) {
    expect(NULL, 0, 7623, 0, "");
    SstNetAddr one[] = {A(192, 168, 1, 20)};
    expect(one, 1, 7623, 1, "192.168.1.20:7623");

    // Down, loopback, public, link-local and duplicate entries are dropped.
    SstNetAddr mixed[] = {A(192, 168, 1, 20), A(10, 1, 2, 3), A(127, 0, 0, 1), A(8, 8, 4, 4),
                          A(169, 254, 1, 1), A(192, 168, 1, 20), A(10, 9, 9, 9)};
    mixed[1].up = false;
    mixed[6].loopback = true;
    expect(mixed, 7, 7623, 1, "192.168.1.20:7623");

    // At most two; private before Tailscale whatever the adapter order.
    SstNetAddr three[] = {A(100, 101, 2, 3), A(10, 0, 0, 5), A(192, 168, 0, 7), A(172, 20, 1, 1)};
    expect(three, 4, 7623, 2, "10.0.0.5:7623 or 192.168.0.7:7623");
    SstNetAddr ts[] = {A(100, 101, 2, 3), A(192, 168, 0, 7)};
    expect(ts, 2, 65535, 2, "192.168.0.7:65535 or 100.101.2.3:65535 (Tailscale)");
    SstNetAddr ts_only[] = {A(100, 101, 2, 3)};
    expect(ts_only, 1, 7623, 1, "100.101.2.3:7623 (Tailscale)");

    // Virtual switches (WSL/Hyper-V vEthernet, docker) only when no real adapter qualifies.
    SstNetAddr vsw[] = {A(172, 24, 160, 1), A(192, 168, 1, 20)};
    vsw[0].virt = true;
    expect(vsw, 2, 7623, 1, "192.168.1.20:7623");
    expect(vsw, 1, 7623, 1, "172.24.160.1:7623");
    SstNetAddr vsw_ts[] = {A(172, 24, 160, 1), A(100, 101, 2, 3)};
    vsw_ts[0].virt = true;
    expect(vsw_ts, 2, 7623, 1, "100.101.2.3:7623 (Tailscale)");

    // Nothing usable: empty text (the tab falls back to the ipconfig hint).
    SstNetAddr none[] = {A(127, 0, 0, 1), A(203, 0, 113, 9), A(10, 0, 0, 1)};
    none[2].up = false;
    expect(none, 3, 7623, 0, "");

    // Small buffers: whole entries only, always terminated.
    char small[20];
    assert(sst_netaddr_format(three, 4, 7623, small, sizeof small) == 1);
    assert(!strcmp(small, "10.0.0.5:7623"));
    char tiny[4] = "zzz";
    assert(sst_netaddr_format(three, 4, 7623, tiny, sizeof tiny) == 0 && !tiny[0]);
    assert(sst_netaddr_format(three, 4, 7623, NULL, 0) == 0);
}

static int calls;
static SstNetAddr fake[2];
static size_t fake_n;
static size_t fake_collect(SstNetAddr *out, size_t cap) {
    calls++;
    size_t n = fake_n < cap ? fake_n : cap;
    memcpy(out, fake, n * sizeof *out);
    return n;
}

static void cache(void) {
    SstNetAddrCache c = {0};
    fake[0] = A(192, 168, 1, 20); fake_n = 1;
    assert(!strcmp(sst_netaddr_cached(&c, 7623, 1000, fake_collect), "192.168.1.20:7623") && calls == 1);
    // Every frame for ten seconds: no new adapter query.
    for (uint64_t t = 1000; t < 1000 + SST_NETADDR_REFRESH_MS; t += 16)
        assert(!strcmp(sst_netaddr_cached(&c, 7623, t, fake_collect), "192.168.1.20:7623"));
    assert(calls == 1);
    // A port change reformats without querying.
    assert(!strcmp(sst_netaddr_cached(&c, 7700, 2000, fake_collect), "192.168.1.20:7700") && calls == 1);
    // After ten seconds the list is read again.
    fake[0] = A(10, 0, 0, 9);
    assert(!strcmp(sst_netaddr_cached(&c, 7700, 1000 + SST_NETADDR_REFRESH_MS, fake_collect), "10.0.0.9:7700") && calls == 2);
    // Adapter gone: empty text, still cached.
    fake_n = 0;
    assert(!strcmp(sst_netaddr_cached(&c, 7700, 1000 + 2 * SST_NETADDR_REFRESH_MS, fake_collect), "") && calls == 3);
    assert(!strcmp(sst_netaddr_cached(&c, 7700, 1001 + 2 * SST_NETADDR_REFRESH_MS, fake_collect), "") && calls == 3);
    // A clock that goes backwards refreshes instead of freezing the cache.
    fake[0] = A(192, 168, 5, 5); fake_n = 1;
    assert(!strcmp(sst_netaddr_cached(&c, 7700, 10, fake_collect), "192.168.5.5:7700") && calls == 4);
}

static void real_collect(void) {
    // The OS list must be readable and every entry well-formed; no address is printed (privacy).
    SstNetAddr l[SST_NETADDR_SCAN];
    size_t n = sst_netaddr_collect(l, SST_NETADDR_SCAN);
    assert(n <= SST_NETADDR_SCAN);
    char out[96];
    assert(sst_netaddr_format(l, n, 7623, out, sizeof out) <= SST_NETADDR_MAX_SHOWN);
    assert(strlen(sst_netaddr_lan_text(7623)) < 96);
}

int main(void) {
    kinds();
    filtering();
    cache();
    real_collect();
    puts("netaddr_test: OK");
    return 0;
}
