// Seeded fuzz of the client's file and text parsers: the scene-history proof file
// (sst_scene_history_load, then prune/recover), the save-backup folder scan (backup names, the
// clock-skew stamp parse, retention) on synthetic folders, the network diagnostics log
// (sst_netdiag note/event/flush/rotation), server addresses (sst_parse_server), settings keys
// (sst_settings_load/save), enemy-animation policy/state names and UTF-8 player-string cuts.
// Everything lives in a fresh mkdtemp folder; never touches real saves.
// Usage: fuzz_file_test [seed] [cases]   (defaults: fixed seed, a few seconds under ASan/UBSan)
#include "../src/sst_backup.h"
#include "../src/sst_enemy_anim.h"
#include "../src/sst_game.h"
#include "../src/sst_netdiag.h"
#include "../src/sst_scene_history.h"
#include "fuzz_util.h"
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

static char root[256];
typedef struct { const char *name; unsigned tried, accepted; } Target;
enum { T_HISTORY, T_SERVER, T_SETTINGS, T_ANIM_TEXT, T_UTF8, T_NETDIAG, T_BACKUP, T_COUNT };
static Target targets[T_COUNT] = {
    {"history", 0, 0}, {"server", 0, 0}, {"settings", 0, 0}, {"anim_text", 0, 0}, {"utf8", 0, 0},
    {"netdiag", 0, 0}, {"backup", 0, 0},
};
static volatile unsigned sink;

static void put_file(const char *path, const uint8_t *data, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) FUZZ_FAIL("open %s", path);
    if (n && fwrite(data, 1, n, f) != n) FUZZ_FAIL("write %s", path);
    if (fclose(f)) FUZZ_FAIL("close %s", path);
}
static size_t get_file(const char *path, uint8_t *data, size_t cap) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t n = fread(data, 1, cap, f); fclose(f); return n;
}
static bool exists(const char *p) { struct stat st; return !stat(p, &st); }
static void wipe(const char *dir) {
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd)) {}
}

// Random text from parser-relevant pieces, written into a heap block of exactly strlen+1 bytes.
static char *random_text(FuzzRng *r, const char *const *pieces, unsigned piece_count, size_t max) {
    char buf[600]; size_t n = 0;
    unsigned parts = fuzz_below(r, 8);
    for (unsigned i = 0; i < parts && n < max; i++) {
        const char *p = NULL; char one[2] = {0, 0};
        switch (fuzz_below(r, 4)) {
        case 0: one[0] = (char)(1 + fuzz_below(r, 255)); p = one; break;
        case 1: { // a long run (length limits)
            size_t run = fuzz_below(r, 300);
            char c = (char)(fuzz_chance(r, 50) ? 'a' + fuzz_below(r, 26) : '0' + fuzz_below(r, 10));
            for (size_t k = 0; k < run && n < max; k++) buf[n++] = c;
            continue;
        }
        default: p = pieces[fuzz_below(r, piece_count)]; break;
        }
        for (; *p && n < max; p++) buf[n++] = *p;
    }
    char *s = malloc(n + 1);
    memcpy(s, buf, n); s[n] = 0;
    return s;
}

// ---- scene history: valid file, mutated, sometimes re-checksummed so payload mutations load.
static uint8_t history_valid[4096];
static size_t history_size;
static uint32_t history_checksum(const uint8_t *data, size_t n) { // the documented FNV-1a, skipping bytes 16..19
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) if (i < 16 || i >= 20) h = (h ^ data[i]) * 16777619u;
    return h;
}
static void history_case(FuzzRng *r) {
    char path[400]; snprintf(path, sizeof path, "%s/history.bin", root);
    uint8_t data[4096 + 64]; size_t n = history_size;
    memcpy(data, history_valid, n);
    if (!fuzz_chance(r, 5)) n = fuzz_mutate(r, data, n, sizeof data);
    if (n >= 20 && fuzz_chance(r, 60)) fuzz_put32(data + 16, history_checksum(data, n));
    put_file(path, data, n);
    SstSceneHistory h; memset(&h, 0, sizeof h);
    for (unsigned i = 0; i < sizeof h.bits; i++) h.bits[i] = (uint8_t)(i * 7);
    h.dirty = true;
    SstSceneHistory before = h;
    SstHistoryResult result = sst_scene_history_load(&h, path);
    targets[T_HISTORY].tried++;
    if (result == SST_HISTORY_OK) {
        targets[T_HISTORY].accepted++;
        if (n != history_size || memcmp(data, history_valid, 16) || memcmp(h.bits, data + 20, sizeof h.bits) || h.dirty)
            FUZZ_FAIL("history: accepted a file that is not the documented format");
        // Loaded proof only ever narrows: prune leaves allowed, non-receipt bits; recover learns only those.
        SstWorld w; memset(&w, 0, sizeof w);
        for (unsigned i = 0; i < 64; i++) sst_world_protect_scene(&w, fuzz_below(r, SST_WORLD_BITS));
        SstSceneHistory pruned = h;
        (void)sst_scene_history_prune(&pruned, &w);
        for (unsigned b = 0; b < SST_WORLD_BITS; b++) {
            bool kept = pruned.bits[b / 8] & (1u << (b % 8)), had = h.bits[b / 8] & (1u << (b % 8));
            if (kept && (!had || !sst_world_flag_allowed(SST_WORLD_SCENE, b) || (w.scene_receipts[b / 8] & (1u << (b % 8)))))
                FUZZ_FAIL("history: prune kept or added bit %u", b);
        }
        uint8_t owned[SST_WORLD_BYTES];
        for (unsigned i = 0; i < sizeof owned; i++) owned[i] = (uint8_t)fuzz_next(r);
        (void)sst_scene_history_recover(&h, owned, &w);
        for (unsigned b = 0; b < SST_WORLD_BITS; b++)
            if ((w.known[SST_WORLD_SCENE][b / 8] & (1u << (b % 8))) &&
                (!(h.bits[b / 8] & owned[b / 8] & (1u << (b % 8))) || !sst_world_flag_allowed(SST_WORLD_SCENE, b)))
                FUZZ_FAIL("history: recover learned unproven bit %u", b);
    } else if (memcmp(&h, &before, sizeof h)) FUZZ_FAIL("history: a rejected load (%d) changed memory", (int)result);
}

// ---- server addresses into an exact-size host buffer.
static const char *const server_pieces[] = {"tcp://", "[", "]", ":", "::1", "127.0.0.1", "localhost", " ", "7623",
                                             "65535", "65536", "0", "-1", "+5", "1e3", "\t", "fe80::1%eth0", ":::"};
static void server_case(FuzzRng *r) {
    char *s = random_text(r, server_pieces, sizeof server_pieces / sizeof *server_pieces, 400);
    int host_size = fuzz_chance(r, 70) ? 128 : 1 + (int)fuzz_below(r, 140);
    char *host = malloc((size_t)host_size); memset(host, 0x5a, (size_t)host_size);
    uint16_t port = 0;
    targets[T_SERVER].tried++;
    if (sst_parse_server(s, host, host_size, &port)) {
        targets[T_SERVER].accepted++;
        size_t hl = strnlen(host, (size_t)host_size);
        if (hl == 0 || hl >= (size_t)host_size || !port) FUZZ_FAIL("server: accepted '%s' as host len %zu port %u", s, hl, port);
    }
    free(host); free(s);
}

// ---- settings keys and values (the engine's settings file), then save.
static const char *const setting_keys[] = {"sst_name", "sst_room", "sst_team", "sst_server", "sst_auto_reconnect",
    "sst_use_udp", "sst_show_names", "sst_show_avatars", "sst_sync_progress", "sst_sync_enemies", "sst_sync_enemy_motion",
    "sst_sync_props", "sst_sync_pickups", "sst_show_notices", "sst_host_port", "sst_", "sst_unknown", "name", ""};
static const char *const value_pieces[] = {"1", "0", "-1", "65535", "65536", "99999999999999999999", "\xc3\xa9",
                                           "\xe2\x82", "\xf0\x9f\x98\x80", "\x80", " ", "=", "\n", "%s%n", "x"};
static void settings_case(FuzzRng *r) {
    const char *key = setting_keys[fuzz_below(r, sizeof setting_keys / sizeof *setting_keys)];
    char *k = malloc(strlen(key) + 1); strcpy(k, key);
    char *v = random_text(r, value_pieces, sizeof value_pieces / sizeof *value_pieces, 500);
    targets[T_SETTINGS].tried++;
    if (sst_settings_load(k, v)) targets[T_SETTINGS].accepted++;
    if (!memchr(g_sst.name, 0, sizeof g_sst.name) || !memchr(g_sst.room, 0, sizeof g_sst.room) ||
        !memchr(g_sst.team, 0, sizeof g_sst.team) || !memchr(g_sst.server, 0, sizeof g_sst.server))
        FUZZ_FAIL("settings: string unterminated after %s", key);
    if (fuzz_chance(r, 2)) {
        char *text = NULL; size_t len = 0;
        FILE *f = open_memstream(&text, &len);
        sst_settings_save(f); fclose(f); sink += (unsigned)len; free(text);
    }
    free(k); free(v);
}

// ---- enemy-animation policy and native state names.
static const char *const anim_pieces[] = {"frames", "clips", "states", "::StateID_", "dAcEbc_c", "Wait", "_", ":", "9"};
static void anim_text_case(FuzzRng *r) {
    char *a = random_text(r, anim_pieces, sizeof anim_pieces / sizeof *anim_pieces, 200);
    char *b = random_text(r, anim_pieces, sizeof anim_pieces / sizeof *anim_pieces, 100);
    SstAnimPolicy policy = (SstAnimPolicy)99;
    targets[T_ANIM_TEXT].tried++;
    if (sst_anim_policy_parse(a, &policy)) {
        targets[T_ANIM_TEXT].accepted++;
        if (policy > SST_ANIM_POLICY_STATES) FUZZ_FAIL("anim: policy %d", (int)policy);
    }
    targets[T_ANIM_TEXT].tried++;
    if (sst_anim_state_name_ok(a, b)) targets[T_ANIM_TEXT].accepted++;
    free(a); free(b);
}

// ---- UTF-8 cuts: for valid UTF-8, every cut is a complete, valid prefix.
static size_t utf8_valid_len(const unsigned char *s, size_t n) { // bytes of complete characters, or SIZE_MAX
    size_t i = 0;
    while (i < n) {
        unsigned char c = s[i];
        size_t need = c < 0x80 ? 1 : (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 ? 4 : 0;
        if (!need || i + need > n) return SIZE_MAX;
        for (size_t k = 1; k < need; k++) if ((s[i + k] & 0xc0) != 0x80) return SIZE_MAX;
        i += need;
    }
    return i;
}
static void utf8_case(FuzzRng *r) {
    static const char *const chars[] = {"a", "\xc3\xa9", "\xe2\x82\xac", "\xf0\x9f\x98\x80", "~"};
    char buf[200]; size_t n = 0;
    unsigned count = fuzz_below(r, 40);
    for (unsigned i = 0; i < count; i++) {
        const char *c = chars[fuzz_below(r, 5)]; size_t l = strlen(c);
        if (n + l >= sizeof buf) break;
        memcpy(buf + n, c, l); n += l;
    }
    bool valid = true;
    if (fuzz_chance(r, 30) && n) { buf[fuzz_below(r, (unsigned)n)] = (char)(0x80 + fuzz_below(r, 0x80)); valid = false; }
    buf[n] = 0;
    char *s = malloc(n + 1); memcpy(s, buf, n + 1);
    for (size_t max = 0; max <= n + 1; max++) {
        size_t cut = sst_utf8_prefix(s, max);
        targets[T_UTF8].tried++;
        if (cut > max || cut > n) FUZZ_FAIL("utf8: cut %zu beyond %zu/%zu", cut, max, n);
        if (valid && utf8_valid_len((const unsigned char *)s, cut) != cut) FUZZ_FAIL("utf8: cut %zu of valid text splits a character", cut);
        if (cut == n) targets[T_UTF8].accepted++;
        char dst[80]; size_t cap = max < sizeof dst ? max : sizeof dst;
        sst_utf8_copy(dst, cap, s);
        if (cap && strlen(dst) >= cap) FUZZ_FAIL("utf8: copy overran cap %zu", cap);
    }
    free(s);
}

// ---- netdiag: hostile snapshots and event text, flushed into a small log.
static char netdiag_path[400];
static void netdiag_case(FuzzRng *r, uint64_t *now) {
    SstNetDiagSnap s = {.status = (uint8_t)fuzz_below(r, 6), .phase = (uint8_t)fuzz_below(r, 8),
                        .failure = (uint8_t)fuzz_below(r, 14), .udp_state = (uint8_t)fuzz_below(r, 9),
                        .reject = (uint8_t)fuzz_below(r, 6), .auto_reconnect = fuzz_chance(r, 50),
                        .failure_serial = fuzz_below(r, 4), .attempts = (unsigned)fuzz_next(r),
                        .retry_in_s = (unsigned)fuzz_next(r), .roster = (int)fuzz_next(r)};
    if (fuzz_chance(r, 20)) { s.status = (uint8_t)fuzz_next(r); s.phase = (uint8_t)fuzz_next(r); s.failure = (uint8_t)fuzz_next(r);
                              s.udp_state = (uint8_t)fuzz_next(r); s.reject = (uint8_t)fuzz_next(r); }
    *now += fuzz_chance(r, 5) ? 40000 : fuzz_below(r, 1500);
    if (fuzz_chance(r, 3)) *now -= fuzz_below(r, 5000);
    sst_netdiag_note(&s, *now);
    if (fuzz_chance(r, 30)) sst_netdiag_rtt((unsigned)fuzz_next(r));
    if (fuzz_chance(r, 30)) {
        char text[300]; size_t n = fuzz_below(r, sizeof text);
        for (size_t i = 0; i < n; i++) text[i] = (char)(1 + fuzz_below(r, 255));
        text[n] = 0;
        sst_netdiag_event("event %s", text);
    }
    if (fuzz_chance(r, 3)) sst_netdiag_session();
    targets[T_NETDIAG].tried++;
    if (sst_netdiag_flush(*now, fuzz_chance(r, 10))) targets[T_NETDIAG].accepted++;
    struct stat st;
    if (!stat(netdiag_path, &st) && (size_t)st.st_size > SST_NETDIAG_ROTATE_BYTES + SST_NETDIAG_LINES * (SST_NETDIAG_LINE + 1) + 160)
        FUZZ_FAIL("netdiag: log grew to %lld bytes", (long long)st.st_size);
}
static void netdiag_check_log(void) {
    static uint8_t data[SST_NETDIAG_ROTATE_BYTES * 2];
    size_t n = get_file(netdiag_path, data, sizeof data), line = 0;
    if (!n) FUZZ_FAIL("netdiag: nothing written");
    for (size_t i = 0; i < n; i++) {
        if (data[i] == '\n') { line = 0; continue; }
        if (data[i] < 32) FUZZ_FAIL("netdiag: control byte 0x%02x in the log", data[i]);
        if (++line >= SST_NETDIAG_LINE) FUZZ_FAIL("netdiag: line longer than %d bytes", SST_NETDIAG_LINE);
    }
}

// ---- backups: synthetic save folder, hostile entries in the backup root.
static void backup_case(FuzzRng *r, unsigned index) {
    char saves[400], backups[400], p[1300], out[1024], why[256];
    snprintf(saves, sizeof saves, "%s/saves", root);
    snprintf(backups, sizeof backups, "%s/backups-%u", root, index);
    mkdir(saves, 0755);
    snprintf(p, sizeof p, "%s/wiiking2.sav", saves); put_file(p, (const uint8_t *)"SLOTS-v1", 8);
    mkdir(backups, 0755);
    static const char *const names[] = {"20260101-000000", "20260101-000000-01", "20260101-000000-99", "99999999-999999",
        "00000000-000000", "20261212-246099", "2026010-0000000", "20260101-000000-1x", "20260101_000000", ".partial-x-1",
        "notes.txt", "20260101-000000-", "19700101-000000", "20380119-031408", "29991231-235959-00", "20261212-120000"};
    char oldest[32] = "", foreign[8][40]; unsigned foreign_n = 0;
    unsigned entries = fuzz_below(r, 10);
    for (unsigned i = 0; i < entries; i++) {
        char name[40];
        if (fuzz_chance(r, 80)) snprintf(name, sizeof name, "%s", names[fuzz_below(r, 16)]);
        else { // random digits in the stamp shape
            for (int k = 0; k < 15; k++) name[k] = (char)('0' + fuzz_below(r, 10));
            name[8] = '-'; name[15] = 0;
        }
        snprintf(p, sizeof p, "%s/%s", backups, name);
        if (exists(p)) continue;
        bool file = fuzz_chance(r, 15);
        if (file) put_file(p, (const uint8_t *)"F", 1); else mkdir(p, 0755);
        size_t len = strlen(name);
        bool ours = (len == 15 || len == 18) && name[8] == '-' && strspn(name, "0123456789") == 8 &&
                    strspn(name + 9, "0123456789") == 6 && (len == 15 || (name[15] == '-' && strspn(name + 16, "0123456789") == 2));
        if (ours && (!*oldest || strcmp(name, oldest) < 0)) snprintf(oldest, sizeof oldest, "%s", name);
        if (!ours && strncmp(name, ".partial-", 9) && foreign_n < 8) snprintf(foreign[foreign_n++], sizeof foreign[0], "%s", name);
    }
    int keep = (int)fuzz_below(r, 4) - 1;
    if (fuzz_chance(r, 15)) { // failing shapes: missing save folder, a root that is a file, no root
        static unsigned failing;
        char root_file[420], missing[420];
        snprintf(root_file, sizeof root_file, "%s/root-file", root);
        snprintf(missing, sizeof missing, "%s/no-saves", root);
        put_file(root_file, (const uint8_t *)"FILE", 4);
        why[0] = 0;
        unsigned shape = failing++ % 3;
        bool ok = shape == 0 ? sst_backup_saves(missing, backups, keep, out, sizeof out, why, sizeof why) :
                  shape == 1 ? sst_backup_saves(saves, root_file, keep, out, sizeof out, why, sizeof why) :
                               sst_backup_saves(saves, "", keep, out, sizeof out, why, sizeof why);
        targets[T_BACKUP].tried++;
        if (ok || !why[0]) FUZZ_FAIL("backup: failing shape %u succeeded or gave no reason", shape);
        uint8_t back[8];
        if (get_file(root_file, back, sizeof back) != 4 || memcmp(back, "FILE", 4)) FUZZ_FAIL("backup: changed a root that is a file");
        wipe(backups);
        return;
    }
    targets[T_BACKUP].tried++;
    if (sst_backup_saves(saves, backups, keep, out, sizeof out, why, sizeof why)) {
        targets[T_BACKUP].accepted++;
        snprintf(p, sizeof p, "%s/wiiking2.sav", out);
        if (!exists(p)) FUZZ_FAIL("backup: %s has no save copy", out);
        if (*oldest) { snprintf(p, sizeof p, "%s/%s", backups, oldest); if (!exists(p)) FUZZ_FAIL("backup: baseline %s pruned", oldest); }
    } else if (!why[0]) FUZZ_FAIL("backup: failed without a reason");
    for (unsigned i = 0; i < foreign_n; i++) {
        snprintf(p, sizeof p, "%s/%s", backups, foreign[i]);
        if (!exists(p)) FUZZ_FAIL("backup: removed foreign entry %s", foreign[i]);
    }
    wipe(backups);
}

int main(int argc, char **argv) {
    uint64_t seed_value = argc > 1 ? strtoull(argv[1], NULL, 0) : 0x5375737432303238ull;
    unsigned cases = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : 40000;
    alarm(120);
    FuzzRng r = {seed_value};
    const char *tmp = getenv("TMPDIR");
    snprintf(root, sizeof root, "%s/sst-fuzz-file-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(root)) FUZZ_FAIL("mkdtemp");
    // A genuine history file from the real writer is the seed.
    char path[400]; snprintf(path, sizeof path, "%s/seed-history.bin", root);
    SstSceneHistory seed_history; memset(&seed_history, 0, sizeof seed_history);
    for (unsigned i = 0; i < sizeof seed_history.bits; i += 3) seed_history.bits[i] = (uint8_t)(0x11 * (i % 15));
    if (!sst_scene_history_save(&seed_history, path)) FUZZ_FAIL("history seed save");
    history_size = get_file(path, history_valid, sizeof history_valid);
    if (history_size < 21 || history_size >= sizeof history_valid) FUZZ_FAIL("history seed size %zu", history_size);
    sst_netdiag_reset();
    snprintf(netdiag_path, sizeof netdiag_path, "%s/sst-netdiag.log", root);
    sst_netdiag_set_path(netdiag_path);
    uint64_t now = 1000;
    unsigned backups = 0;
    for (unsigned i = 0; i < cases; i++) {
        switch (i % 8) {
        case 0: history_case(&r); break;
        case 1: server_case(&r); break;
        case 2: settings_case(&r); break;
        case 3: anim_text_case(&r); break;
        case 4: utf8_case(&r); break;
        case 5: case 6: netdiag_case(&r, &now); break;
        default: if (i % 2000 == 7) backup_case(&r, backups++); else utf8_case(&r); break;
        }
    }
    sst_netdiag_flush(now, true);
    netdiag_check_log();
    SstNetDiagStats ns = sst_netdiag_stats();
    if (!ns.rotations && cases >= 40000) FUZZ_FAIL("netdiag: the log never rotated (vacuous)");
    sst_netdiag_reset();
    wipe(root);
    int bad = 0;
    fprintf(stderr, "fuzz_file seed=0x%llx cases=%u\n", (unsigned long long)seed_value, cases);
    for (int t = 0; t < T_COUNT; t++) {
        fprintf(stderr, "  %-10s tried %7u accepted %7u\n", targets[t].name, targets[t].tried, targets[t].accepted);
        if (!targets[t].accepted || (t != T_NETDIAG && targets[t].accepted >= targets[t].tried)) bad = 1;
    }
    fprintf(stderr, "  netdiag recorded %u written %u rotations %u\n", ns.recorded, ns.written, ns.rotations);
    if (bad) FUZZ_FAIL("a target never accepted or never rejected input (vacuous fuzz)");
    fprintf(stderr, "fuzz_file OK\n");
    return 0;
}
