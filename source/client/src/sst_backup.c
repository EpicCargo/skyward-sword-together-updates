// See sst_backup.h.
#include "sst_backup.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <process.h>
#define sst_mkdir(path, mode) _mkdir(path)
#define sst_sync(fd) _commit(fd)
#define sst_pid() ((unsigned long)_getpid())
#else
#define sst_mkdir(path, mode) mkdir(path, mode)
#define sst_sync(fd) fsync(fd)
#define sst_pid() ((unsigned long)getpid())
#endif

#define PATH_CAP 2048
#define STAGING_PREFIX ".partial-"

static bool fail(char *why, size_t why_size, const char *fmt, ...) {
    if (why && why_size) {
        va_list ap; va_start(ap, fmt); vsnprintf(why, why_size, fmt, ap); va_end(ap);
    }
    return false;
}

// Truncated paths would silently copy to (or delete) the wrong place: refuse them instead.
static bool join(char *out, size_t cap, const char *dir, const char *name) {
    int n = snprintf(out, cap, "%s/%s", dir, name);
    if (n < 0 || (size_t)n >= cap) { errno = ENAMETOOLONG; return false; }
    return true;
}

// Flushes a finished folder entry to disk. Windows has no directory handle sync through the CRT;
// its rename is metadata-journaled by NTFS, and the copied file data is already committed.
static void sync_dir(const char *dir) {
#ifndef _WIN32
    int fd = open(dir, O_RDONLY);
    if (fd >= 0) { fsync(fd); close(fd); }
#else
    (void)dir;
#endif
}

// Writes data to a new file and commits it to disk. Fails on short writes (disk full) and on a
// failed flush/close, which is where buffered ENOSPC errors surface.
static bool write_file(const char *dst, const void *data, size_t size) {
    FILE *out = fopen(dst, "wb");
    if (!out) return false;
    bool ok = !size || fwrite(data, 1, size, out) == size;
    ok = ok && !fflush(out) && !sst_sync(fileno(out));
    if (fclose(out) != 0) ok = false;
    return ok;
}

typedef enum { COPY_OK, COPY_FAILED, COPY_CHANGED } CopyResult;

static CopyResult copy_file(const char *src, const char *dst, const struct stat *before) {
    FILE *in = fopen(src, "rb");
    if (!in) return COPY_FAILED;
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); return COPY_FAILED; }
    static char buf[1 << 16]; // guest-thread only; keeps 64 KiB off the game's stack
    size_t n;
    unsigned long long copied = 0;
    bool ok = true;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) { ok = false; break; }
        copied += n;
    }
    if (ferror(in)) ok = false;
    fclose(in);
    ok = ok && !fflush(out) && !sst_sync(fileno(out));
    if (fclose(out) != 0) ok = false;
    if (!ok) return COPY_FAILED;
    // A save written by the game during the copy would give a torn backup.
    struct stat after;
    if (stat(src, &after) || after.st_size != before->st_size || after.st_mtime != before->st_mtime ||
        copied != (unsigned long long)before->st_size) return COPY_CHANGED;
    return COPY_OK;
}

static int mkdirs(const char *path) {
    char tmp[PATH_CAP];
    int len = snprintf(tmp, sizeof tmp, "%s", path);
    if (len < 0 || (size_t)len >= sizeof tmp) { errno = ENAMETOOLONG; return -1; }
    for (char *p = tmp + 1; *p; p++) {
        bool separator = *p == '/';
#ifdef _WIN32
        separator = separator || *p == '\\';
        if (p == tmp + 2 && tmp[1] == ':') continue; // existing drive root
#endif
        if (separator) {
            char saved = *p; *p = 0;
            if (sst_mkdir(tmp, 0755) && errno != EEXIST) return -1;
            *p = saved;
        }
    }
    return sst_mkdir(tmp, 0755) && errno != EEXIST ? -1 : 0;
}

static void remove_tree(const char *dir) {  // backups are flat: files only
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    char p[PATH_CAP];
    while ((e = readdir(d)))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && join(p, sizeof p, dir, e->d_name)) unlink(p);
    closedir(d);
    rmdir(dir);
}

static bool digits(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) if (s[i] < '0' || s[i] > '9') return false;
    return true;
}
// YYYYmmdd-HHMMSS or YYYYmmdd-HHMMSS-NN (same-second backups). Anything else is not ours to prune.
static bool backup_name(const char *s) {
    size_t n = strlen(s);
    if (n != 15 && n != 18) return false;
    if (!digits(s, 8) || s[8] != '-' || !digits(s + 9, 6)) return false;
    return n == 15 || (s[15] == '-' && digits(s + 16, 2));
}

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

// Stale staging folders are interrupted backups (crash, power loss, full disk). Never complete.
// Another game instance sharing this backup root (host and guest on one PC) may be mid-copy:
// only our own leftovers, or ones untouched for 10 minutes, are interrupted backups.
static bool stale_staging(const char *root, const char *name) {
    char own[32], p[PATH_CAP];
    snprintf(own, sizeof own, "-%lu", sst_pid());
    size_t n = strlen(name), o = strlen(own);
    if (n > o && !strcmp(name + n - o, own)) return true;
    struct stat st;
    if (!join(p, sizeof p, root, name) || stat(p, &st)) return false;
    return time(NULL) - st.st_mtime > 600;
}

static void remove_staging(const char *root) {
    DIR *d = opendir(root);
    if (!d) return;
    struct dirent *e;
    char p[PATH_CAP];
    char *names[64]; int n = 0;
    while ((e = readdir(d)) && n < 64)
        if (!strncmp(e->d_name, STAGING_PREFIX, strlen(STAGING_PREFIX)) && stale_staging(root, e->d_name)) names[n++] = strdup(e->d_name);
    closedir(d);
    for (int i = 0; i < n; i++) {
        if (names[i] && join(p, sizeof p, root, names[i])) remove_tree(p);
        free(names[i]);
    }
}

static void prune(const char *root, int keep, const char *created) {
    DIR *d = opendir(root);
    if (!d) return;
    char **names = NULL;
    size_t n = 0, cap = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!backup_name(e->d_name)) continue;
        if (n == cap) {
            size_t grown = cap ? cap * 2 : 64;
            char **more = realloc(names, grown * sizeof *names);
            if (!more) break;
            names = more; cap = grown;
        }
        if (!(names[n] = strdup(e->d_name))) break;
        n++;
    }
    closedir(d);
    if (n) qsort(names, n, sizeof *names, cmp_str);
    // The baseline is recorded by name in <root>/.baseline the first time it is chosen: the oldest
    // backup other than the one just made (a clock moved backwards can make the new backup sort
    // first). Without the record, a backup named by a wrong clock would sort first and take the
    // baseline's place on the next call, and the real pre-co-op copy would be pruned. A missing,
    // damaged or stale record (its backup is gone) is chosen again. The baseline and the new backup
    // are never removed.
    size_t baseline = n && !strcmp(names[0], created) && n > 1 ? 1 : 0;
    size_t newest_kept = 0;
    char p[PATH_CAP];
    if (n && join(p, sizeof p, root, ".baseline")) {
        char mark[24] = "";
        bool found = false;
        FILE *f = fopen(p, "rb");
        if (f) {
            size_t got = fread(mark, 1, sizeof mark - 1, f);
            fclose(f);
            mark[got] = 0; mark[strcspn(mark, "\r\n")] = 0;
            for (size_t i = 0; backup_name(mark) && i < n && !found; i++)
                if (!strcmp(names[i], mark)) { baseline = i; found = true; }
        }
        if (!found && (f = fopen(p, "wb"))) {
            fprintf(f, "%s\n", names[baseline]);
            fclose(f);
        }
    }
    for (size_t i = n; i-- > 0;) {
        if (i == baseline) continue;
        if (!strcmp(names[i], created) || newest_kept < (size_t)keep) { newest_kept++; continue; }
        if (join(p, sizeof p, root, names[i])) remove_tree(p);
    }
    for (size_t i = 0; i < n; i++) free(names[i]);
    free(names);
}

bool sst_backup_saves_extra(const char *save_dir, const char *backup_root, int keep,
                            const char *extra_name, const void *extra, size_t extra_size,
                            char *out, size_t out_size, char *why, size_t why_size) {
    if (!save_dir || !backup_root || !*backup_root) return fail(why, why_size, "no backup folder");
    if (extra_name && (!*extra_name || strpbrk(extra_name, "/\\:") || !strcmp(extra_name, ".") ||
                       !strcmp(extra_name, "..") || (extra_size && !extra)))
        return fail(why, why_size, "invalid extra backup file");
    DIR *d = opendir(save_dir);
    if (!d) return fail(why, why_size, "open %s: %s", save_dir, strerror(errno));
    if (mkdirs(backup_root)) {
        int err = errno; closedir(d);
        return fail(why, why_size, "create %s: %s", backup_root, strerror(err));
    }
    remove_staging(backup_root);

    // Unique final name without blocking the game thread for a fresh second.
    char stamp[32], name[40], dest[PATH_CAP];
    time_t t = time(NULL);
    struct tm *tm = localtime(&t);
    int now_dst = tm ? tm->tm_isdst : -1; // copy: later localtime/mktime calls may reuse the static buffer
    if (!tm || !strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", tm)) {
        closedir(d); return fail(why, why_size, "no local time for the backup name");
    }
    // A clock stepped back a little (time sync, WSL/VM drift) must not name the new backup older than
    // ones already made, or retention would prune the real baseline: reuse the newest stamp instead.
    {
        char newest[24] = "";
        DIR *r = opendir(backup_root);
        struct dirent *re;
        while (r && (re = readdir(r)))
            if (backup_name(re->d_name) && strncmp(re->d_name, newest, 15) > 0) snprintf(newest, sizeof newest, "%.15s", re->d_name);
        if (r) closedir(r);
        struct tm nt = {0};
        if (*newest && strcmp(newest, stamp) > 0 &&
            sscanf(newest, "%4d%2d%2d-%2d%2d%2d", &nt.tm_year, &nt.tm_mon, &nt.tm_mday, &nt.tm_hour, &nt.tm_min, &nt.tm_sec) == 6) {
            nt.tm_year -= 1900; nt.tm_mon -= 1; nt.tm_isdst = -1;
            time_t ahead = mktime(&nt);
            // A daylight-saving fall-back repeats an hour of local names: allow it when DST flipped.
            bool fall_back = nt.tm_isdst > 0 && now_dst == 0;
            double window = fall_back ? 3600 + 600 : 600;
            if (ahead != (time_t)-1 && ahead - t > 0 && (double)(ahead - t) <= window) snprintf(stamp, sizeof stamp, "%s", newest);
        }
    }
    // Take the suffix after the highest one already used this second, never a freed lower one:
    // a pruned "-00" reused later would sort older than the surviving "-02" and break retention.
    int next = 0;
    for (int i = 0; i < 100; i++) {
        if (i) snprintf(name, sizeof name, "%.15s-%02d", stamp, i % 100);
        else snprintf(name, sizeof name, "%.15s", stamp);
        if (!join(dest, sizeof dest, backup_root, name)) {
            closedir(d); return fail(why, why_size, "backup path too long: %s", backup_root);
        }
        if (!access(dest, F_OK)) next = i + 1;
    }
    if (next >= 100) { closedir(d); return fail(why, why_size, "too many backups this second in %s", backup_root); }
    if (next) snprintf(name, sizeof name, "%.15s-%02d", stamp, next % 100);
    else snprintf(name, sizeof name, "%.15s", stamp);
    join(dest, sizeof dest, backup_root, name);

    char staging_name[96], staging[PATH_CAP];
    snprintf(staging_name, sizeof staging_name, STAGING_PREFIX "%s-%lu", name, sst_pid());
    if (!join(staging, sizeof staging, backup_root, staging_name) || sst_mkdir(staging, 0755)) {
        int err = errno; closedir(d);
        return fail(why, why_size, "create %s: %s", staging, strerror(err));
    }

    struct dirent *e;
    bool ok = true;
    size_t copied = 0;
    while (ok && (e = readdir(d))) {
        char src[PATH_CAP], dst[PATH_CAP];
        if (!join(src, sizeof src, save_dir, e->d_name)) {
            ok = fail(why, why_size, "save path too long: %s/%s", save_dir, e->d_name); break;
        }
        struct stat st;
        if (stat(src, &st) || !S_ISREG(st.st_mode)) continue;
        if (extra_name && !strcmp(e->d_name, extra_name)) {
            ok = fail(why, why_size, "save folder already holds %s", extra_name); break;
        }
        if (!join(dst, sizeof dst, staging, e->d_name)) {
            ok = fail(why, why_size, "backup path too long for %s", e->d_name); break;
        }
        CopyResult r = copy_file(src, dst, &st);
        if (r == COPY_CHANGED) ok = fail(why, why_size, "%s changed during backup; retrying", src);
        else if (r != COPY_OK) ok = fail(why, why_size, "copy %s failed: %s", src, strerror(errno));
        else if (strncmp(e->d_name, "sst-", 4)) copied++; // SST's own sidecars (scene journal) are not saves
    }
    closedir(d);
    // No game save yet (a new player before the first save): there is nothing to protect, so succeed
    // without making a backup. An empty one would count toward retention and prune real ones, so no
    // folder is created and nothing is pruned; out is "" and why says so. SST's own sst-* sidecars do
    // not count as saves.
    if (ok && !copied) {
        remove_tree(staging);
        if (out && out_size) out[0] = 0;
        fail(why, why_size, "nothing to back up yet: no save files in %s", save_dir);
        return true;
    }
    if (ok && extra_name) {
        char dst[PATH_CAP];
        if (!join(dst, sizeof dst, staging, extra_name) || !write_file(dst, extra, extra_size))
            ok = fail(why, why_size, "write %s failed: %s", extra_name, strerror(errno));
    }
    if (ok) {
        sync_dir(staging);
        if (rename(staging, dest)) ok = fail(why, why_size, "finish %s: %s", dest, strerror(errno));
    }
    if (!ok) { remove_tree(staging); return false; }
    sync_dir(backup_root);
    if (out && out_size) snprintf(out, out_size, "%s", dest);
    if (keep > 0) prune(backup_root, keep, name);
    return true;
}

bool sst_backup_saves(const char *save_dir, const char *backup_root, int keep, char *out, size_t out_size,
                      char *why, size_t why_size) {
    return sst_backup_saves_extra(save_dir, backup_root, keep, NULL, NULL, 0, out, out_size, why, why_size);
}
