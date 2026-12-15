// sst_path.h: strict UTF-8 <-> UTF-16 conversion (the code Windows runs before every wide file call)
// and SST's own files in folders with non-ASCII names: backups, scene history, outage carry, network
// log. Usage: path_test [scratch folder]. Also builds for Windows (compile check of the wide branch).
#include "../src/sst_backup.h"
#include "../src/sst_netdiag.h"
#include "../src/sst_path.h"
#include "../src/sst_scene_history.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#include <process.h>
#define getpid _getpid
#define close _close
#else
#include <unistd.h>
#endif

#ifdef _WIN32
#define SCRATCH "."
#else
#define SCRATCH "/tmp"
#endif
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d %s (errno %d)\n", __FILE__, __LINE__, #x, errno); exit(1); } } while (0)

static void to16(const char *utf8, const uint16_t *want, int n) {
    uint16_t out[64];
    CHECK(sst_utf8_to_utf16(utf8, out, 64) == n);
    CHECK(!memcmp(out, want, ((size_t)n + 1) * sizeof *out));
    CHECK(sst_utf8_to_utf16(utf8, out, (size_t)n + 1) == n);          // exact fit, terminator included
    errno = 0; CHECK(sst_utf8_to_utf16(utf8, out, (size_t)n) == -1 && errno == ENAMETOOLONG);
    char back[256];
    CHECK(sst_utf16_to_utf8(want, back, sizeof back) == (int)strlen(utf8) && !strcmp(back, utf8));
    CHECK(sst_utf16_to_utf8(want, back, strlen(utf8) + 1) == (int)strlen(utf8));
    errno = 0; CHECK(sst_utf16_to_utf8(want, back, strlen(utf8)) == -1 && errno == ENAMETOOLONG);
}
static void bad8(const char *utf8) {
    uint16_t out[64];
    errno = 0; CHECK(sst_utf8_to_utf16(utf8, out, 64) == -1 && errno == EILSEQ);
}
static void bad16(const uint16_t *utf16) {
    char out[64];
    errno = 0; CHECK(sst_utf16_to_utf8(utf16, out, sizeof out) == -1 && errno == EILSEQ);
}

static void conversion(void) {
    to16("", (uint16_t[]){0}, 0);
    to16("save/save_0", (uint16_t[]){'s','a','v','e','/','s','a','v','e','_','0',0}, 11);
    to16("\x7f", (uint16_t[]){0x7F, 0}, 1);
    to16("\xc2\x80\xdf\xbf", (uint16_t[]){0x80, 0x7FF, 0}, 2);                       // 2-byte range ends
    to16("\xe0\xa0\x80\xef\xbf\xbf", (uint16_t[]){0x800, 0xFFFF, 0}, 2);             // 3-byte range ends
    to16("\xed\x9f\xbf\xee\x80\x80", (uint16_t[]){0xD7FF, 0xE000, 0}, 2);            // around the surrogates
    to16("\xd0\x98\xd0\xb2\xd0\xb0\xd0\xbd", (uint16_t[]){0x418, 0x432, 0x430, 0x43D, 0}, 4);   // Cyrillic
    to16("\xe3\x83\xa6\xe3\x83\xbc\xe3\x82\xb6", (uint16_t[]){0x30E6, 0x30FC, 0x30B6, 0}, 3);   // Japanese
    to16("\xf0\x9f\x98\x80", (uint16_t[]){0xD83D, 0xDE00, 0}, 2);                    // U+1F600, a pair
    to16("\xf0\x90\x80\x80\xf4\x8f\xbf\xbf", (uint16_t[]){0xD800, 0xDC00, 0xDBFF, 0xDFFF, 0}, 4);
    to16("C:\\Users\\\xd0\x98\\\xf0\x9f\x98\x80", (uint16_t[]){'C',':','\\','U','s','e','r','s','\\',0x418,'\\',0xD83D,0xDE00,0}, 13);
    bad8("\x80"); bad8("a\xbf"); bad8("\xff"); bad8("\xfe");         // stray continuation, never-valid bytes
    bad8("\xc0\xaf"); bad8("\xc1\xbf"); bad8("\xe0\x9f\xbf"); bad8("\xf0\x8f\xbf\xbf"); // overlong
    bad8("\xed\xa0\x80"); bad8("\xed\xbf\xbf"); bad8("\xed\xa0\xbd\xed\xb8\x80");       // encoded surrogates
    bad8("\xf4\x90\x80\x80"); bad8("\xf5\x80\x80\x80"); bad8("\xf8\x88\x80\x80\x80");   // past U+10FFFF
    bad8("\xd0"); bad8("\xe3\x83"); bad8("\xf0\x9f\x98"); bad8("\xe3\x83/"); bad8("\xd0\xd0\x98"); // cut off
    bad16((uint16_t[]){0xD83D, 0});            // high half alone
    bad16((uint16_t[]){0xD83D, 'a', 0});
    bad16((uint16_t[]){0xDE00, 0});            // low half alone
    bad16((uint16_t[]){0xDE00, 0xD83D, 0});    // halves swapped
    uint16_t none[1]; char none8[1];
    errno = 0; CHECK(sst_utf8_to_utf16("", none, 0) == -1 && errno == ENAMETOOLONG);
    errno = 0; CHECK(sst_utf16_to_utf8((uint16_t[]){0}, none8, 0) == -1 && errno == ENAMETOOLONG);
    // A surrogate pair must fit whole: never half a character.
    uint16_t two[2];
    errno = 0; CHECK(sst_utf8_to_utf16("\xf0\x9f\x98\x80", two, 2) == -1 && errno == ENAMETOOLONG);
}

static void put(const char *path, const char *text) {
    FILE *f = sst_path_fopen(path, "wb");
    CHECK(f && fwrite(text, 1, strlen(text), f) == strlen(text) && !fclose(f));
}
static void expect(const char *path, const char *text) {
    char got[256];
    FILE *f = sst_path_fopen(path, "rb");
    CHECK(f);
    size_t n = fread(got, 1, sizeof got - 1, f);
    got[n] = 0; fclose(f);
    CHECK(!strcmp(got, text));
}
static unsigned count(const char *dir, const char *name) {
    unsigned n = 0;
    SstDir *d = sst_dir_open(dir);
    CHECK(d);
    for (const char *e; (e = sst_dir_read(d));) if (!strcmp(e, name)) n++;
    sst_dir_close(d);
    return n;
}
static void join(char *out, size_t cap, const char *dir, const char *name) {
    CHECK((size_t)snprintf(out, cap, "%s/%s", dir, name) < cap);
}

// One user folder name per script the review named, plus an emoji (a UTF-16 surrogate pair).
static const char *const folders[] = {
    "\xd0\x98\xd0\xb2\xd0\xb0\xd0\xbd \xd0\x9f\xd0\xb5\xd1\x82\xd1\x80\xd0\xbe\xd0\xb2",   // Cyrillic
    "\xe3\x83\xa6\xe3\x83\xbc\xe3\x82\xb6\xe3\x83\xbc",                                 // Japanese
    "link \xf0\x9f\x98\x80 caf\xc3\xa9",                                                // emoji, Latin-1
};

static void files(const char *root) {
    char a[1024], b[1024], c[1024];
    SstPathStat st;
    // Plain file calls.
    join(a, sizeof a, root, "\xd1\x84\xd0\xb0\xd0\xb9\xd0\xbb.bin");
    join(b, sizeof b, root, "\xe6\x96\xb0.bin");
    CHECK(!sst_path_exists(a));
    errno = 0; CHECK(!sst_path_fopen(a, "rb") && errno == ENOENT);
    errno = 0; CHECK(sst_path_stat(a, &st) == -1 && errno == ENOENT);
    put(a, "one");
    CHECK(sst_path_exists(a) && !sst_path_stat(a, &st) && st.regular && !st.directory && st.size == 3 && st.mtime > 0);
    CHECK(!sst_path_stat(root, &st) && st.directory && !st.regular);
    CHECK(count(root, "\xd1\x84\xd0\xb0\xd0\xb9\xd0\xbb.bin") == 1 && count(root, ".") == 1 && count(root, "..") == 1);
    int fd = sst_path_open(a, O_WRONLY | O_CREAT | O_EXCL, 0600);
    CHECK(fd < 0 && errno == EEXIST);
    fd = sst_path_open(b, O_WRONLY | O_CREAT | O_EXCL, 0600);
    CHECK(fd >= 0 && !close(fd));
    put(b, "two");
    CHECK(sst_path_replace(a, b));                       // replaces an existing file
    CHECK(!sst_path_exists(a)); expect(b, "one");
    CHECK(!sst_path_rename(b, a) && !sst_path_exists(b)); expect(a, "one");
    CHECK(!sst_path_unlink(a) && !sst_path_exists(a));
    errno = 0; CHECK(sst_path_remove(a) == -1 && errno == ENOENT);
    put(a, "x"); CHECK(!sst_path_remove(a));
    join(c, sizeof c, root, "\xd0\xbf\xd0\xb0\xd0\xbf\xd0\xba\xd0\xb0");
    CHECK(!sst_path_mkdir(c));
    errno = 0; CHECK(sst_path_mkdir(c) == -1 && errno == EEXIST);
    sst_path_sync_dir(c);
    CHECK(!sst_path_rmdir(c) && !sst_path_exists(c));
    errno = 0; CHECK(!sst_dir_open(c) && errno == ENOENT);

    // The mod's own files, as the engine bridge places them: <data>/save/save_0 and <data>/sst-backups.
    char save[1024], slot[1024], backups[1024], out[2048], why[200];
    join(save, sizeof save, root, "save"); CHECK(!sst_path_mkdir(save));
    join(slot, sizeof slot, save, "save_0"); CHECK(!sst_path_mkdir(slot));
    join(backups, sizeof backups, root, "sst-backups/save_0");
    join(a, sizeof a, slot, "wiiking2.sav"); put(a, "game save");

    SstSceneHistory history = {0}, loaded = {0};
    history.bits[3] = 0x5a;
    join(a, sizeof a, slot, "sst-scenes-v1.bin");
    CHECK(sst_scene_history_load(&loaded, a) == SST_HISTORY_MISSING);
    CHECK(sst_scene_history_save(&history, a) && sst_scene_history_save(&history, a));   // second replaces
    CHECK(sst_scene_history_load(&loaded, a) == SST_HISTORY_OK && !memcmp(loaded.bits, history.bits, sizeof history.bits));

    SstOutageCarry carry = {0}, restored = {0};
    carry.rose[1] = 0x81; carry.armed = 1; snprintf(carry.session, sizeof carry.session, "room");
    join(b, sizeof b, slot, "sst-outage-v1.bin");
    CHECK(sst_outage_load(&restored, b) == SST_HISTORY_MISSING);
    CHECK(sst_outage_save(&carry, b) && sst_outage_load(&restored, b) == SST_HISTORY_OK);
    CHECK(restored.rose[1] == 0x81 && restored.armed && !strcmp(restored.session, "room"));
    CHECK(sst_outage_remove(b) && sst_outage_remove(b) && !sst_path_exists(b));          // absent is fine
    {   // no temporary left behind
        SstDir *d = sst_dir_open(slot); CHECK(d);
        for (const char *e; (e = sst_dir_read(d));) CHECK(!strstr(e, ".tmp."));
        sst_dir_close(d);
    }

    CHECK(sst_backup_saves_extra(slot, backups, 2, "unsaved-world.bin", "world", 5, out, sizeof out, why, sizeof why));
    CHECK(!strncmp(out, backups, strlen(backups)));
    join(c, sizeof c, out, "wiiking2.sav"); expect(c, "game save");
    join(c, sizeof c, out, "unsaved-world.bin"); expect(c, "world");
    join(c, sizeof c, out, "sst-scenes-v1.bin"); CHECK(sst_scene_history_load(&loaded, c) == SST_HISTORY_OK);
    for (int i = 0; i < 4; i++) CHECK(sst_backup_saves(slot, backups, 2, out, sizeof out, why, sizeof why));
    {   // retention reached the folder: baseline + 2 newest, and its record
        unsigned kept = 0;
        SstDir *d = sst_dir_open(backups); CHECK(d);
        for (const char *e; (e = sst_dir_read(d));) if (e[0] >= '0' && e[0] <= '9') kept++;
        sst_dir_close(d);
        CHECK(kept == 3 && count(backups, ".baseline") == 1);
    }

    join(a, sizeof a, root, "sst-netdiag.log");
    sst_netdiag_set_path(a);
    sst_netdiag_event("path_test %d", 1);
    CHECK(sst_netdiag_flush(1, true) && !sst_path_stat(a, &st) && st.size > 0);
    sst_netdiag_set_path(NULL);
#ifndef _WIN32
    CHECK(!setenv("SST_PATH_TEST_ENV", a, 1));
    CHECK(sst_path_getenv("SST_PATH_TEST_ENV", b, sizeof b) && !strcmp(a, b));
    CHECK(!sst_path_getenv("SST_PATH_TEST_ENV", b, strlen(a)));       // too small: refused, not cut
    CHECK(!setenv("SST_PATH_TEST_ENV", "", 1) && !sst_path_getenv("SST_PATH_TEST_ENV", b, sizeof b));
    CHECK(!unsetenv("SST_PATH_TEST_ENV") && !sst_path_getenv("SST_PATH_TEST_ENV", b, sizeof b));
#endif
}

static void wipe(const char *dir) {   // test scratch only
    SstDir *d = sst_dir_open(dir);
    if (!d) return;
    char names[64][256]; int n = 0;
    for (const char *e; n < 64 && (e = sst_dir_read(d));)
        if (strcmp(e, ".") && strcmp(e, "..")) snprintf(names[n++], sizeof names[0], "%s", e);
    sst_dir_close(d);
    for (int i = 0; i < n; i++) {
        char p[2048]; SstPathStat st;
        join(p, sizeof p, dir, names[i]);
        if (!sst_path_stat(p, &st) && st.directory) wipe(p); else sst_path_unlink(p);
    }
    sst_path_rmdir(dir);
}

int main(int argc, char **argv) {
    conversion();
    char base[512];
    const char *tmp = argc > 1 ? argv[1] : getenv("TMPDIR");
    CHECK((size_t)snprintf(base, sizeof base, "%s/sst-path-test-%ld", tmp && *tmp ? tmp : SCRATCH, (long)getpid()) < sizeof base);
    wipe(base);
    CHECK(!sst_path_mkdir(base));
    for (size_t i = 0; i < sizeof folders / sizeof *folders; i++) {
        char root[1024];
        join(root, sizeof root, base, folders[i]);
        CHECK(!sst_path_mkdir(root));
        files(root);
    }
    wipe(base);
    CHECK(!sst_path_exists(base));
    puts("path_test ok");
    return 0;
}
