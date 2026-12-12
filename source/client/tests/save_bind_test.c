// CPU tests for the opt-in save binding (COOP-REMAINING 7a): the bind/pause state machine and the
// save identity lookup in src/sst_world.c. No game memory, sockets or save files: the "disk
// image" and the "save in play" are synthetic buffers shaped like a header plus three slots.
#include "../src/sst_world.h"
#include "../src/sst_game.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RUN(fn) do { int before = failures; fn(); fprintf(stderr, "[ %s ] %s\n", failures == before ? " OK " : "FAIL", #fn); } while (0)

enum { SLOT = 21440, HEADER = 32, SLOTS = 3, DISK = HEADER + SLOTS * SLOT + 160 };
static uint8_t disk[DISK], play[SLOT];
static uint32_t rng;
static uint8_t next(void) { rng = rng * 1664525u + 1013904223u; return (uint8_t)(rng >> 24); }
// A sparse save: mostly zero, with `words` scattered non-zero bytes (flags, counters, a name).
static void fill_slot(uint8_t *slot, uint32_t seed, unsigned words) {
    memset(slot, 0, SLOT); rng = seed;
    for (unsigned i = 0; i < words; i++) {
        unsigned at = ((unsigned)next() << 8 | next()) % SLOT;
        slot[at] = next() | 1;
    }
}
static uint8_t *slot(unsigned i) { return disk + HEADER + i * SLOT; }
static uint32_t id_of(unsigned i) { return (uint32_t)(HEADER + i * SLOT) + 1; }
static void make_disk(void) {
    memset(disk, 0, sizeof disk); memcpy(disk, "SAVEHEAD", 8);
    fill_slot(slot(0), 11, 900); fill_slot(slot(1), 22, 2500); // slot 2 stays empty
}
static uint32_t locate(unsigned percent, uint32_t prefer) {
    unsigned matched, distinct;
    return sst_save_locate(play, SLOT, disk, DISK, percent, prefer, &matched, &distinct);
}
// A few frames of play since the load: positions, timers and a flag or two moved.
static void play_a_little(unsigned changes) {
    rng = 777;
    for (unsigned i = 0; i < changes; i++) play[((unsigned)next() << 8 | next()) % SLOT] ^= 0x5a;
}

static void test_locate_slots(void) {
    make_disk();
    memcpy(play, slot(0), SLOT); CHECK(locate(90, 0) == id_of(0));
    memcpy(play, slot(1), SLOT); CHECK(locate(90, 0) == id_of(1));
    play_a_little(12); CHECK(locate(90, 0) == id_of(1)); // just loaded, already ticking
    // Saving rewrites the slot in place: the identity is the position, not the content.
    memcpy(slot(1), play, SLOT); play_a_little(5); CHECK(locate(90, 0) == id_of(1));
    unsigned matched = 0, distinct = 0;
    CHECK(sst_save_locate(play, SLOT, disk, DISK, 90, 0, &matched, &distinct) && distinct > 8 && matched <= distinct &&
          matched * 100 >= distinct * 90);
}
static void test_locate_unknown(void) {
    make_disk();
    fill_slot(play, 33, 300); CHECK(locate(60, 0) == 0);   // a new game that is on no slot yet
    memset(play, 0, SLOT); CHECK(locate(60, 0) == 0);      // nothing distinctive at all
    memset(play, 0xff, SLOT); CHECK(locate(60, 0) == 0);
    memcpy(play, slot(0), SLOT);
    CHECK(sst_save_locate(play, SLOT, disk, SLOT - 1, 60, 0, NULL, NULL) == 0); // image shorter than a file
    CHECK(sst_save_locate(NULL, SLOT, disk, DISK, 60, 0, NULL, NULL) == 0);
    CHECK(sst_save_locate(play, SLOT, NULL, DISK, 60, 0, NULL, NULL) == 0);
    CHECK(sst_save_locate(play, 8, disk, DISK, 60, 0, NULL, NULL) == 0);
    // An image in another byte order or encoding: no position reaches the threshold.
    for (unsigned i = 0; i < DISK; i++) disk[i] ^= (uint8_t)(i * 7 + 3);
    CHECK(locate(60, 0) == 0);
    // Heavy unsaved play: lenient lookups still find the slot, strict ones refuse to guess.
    make_disk(); memcpy(play, slot(1), SLOT); play_a_little(150);
    CHECK(locate(60, 0) == id_of(1) && locate(99, 0) == 0);
}
static void test_locate_copied_file(void) {
    make_disk(); memcpy(slot(2), slot(0), SLOT);             // the file-select Copy
    memcpy(play, slot(0), SLOT);
    CHECK(locate(90, 0) == id_of(0));                        // tie: lowest position
    CHECK(locate(90, id_of(2)) == id_of(2));                 // tie: the bound one wins
    CHECK(locate(90, id_of(1)) == id_of(0));                 // a non-matching preference is ignored
    CHECK(locate(90, 0xfffffff0u) == id_of(0));              // an out-of-range preference is ignored
    play_a_little(10); memcpy(slot(2), play, SLOT);          // the copy was played and saved
    CHECK(locate(90, id_of(0)) == id_of(2));
}

static SstBindState step(SstSaveBind *b, bool online, uint32_t join, bool known, uint32_t file) {
    return sst_save_bind_update(b, true, online, join, known, file);
}
static void test_same_file_reload_keeps_sync(void) {
    SstSaveBind b = {0};
    CHECK(step(&b, false, 1, true, 100) == SST_BIND_WAITING);  // not connected yet: nothing binds
    CHECK(step(&b, true, 1, true, 100) == SST_BIND_BOUND);
    CHECK(step(&b, true, 1, false, 0) == SST_BIND_BOUND);      // title screen / loading
    CHECK(step(&b, true, 1, true, 100) == SST_BIND_BOUND);     // the same file again
    CHECK(step(&b, false, 1, true, 100) == SST_BIND_BOUND);    // link drop
    CHECK(step(&b, true, 1, true, 100) == SST_BIND_BOUND);     // automatic reconnect
    CHECK(b.bound && !b.paused && b.file == 100);
}
static void test_different_file_pauses(void) {
    SstSaveBind b = {0};
    CHECK(step(&b, true, 1, true, 100) == SST_BIND_BOUND);
    CHECK(step(&b, true, 1, false, 0) == SST_BIND_BOUND);
    CHECK(step(&b, true, 1, true, 200) == SST_BIND_PAUSED);
    CHECK(step(&b, true, 1, false, 0) == SST_BIND_PAUSED);     // back on the title screen: still paused
    CHECK(step(&b, false, 1, true, 200) == SST_BIND_PAUSED);   // a link drop does not lift it
    CHECK(step(&b, true, 1, true, 200) == SST_BIND_PAUSED);    // nor does the automatic reconnect
    CHECK(step(&b, true, 1, true, 100) == SST_BIND_BOUND);     // the bound file: resume
    CHECK(step(&b, true, 1, true, 0) == SST_BIND_PAUSED);      // bound, then a file that is on no slot
    CHECK(b.file == 100);
}
static void test_reconnect_rebinds(void) {
    SstSaveBind b = {0};
    CHECK(step(&b, true, 1, true, 100) == SST_BIND_BOUND);
    CHECK(step(&b, true, 1, true, 200) == SST_BIND_PAUSED);
    CHECK(step(&b, false, 2, true, 200) == SST_BIND_WAITING);  // Disconnect + Join: connecting
    CHECK(step(&b, true, 2, true, 200) == SST_BIND_BOUND && b.file == 200);
    CHECK(step(&b, true, 2, true, 100) == SST_BIND_PAUSED);    // the old file is now the other one
    // A join made on the title screen binds to the first file loaded afterwards.
    CHECK(step(&b, true, 3, false, 200) == SST_BIND_WAITING);
    CHECK(step(&b, true, 3, true, 300) == SST_BIND_BOUND && b.file == 300);
}
static void test_unknown_file_never_binds(void) {
    SstSaveBind b = {0};
    CHECK(step(&b, true, 1, true, 0) == SST_BIND_WAITING);     // cannot identify: guard stays open
    CHECK(step(&b, true, 1, true, 0) == SST_BIND_WAITING && !b.paused);
    CHECK(step(&b, true, 1, true, 100) == SST_BIND_BOUND);     // identified later (first save)
}
static void test_default_off_is_unchanged(void) {
    CHECK(!g_sst.save_bind);                                   // shipped default
    CHECK(sst_world_save_guard() == SST_BIND_OFF);
    SstSaveBind b = {0};
    for (uint32_t file = 0; file < 5; file++)
        CHECK(sst_save_bind_update(&b, false, true, 1, true, file * 100) == SST_BIND_OFF && !b.bound && !b.paused);
    // Turning it off while paused lifts the pause; turning it on again starts unbound.
    CHECK(step(&b, true, 1, true, 100) == SST_BIND_BOUND && step(&b, true, 1, true, 200) == SST_BIND_PAUSED);
    CHECK(sst_save_bind_update(&b, false, true, 1, true, 200) == SST_BIND_OFF);
    CHECK(step(&b, true, 1, true, 200) == SST_BIND_BOUND && b.file == 200);
    CHECK(sst_settings_load("sst_save_bind", "1") && g_sst.save_bind);
    CHECK(sst_settings_load("sst_save_bind", "0") && !g_sst.save_bind);
}
static void test_guard_status_and_join_serial(void) {
    sst_world_save_guard_set(SST_BIND_PAUSED); CHECK(sst_world_save_guard() == SST_BIND_PAUSED);
    sst_world_reset(); CHECK(sst_world_save_guard() == SST_BIND_OFF);
    CHECK(strlen(SST_SAVE_BIND_PAUSED_TEXT) < 200);
    // Every start is a new join, even one that fails at once; nothing else moves the serial.
    uint32_t before = sst_net_join_serial();
    SstConfig bad = {0};
    sst_net_start(&bad); CHECK(sst_net_join_serial() == before + 1);
    sst_net_stop(); CHECK(sst_net_join_serial() == before + 1);
    sst_net_start(&bad); CHECK(sst_net_join_serial() == before + 2);
}

int main(void) {
    RUN(test_locate_slots);
    RUN(test_locate_unknown);
    RUN(test_locate_copied_file);
    RUN(test_same_file_reload_keeps_sync);
    RUN(test_different_file_pauses);
    RUN(test_reconnect_rebinds);
    RUN(test_unknown_file_never_binds);
    RUN(test_default_off_is_unchanged);
    RUN(test_guard_status_and_join_serial);
    fprintf(stderr, "%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
