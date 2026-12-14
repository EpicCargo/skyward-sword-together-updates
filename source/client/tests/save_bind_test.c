// CPU tests for the opt-in save binding (COOP-REMAINING 7a): the bind/pause state machine and the
// save identity lookup in src/sst_world.c. No game memory, sockets or save files: the "disk
// image" and the "save in play" are synthetic buffers shaped like a header plus three slots.
#include "../src/sst_world.h"
#include "../src/sst_game.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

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

// The original sst_save_locate (first-byte memchr over the whole image, plain chunks rechecked per
// candidate). The faster lookup must give the same identity, match and distinct counts.
enum { R_CHUNK = 32, R_PROBES = 16, R_PER_PROBE = 8, R_CANDIDATES = 1 + R_PROBES * R_PER_PROBE };
static bool r_plain(const uint8_t *p) {
    for (unsigned i = 1; i < R_CHUNK; i++) if (p[i] != p[0]) return false;
    return true;
}
static uint32_t reference_locate(const uint8_t *mem, size_t n, const uint8_t *disk, size_t m,
                                 unsigned min_percent, uint32_t prefer, unsigned *matched, unsigned *distinct) {
    if (matched) *matched = 0;
    if (distinct) *distinct = 0;
    if (!mem || !disk || n < R_CHUNK || m < n || m - n >= UINT32_MAX - 1) return 0;
    size_t chunks = n / R_CHUNK, bases[R_CANDIDATES]; unsigned d = 0, count = 0;
    for (size_t c = 0; c < chunks; c++) d += !r_plain(mem + c * R_CHUNK);
    if (distinct) *distinct = d;
    if (d < 8) return 0;
    if (prefer && prefer - 1 <= m - n) bases[count++] = prefer - 1;
    unsigned step = d > R_PROBES ? d / R_PROBES : 1, seen = 0, probes = 0;
    for (size_t c = 0; c < chunks && probes < R_PROBES; c++) {
        const uint8_t *p = mem + c * R_CHUNK; size_t off = c * R_CHUNK; unsigned found = 0;
        if (r_plain(p) || seen++ % step) continue;
        probes++;
        for (const uint8_t *q = disk; found < R_PER_PROBE && (size_t)(disk + m - q) >= R_CHUNK &&
             (q = memchr(q, p[0], (size_t)(disk + m - q) - R_CHUNK + 1)) != NULL; q++) {
            size_t pos = (size_t)(q - disk);
            if (memcmp(q, p, R_CHUNK) || pos < off || pos - off > m - n) continue;
            bool known = false;
            for (unsigned i = 0; i < count; i++) known |= bases[i] == pos - off;
            if (!known) { bases[count++] = pos - off; found++; }
        }
    }
    unsigned best = 0, preferred = 0; size_t best_base = 0;
    for (unsigned i = 0; i < count; i++) {
        unsigned score = 0;
        for (size_t c = 0; c < chunks; c++) {
            const uint8_t *p = mem + c * R_CHUNK;
            score += !r_plain(p) && !memcmp(p, disk + bases[i] + c * R_CHUNK, R_CHUNK);
        }
        if (prefer && bases[i] == prefer - 1) preferred = score;
        if (score > best || (score == best && bases[i] < best_base)) { best = score; best_base = bases[i]; }
    }
    if (matched) *matched = best;
    if (!best || (uint64_t)best * 100 < (uint64_t)d * min_percent) return 0;
    return prefer && preferred == best ? prefer : (uint32_t)best_base + 1;
}
// Random images: sparse and dense slots, copies, shifted copies, tiny alphabets (many equal
// chunks, so the per-probe candidate cap and its order matter), short and odd-sized files, long
// images (more than 2048 chunks), preferred positions inside and outside the image.
static uint8_t big_disk[3 * DISK], big_play[4 * SLOT];
static void test_locate_matches_reference(void) {
    unsigned same = 0, cases = 0, identified = 0, capped = 0;
    uint32_t seed = 12345;
    for (unsigned t = 0; t < 1500; t++) {
        rng = seed = seed * 2654435761u + t;
        unsigned kind = next() % 6;
        size_t n = kind == 5 ? 4 * SLOT - 7 : (size_t)(32 + (next() << 8 | next()) % SLOT);
        if (next() % 3 == 0) n &= ~(size_t)31;
        size_t m = n + (size_t)((next() << 8 | next()) % (2 * SLOT));
        if (m > sizeof big_disk) m = sizeof big_disk;
        unsigned alphabet = kind == 2 ? 2 + next() % 3 : 256, density = 1 + next() % 100;
        for (size_t i = 0; i < m; i++) big_disk[i] = next() % 100 < density ? (uint8_t)(next() % alphabet) : 0;
        if (kind == 3) memset(big_disk, 0xff, m / 2);
        if (kind == 4) for (size_t i = 64; i < m; i++) big_disk[i] = big_disk[i % 64]; // one repeated pattern
        size_t at = m > n ? (size_t)((next() << 16 | next() << 8 | next()) % (m - n + 1)) : 0;
        if (next() % 4) memcpy(big_play, big_disk + at, n);
        else for (size_t i = 0; i < n; i++) big_play[i] = next() % 100 < density ? (uint8_t)(next() % alphabet) : 0;
        unsigned edits = next() % 4 ? next() % 40 : (unsigned)(n / 8);
        for (unsigned e = 0; e < edits; e++) big_play[(next() << 8 | next()) % n] ^= (uint8_t)(1 + next() % 255);
        if (next() % 5 == 0 && m >= 2 * n) memcpy(big_disk + m - n, big_play, n); // a copied file at the end
        uint32_t prefer = next() % 3 ? 0 : next() % 2 ? (uint32_t)at + 1 : (uint32_t)((next() << 8 | next()) % (m + 50));
        unsigned percent = next() % 2 ? 85 : next() % 101;
        unsigned ma = 9, da = 9, mb = 7, db = 7;
        uint32_t a = sst_save_locate(big_play, n, big_disk, m, percent, prefer, &ma, &da);
        uint32_t b = reference_locate(big_play, n, big_disk, m, percent, prefer, &mb, &db);
        cases++; same += a == b && ma == mb && da == db; identified += a != 0; capped += kind == 2 || kind == 4;
    }
    // Per-probe candidate cap: every chunk of a small file also sits alone at `decoys` earlier
    // admissible bases. With 7 decoys the 8th match per chunk is the real file (found); with 8 it
    // is never a candidate (not found). Both lookups must agree, and on that boundary.
    enum { SMALL = 8 * 32 };
    for (unsigned decoys = 6; decoys <= 9; decoys++) {
        rng = 4242 + decoys;
        for (unsigned i = 0; i < SMALL; i++) big_play[i] = next();
        size_t m = (size_t)(decoys * 8 + 1) * SMALL;
        memset(big_disk, 0, m);
        for (unsigned k = 0; k < decoys; k++)
            for (unsigned c = 0; c < 8; c++) memcpy(big_disk + (size_t)(k * 8 + c) * SMALL + c * 32, big_play + c * 32, 32);
        memcpy(big_disk + m - SMALL, big_play, SMALL);
        unsigned ma = 9, da = 9, mb = 7, db = 7;
        uint32_t a = sst_save_locate(big_play, SMALL, big_disk, m, 85, 0, &ma, &da);
        uint32_t b = reference_locate(big_play, SMALL, big_disk, m, 85, 0, &mb, &db);
        CHECK(a == b && ma == mb && da == db);
        CHECK(decoys < 8 ? a == m - SMALL + 1 : a == 0);
    }
    CHECK(same == cases);
    CHECK(identified > 300 && identified < cases);
    fprintf(stderr, "  locate equals the original lookup: %u/%u random images (%u identified, %u with repeated chunks)\n",
            same, cases, identified, capped);
}

// The engine's save_identify (runtime/hle/sst_world.c) replayed on a real file: malloc(1 MiB), fopen,
// fread of save_0/wiiking2.sav, fclose, two lookups (both FileMgr buffers), free. Runs on the game
// thread once per save-file epoch and every 5 s while the save is unidentified, never per frame.
// Twin: the bytes read equal the image written and both lookups equal the in-memory ones. The file
// is a synthetic image in TMPDIR (warm page cache); time it from build/save_bind_bench, not ASan.
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }
static unsigned identify_repeat = 1;
static double identify_ms[2];
static void test_identify_file_read(void) {
    enum { CAP = 1 << 20 };
    const char *tmp = getenv("TMPDIR");
    char path[512];
    snprintf(path, sizeof path, "%s/sst-save-bind-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd < 0) return;
    make_disk();
    CHECK(write(fd, disk, DISK) == (ssize_t)DISK);
    close(fd);
    static uint8_t second[SLOT];
    memcpy(play, slot(1), SLOT); play_a_little(12); // buffer 1: the save in play, just loaded
    fill_slot(second, 98, 1500);                    // buffer 2: on no slot
    unsigned m1 = 0, d1 = 0, m2 = 0, d2 = 0;
    uint32_t want1 = sst_save_locate(play, SLOT, disk, DISK, 85, 0, &m1, &d1);
    uint32_t want2 = sst_save_locate(second, SLOT, disk, DISK, 85, 0, &m2, &d2);
    CHECK(want1 == id_of(1) && want2 == 0);
    for (unsigned variant = 0; variant < 2; variant++) {
        double best = 1e30;
        for (unsigned r = 0; r < identify_repeat; r++) {
            double t0 = now_s();
            uint8_t *image = malloc(CAP);
            FILE *f = image ? fopen(path, "rb") : NULL;
            size_t m = 0;
            if (f) { m = fread(image, 1, CAP, f); fclose(f); }
            unsigned a1 = 0, b1 = 0, a2 = 0, b2 = 0; uint32_t id1 = 0, id2 = 0;
            if (m && variant) { // variant 1: the read plus both lookups; variant 0: the read alone
                id1 = sst_save_locate(play, SLOT, image, m, 85, 0, &a1, &b1);
                id2 = sst_save_locate(second, SLOT, image, m, 85, 0, &a2, &b2);
            }
            double t = now_s() - t0;
            CHECK(m == DISK && !memcmp(image, disk, DISK));
            if (variant) CHECK(id1 == want1 && a1 == m1 && b1 == d1 && id2 == want2 && a2 == m2 && b2 == d2);
            free(image);
            if (t < best) best = t;
        }
        identify_ms[variant] = best * 1e3;
    }
    unlink(path);
    fprintf(stderr, "  save_identify replay, %u-byte image (best of %u): read %.3f ms, read + 2 lookups %.3f ms\n",
            (unsigned)DISK, identify_repeat, identify_ms[0], identify_ms[1]);
}

int main(int argc, char **argv) {
    RUN(test_locate_slots);
    RUN(test_locate_unknown);
    RUN(test_locate_copied_file);
    RUN(test_locate_matches_reference);
    RUN(test_same_file_reload_keeps_sync);
    RUN(test_different_file_pauses);
    RUN(test_reconnect_rebinds);
    RUN(test_unknown_file_never_binds);
    RUN(test_default_off_is_unchanged);
    RUN(test_guard_status_and_join_serial);
    identify_repeat = argc > 1 && atoi(argv[1]) > 0 ? (unsigned)atoi(argv[1]) : 1;
    RUN(test_identify_file_read);
    fprintf(stderr, "%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
