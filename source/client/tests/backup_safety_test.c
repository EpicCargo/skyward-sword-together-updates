// Save-backup safety: crash in the middle of a backup, disk full, clock skew, retention bounds,
// baseline retention, same-second backups, atomic extra capture, long and unicode paths.
// Uses only synthetic fixtures inside a fresh mkdtemp folder; never touches real saves.
#include "../src/sst_backup.h"
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <utime.h>
#include <unistd.h>

static int failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); failures++; } } while (0)

static char root[256], saves[512], backups[512];

static void put(const char *path, const char *data, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(2); }
    if (n && fwrite(data, 1, n, f) != n) exit(2);
    fclose(f);
}
static bool same(const char *path, const char *data, size_t n) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char *buf = malloc(n + 1);
    size_t got = fread(buf, 1, n + 1, f);
    fclose(f);
    bool ok = got == n && !memcmp(buf, data, n);
    free(buf);
    return ok;
}
// Counts complete backups (YYYYmmdd-HHMMSS[-NN]) and staging folders in the backup root.
static void count(const char *dir, int *complete, int *staging) {
    *complete = *staging = 0;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t n = strlen(e->d_name);
        if (!strncmp(e->d_name, ".partial-", 9)) (*staging)++;
        else if ((n == 15 || n == 18) && e->d_name[8] == '-') (*complete)++;
    }
    closedir(d);
}
static void wipe(const char *dir) {
    char cmd[1200];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd)) {}
}
static bool exists(const char *p) { struct stat st; return !stat(p, &st); }

static void test_extra_capture_is_part_of_the_backup(void) {
    char out[1024], why[256], p[1200];
    char world[2 * 21440];
    for (size_t i = 0; i < sizeof world; i++) world[i] = (char)(i * 7);
    CHECK(sst_backup_saves_extra(saves, backups, 5, "unsaved-world.bin", world, sizeof world,
                                 out, sizeof out, why, sizeof why));
    snprintf(p, sizeof p, "%s/unsaved-world.bin", out); CHECK(same(p, world, sizeof world));
    snprintf(p, sizeof p, "%s/wiiking2.sav", out); CHECK(same(p, "SLOTS-v1", 8));
    // A name that could escape the backup folder or replace a save file is refused, nothing created.
    int before, after, staging;
    count(backups, &before, &staging);
    CHECK(!sst_backup_saves_extra(saves, backups, 5, "../escape.bin", world, 4, out, sizeof out, why, sizeof why));
    CHECK(!sst_backup_saves_extra(saves, backups, 5, "wiiking2.sav", world, 4, out, sizeof out, why, sizeof why));
    CHECK(why[0]);
    count(backups, &after, &staging);
    CHECK(after == before && staging == 0);
    snprintf(p, sizeof p, "%s/escape.bin", root); CHECK(!exists(p));
}

static void test_same_second_backups_do_not_block(void) {
    char out[1024], first[1024], why[256];
    time_t t0 = time(NULL);
    CHECK(sst_backup_saves(saves, backups, 0, first, sizeof first, why, sizeof why));
    for (int i = 0; i < 4; i++) CHECK(sst_backup_saves(saves, backups, 0, out, sizeof out, why, sizeof why));
    CHECK(strcmp(first, out));
    // The old code slept a full second per collision on the game's input thread.
    CHECK(time(NULL) - t0 <= 2);
}

static void test_interrupted_backup_is_never_complete(void) {
    char out[1024], why[256], stale[1200], p[1300];
    // Simulate a crash in the middle of a copy: a staging folder with a truncated save.
    snprintf(stale, sizeof stale, "%s/.partial-20200101-000000-99999", backups);
    CHECK(!mkdir(stale, 0755));
    snprintf(p, sizeof p, "%s/wiiking2.sav", stale); put(p, "SLO", 3);
    struct utimbuf old_times = {time(NULL) - 3600, time(NULL) - 3600};
    CHECK(!utime(stale, &old_times)); // crashed an hour ago
    // A fresh staging folder of another live instance (host and guest on one PC) is not ours.
    char live[1200];
    snprintf(live, sizeof live, "%s/.partial-20200101-000001-99998", backups);
    CHECK(!mkdir(live, 0755));
    int complete, staging;
    count(backups, &complete, &staging);
    CHECK(staging == 2);
    int before = complete;
    CHECK(sst_backup_saves(saves, backups, 0, out, sizeof out, why, sizeof why));
    count(backups, &complete, &staging);
    CHECK(staging == 1 && complete == before + 1); // stale partial removed, never counted
    CHECK(!exists(stale));
    CHECK(exists(live));                           // another instance's copy in progress survives
    rmdir(live);
}

static void test_disk_full_keeps_existing_backups(void) {
    char out[1024], why[256], big[1200];
    // A save larger than the allowed file size makes the copy fail like ENOSPC would.
    snprintf(big, sizeof big, "%s/big.sav", saves);
    static char blob[256 * 1024];
    memset(blob, 'x', sizeof blob);
    put(big, blob, sizeof blob);
    int before, staging, after;
    count(backups, &before, &staging);
    signal(SIGXFSZ, SIG_IGN);
    struct rlimit old, lim;
    getrlimit(RLIMIT_FSIZE, &old);
    lim = old; lim.rlim_cur = 64 * 1024;
    CHECK(!setrlimit(RLIMIT_FSIZE, &lim));
    bool ok = sst_backup_saves(saves, backups, 1, out, sizeof out, why, sizeof why);
    setrlimit(RLIMIT_FSIZE, &old);
    CHECK(!ok);
    CHECK(strstr(why, "big.sav") != NULL);
    count(backups, &after, &staging);
    CHECK(after == before);   // keep=1 must not prune anything when the new backup failed
    CHECK(staging == 0);      // the partial copy is removed
    // The extra capture failing (disk full on the last file) is also all-or-nothing.
    unlink(big);
    CHECK(!setrlimit(RLIMIT_FSIZE, &lim));
    ok = sst_backup_saves_extra(saves, backups, 1, "unsaved-world.bin", blob, sizeof blob,
                                out, sizeof out, why, sizeof why);
    setrlimit(RLIMIT_FSIZE, &old);
    CHECK(!ok);
    count(backups, &after, &staging);
    CHECK(after == before && staging == 0);
    signal(SIGXFSZ, SIG_DFL);
}

static void test_retention_is_bounded_and_keeps_the_baseline(void) {
    char dir[600], out[1024], why[256], baseline[1024], p[1200];
    snprintf(dir, sizeof dir, "%s/retention", root);
    CHECK(sst_backup_saves(saves, dir, 3, baseline, sizeof baseline, why, sizeof why));
    // A user folder in the backup root is not ours to delete.
    snprintf(p, sizeof p, "%s/keep-me", dir); CHECK(!mkdir(p, 0755));
    for (int i = 0; i < 12; i++) CHECK(sst_backup_saves(saves, dir, 3, out, sizeof out, why, sizeof why));
    int complete, staging;
    count(dir, &complete, &staging);
    CHECK(complete == 4);          // newest 3 + the oldest baseline: bounded
    CHECK(exists(baseline));       // the pre-co-op copy survives any number of sessions
    CHECK(exists(out));
    CHECK(exists(p));
}

static void test_clock_skew_never_prunes_the_new_backup(void) {
    char dir[600], out[1024], why[256], p[1200];
    snprintf(dir, sizeof dir, "%s/skew", root);
    CHECK(sst_backup_saves(saves, dir, 1, out, sizeof out, why, sizeof why));
    // Backups from a clock that was ahead sort after anything made now.
    for (int i = 0; i < 3; i++) {
        snprintf(p, sizeof p, "%s/2999010%d-000000", dir, i + 1); CHECK(!mkdir(p, 0755));
    }
    CHECK(sst_backup_saves(saves, dir, 1, out, sizeof out, why, sizeof why));
    CHECK(exists(out)); // previously the just-made backup was the "oldest" and was deleted
    snprintf(p, sizeof p, "%s/wiiking2.sav", out); CHECK(same(p, "SLOTS-v1", 8));
}

// A clock stepped back a few seconds (time sync, WSL drift) must still name the new backup newest,
// so retention keeps the true baseline instead of pruning it.
static void test_small_clock_step_back_keeps_order(void) {
    char dir[600], out[1024], why[256], first[1024], p[1200], stamp[32];
    snprintf(dir, sizeof dir, "%s/stepback", root);
    CHECK(sst_backup_saves(saves, dir, 2, first, sizeof first, why, sizeof why));
    time_t ahead = time(NULL) + 90;
    strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", localtime(&ahead));
    snprintf(p, sizeof p, "%s/%s", dir, stamp); CHECK(!mkdir(p, 0755)); // made "before" the clock stepped back
    for (int i = 0; i < 4; i++) {
        CHECK(sst_backup_saves(saves, dir, 2, out, sizeof out, why, sizeof why));
        const char *leaf = strrchr(out, '/');
        CHECK(leaf && strncmp(leaf + 1, stamp, 15) == 0 && strcmp(leaf + 1, stamp) > 0);
    }
    CHECK(exists(first)); // the baseline survives
    CHECK(exists(out));
}

static void test_paths(void) {
    char out[4096], why[256], p[4200];
    // Unicode (UTF-8) folder names, as used for user names on Linux/Steam Deck.
    char usaves[700], ubackups[700];
    snprintf(usaves, sizeof usaves, "%s/s\xc3\xa4" "ve \xe3\x82\xbb\xe3\x83\xbc\xe3\x83\x96", root);
    snprintf(ubackups, sizeof ubackups, "%s/b\xc3\xa4" "ckups \xf0\x9f\x97\xa1/save_0", root);
    CHECK(!mkdir(usaves, 0755));
    snprintf(p, sizeof p, "%s/wiiking2.sav", usaves); put(p, "UNICODE", 7);
    CHECK(sst_backup_saves(usaves, ubackups, 2, out, sizeof out, why, sizeof why));
    snprintf(p, sizeof p, "%s/wiiking2.sav", out); CHECK(same(p, "UNICODE", 7));
    // A backup root too long for the internal path buffer is refused instead of truncated.
    char longroot[3000];
    int n = snprintf(longroot, sizeof longroot, "%s/", root);
    for (int i = 0; n < 2100; i++) longroot[n++] = i % 200 == 199 ? '/' : 'a';
    longroot[n] = 0;
    CHECK(!sst_backup_saves(saves, longroot, 2, out, sizeof out, why, sizeof why));
    CHECK(why[0]);
    // why/out buffers may be NULL.
    CHECK(!sst_backup_saves("/nonexistent/sst", backups, 2, NULL, 0, NULL, 0));
}

static void test_save_is_never_modified(void) {
    char out[1024], why[256], p[700];
    snprintf(p, sizeof p, "%s/wiiking2.sav", saves);
    CHECK(sst_backup_saves(saves, backups, 2, out, sizeof out, why, sizeof why));
    CHECK(same(p, "SLOTS-v1", 8));
}

int main(void) {
    const char *tmp = getenv("TMPDIR");
    snprintf(root, sizeof root, "%s/sst-backup-safety-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(root)) { perror("mkdtemp"); return 2; }
    snprintf(saves, sizeof saves, "%s/save/save_0", root);
    snprintf(backups, sizeof backups, "%s/sst-backups/save_0", root);
    char p[700];
    snprintf(p, sizeof p, "%s/save", root); mkdir(p, 0755); mkdir(saves, 0755);
    snprintf(p, sizeof p, "%s/wiiking2.sav", saves); put(p, "SLOTS-v1", 8);
    snprintf(p, sizeof p, "%s/sst-scenes-v1.bin", saves); put(p, "HIST", 4);

    test_extra_capture_is_part_of_the_backup();
    test_same_second_backups_do_not_block();
    test_interrupted_backup_is_never_complete();
    test_disk_full_keeps_existing_backups();
    test_retention_is_bounded_and_keeps_the_baseline();
    test_clock_skew_never_prunes_the_new_backup();
    test_small_clock_step_back_keeps_order();
    test_paths();
    test_save_is_never_modified();

    wipe(root);
    if (failures) { fprintf(stderr, "backup_safety_test: %d failure(s)\n", failures); return 1; }
    puts("backup safety: atomic staging, crash leftovers, disk full, clock skew, bounded retention with baseline, paths PASS");
    return 0;
}
