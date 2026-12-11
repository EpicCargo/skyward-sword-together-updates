// Client receive side of a maximal world replay, and code-point-safe string cuts.
// Include net.c and link the ordinary client LIB excluding src/sst_net.c.
#include "../src/sst_net.c"
#include "../src/sst_game.h"
#include <assert.h>

static uint8_t *got;
static unsigned callbacks;
static void take(uint8_t kind, uint16_t index, uint8_t value, uint16_t from, void *user) {
    (void)user;
    unsigned k = (unsigned)kind * 65536 + index;
    assert(kind < 16 && from == 0 && value == (uint8_t)(k * 7 + 1));
    got[k] |= value; callbacks++;
}
static void flag_frame(unsigned k, uint8_t value) {
    uint8_t b[6] = {0, 0, (uint8_t)(k >> 16), (uint8_t)k, (uint8_t)(k >> 8), value};
    on_frame(T_FLAG, b, sizeof b);
}

// The host replays every cached flag (up to 16 x 65536 keys) for a tagged WORLD_REQUEST while the
// game may not drain at all (title screen). Before, the 4097th distinct key set recovery_needed, the
// replay could not acknowledge, and the recovery replay overflowed again. Now nothing is dropped.
static void maximal_replay_without_draining(void) {
    status = SST_ONLINE; sock = 1; send_len = 0;
    uint32_t token = sst_net_request_world_tracked(); assert(token);
    const unsigned keys = 16u * 65536u;
    for (unsigned k = 0; k < keys; k++) flag_frame(k, (uint8_t)(k * 7 + 1));
    flag_frame(5, (uint8_t)(5 * 7 + 1)); // a duplicate of a queued key coalesces
    uint8_t done[4]; sst_udp_put32(done, token); on_frame(T_WORLD_DONE, done, sizeof done);
    assert(!recovery_needed && queue_recoveries == 0);
    assert(sst_net_world_refresh(token) == SST_REFRESH_WAITING); // pending until every flag is drained
    got = calloc(keys, 1); assert(got);
    unsigned polls = 0;
    while (sst_net_world_refresh(token) == SST_REFRESH_WAITING) {
        unsigned before = callbacks;
        sst_net_poll_flags(take, NULL); polls++;
        assert(callbacks - before <= FLAG_QUEUE && callbacks > before);
    }
    assert(sst_net_world_refresh(token) == SST_REFRESH_READY);
    for (unsigned k = 0; k < keys; k++) assert(got[k] == (uint8_t)(k * 7 + 1));
    assert(callbacks == keys && !in_spill && !in_spill_n && !queue_recoveries);
    fprintf(stderr, "  %u flags delivered in %u polls without a recovery\n", callbacks, polls);
    // A reconnect discards a partial spill.
    flag_frame(1, 8); for (unsigned k = 0; k < FLAG_QUEUE + 3; k++) flag_frame(k, 1);
    assert(in_spill_n == 3); clear_spill(); assert(!in_spill && !in_spill_n);
    in_n = 0; memset(in_flag_slots, 0, sizeof in_flag_slots);
    free(got); sock = SST_INVALID_SOCKET; free(sendbuf); sendbuf = NULL; send_len = send_cap = 0;
}

// Names (and rooms/teams) are cut at 63 bytes on a code-point boundary everywhere.
static void utf8_cuts(void) {
    char out[SST_STR];
    // Helper: whole characters only, and a dangling (already cut) sequence is dropped.
    assert(sst_utf8_prefix("ab\xc3\xa9", 4) == 4 && sst_utf8_prefix("ab\xc3\xa9", 3) == 2);
    assert(sst_utf8_prefix("a\xe2\x82\xac", 3) == 1 && sst_utf8_prefix("a\xe2\x82\xac", 4) == 4);
    assert(sst_utf8_prefix("a\xf0\x9f\x98\x80", 4) == 1 && sst_utf8_prefix("a\xf0\x9f\x98\x80", 9) == 5);
    assert(sst_utf8_prefix("a\xc3", 9) == 1 && sst_utf8_prefix("plain", 3) == 3);
    // getstr: a 70-byte name whose 63-byte cut falls inside a 3-byte character.
    char name[71]; memset(name, 'x', 62); memcpy(name + 62, "\xe2\x82\xac", 3); memset(name + 65, 'y', 5); name[70] = 0;
    Buf b = {0}; put8(&b, 70); for (unsigned i = 0; i < 70; i++) put8(&b, (uint8_t)name[i]);
    Rd r = {.p = b.b, .n = b.n}; getstr(&r, out, sizeof out);
    assert(!r.bad && r.o == b.n && strlen(out) == 62 && !memcmp(out, name, 62));
    // A 63-byte name that ends exactly on a character boundary is kept whole.
    memset(name, 'x', 61); memcpy(name + 61, "\xc3\xa9", 2); name[63] = 0;
    b.n = 0; putstr(&b, name); assert(b.b[0] == 63);
    r = (Rd){.p = b.b, .n = b.n}; getstr(&r, out, sizeof out); assert(!strcmp(out, name));
    // Settings: the configured name/room/team are cut the same way.
    char long_name[80]; memset(long_name, 'n', 62); memcpy(long_name + 62, "\xc3\xa9zz", 5);
    assert(sst_settings_load("sst_name", long_name) && strlen(g_sst.name) == 62);
    assert(sst_settings_load("sst_team", long_name) && strlen(g_sst.team) == 62);
    assert(sst_settings_load("sst_room", long_name) && strlen(g_sst.room) == 62);
    sst_utf8_copy(out, 4, "a\xe4\xb8\x96"); assert(!strcmp(out, "a"));
}

int main(void) {
    maximal_replay_without_draining();
    utf8_cuts();
    puts("flag spill PASS: a maximal flag replay is kept without draining and acknowledged after it; player strings are cut on code-point boundaries");
    return 0;
}
