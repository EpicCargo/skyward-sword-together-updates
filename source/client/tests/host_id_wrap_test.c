// Long hosted sessions: the 16-bit player-ID counter wraps. A new identity must never receive an
// ID still held by a connected player or reserved for a recent session's rejoin.
// Built with SST_HOST_TEST_HOOKS to jump the counter instead of performing 65535 joins.
#include "sst_test.h"
#include "../src/sst_host.h"

void sst_host_test_set_next_id(uint16_t id);

static uint16_t join(RawPeer *p, uint16_t port, uint8_t session) {
    if (!raw_connect(p, port) || !raw_hello(p, SST_PROTO, "p", "room", "", session)) return 0;
    uint8_t body[64]; size_t n = 0;
    if (raw_expect(p, 0x02, body, sizeof body, &n, 2000) != 0x02 || n < 2) return 0;
    return (uint16_t)(body[0] | body[1] << 8);
}

static void wrapped_ids_skip_live_and_reserved(void) {
    char why[160];
    CHECK(sst_host_start(0, "room", why, sizeof why));
    uint16_t port = sst_host_port();
    RawPeer a, b, c, d;
    uint16_t ida = join(&a, port, 1);       // stays connected for the whole session
    CHECK(ida == 1);
    sst_host_test_set_next_id(65535);
    sleep_ms(50);
    uint16_t idb = join(&b, port, 2);
    CHECK(idb == 65535);
    raw_close(&b);                          // B's ID stays reserved for its rejoin
    sleep_ms(50);
    uint16_t idc = join(&c, port, 3);       // counter wrapped to 1, which A still holds
    fprintf(stderr, "  live id %u, wrapped allocation %u\n", ida, idc);
    CHECK(idc != 0 && idc != ida && idc != idb);
    uint16_t idd = join(&d, port, 2);       // B returns with its session
    CHECK(idd == idb);
    sst_host_test_set_next_id(65535);       // wrap straight into reserved/live IDs again
    sleep_ms(50);
    RawPeer e; uint16_t ide = join(&e, port, 4);
    CHECK(ide && ide != ida && ide != idb && ide != idc);
    raw_close(&a); raw_close(&c); raw_close(&d); raw_close(&e);
    sst_host_stop();
}

int main(void) {
    setvbuf(stderr, NULL, _IONBF, 0);
    setenv("SST_HOST_BIND", "127.0.0.1", 1);
    RUN(wrapped_ids_skip_live_and_reserved);
    TEST_EXIT();
}
