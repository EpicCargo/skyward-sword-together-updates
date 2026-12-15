// See sst_netdiag.h. Fixed-size storage; file output only from sst_netdiag_flush, never under lk.
#include "sst_netdiag.h"
#include "sst_path.h"
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static pthread_mutex_t lk = PTHREAD_MUTEX_INITIALIZER;      // ring, snapshot, counters, path
static pthread_mutex_t flush_lk = PTHREAD_MUTEX_INITIALIZER; // one writer at a time (held during I/O)
static char ring[SST_NETDIAG_LINES][SST_NETDIAG_LINE];
static uint32_t head, tail;                    // next line to record / to write
static SstNetDiagSnap prev;
static unsigned rtt_n, rtt_min, rtt_max;
static uint64_t rtt_sum, rtt_window_at;
static uint64_t last_flush_at;
static unsigned unreported;                    // dropped lines not yet mentioned in the file
static SstNetDiagStats stats;
static bool path_set;
static char path_override[1024];

static const char *status_name(unsigned s) {
    static const char *const n[] = {"offline", "connecting", "online", "failed"};
    return s < sizeof n / sizeof *n ? n[s] : "?";
}
static const char *phase_name(unsigned p) {
    static const char *const n[] = {"idle", "resolving address", "TCP connect", "protocol handshake", "online",
                                    "waiting to retry"};
    return p < sizeof n / sizeof *n ? n[p] : "?";
}
const char *sst_netdiag_failure_name(unsigned f) {
    static const char *const n[] = {"none", "invalid address", "name resolution", "connect timed out",
                                    "connect refused", "network unreachable", "connect error", "handshake timed out",
                                    "rejected by host", "connection closed", "host silent", "socket error"};
    return f < sizeof n / sizeof *n ? n[f] : "?";
}
static const char *udp_name(unsigned u) {
    static const char *const n[] = {"off", "waiting for offer", "not offered", "probing", "active", "blocked", "lost"};
    return u < sizeof n / sizeof *n ? n[u] : "?";
}
static const char *reject_name(unsigned r) {
    static const char *const n[] = {"", " (session full)", " (protocol mismatch)", " (other reason)"};
    return r < sizeof n / sizeof *n ? n[r] : "";
}

static void stamp(char *out, size_t cap) {
    time_t t = time(NULL);
    struct tm tm;
#ifdef _WIN32
    struct tm *g = gmtime(&t); // per-thread storage in the Windows CRT
    if (g) tm = *g; else memset(&tm, 0, sizeof tm);
#else
    if (!gmtime_r(&t, &tm)) memset(&tm, 0, sizeof tm);
#endif
    if (!strftime(out, cap, "%Y-%m-%d %H:%M:%SZ", &tm) && cap) out[0] = 0;
}

// Caller holds lk.
static void record_locked(const char *text) {
    if (head - tail >= SST_NETDIAG_LINES) { tail++; stats.dropped_ring++; unreported++; }
    char *line = ring[head++ % SST_NETDIAG_LINES];
    char when[32]; stamp(when, sizeof when);
    int n = snprintf(line, SST_NETDIAG_LINE, "%s %s", when, text);
    size_t len = n < 0 ? 0 : (size_t)n < SST_NETDIAG_LINE ? (size_t)n : SST_NETDIAG_LINE - 1;
    for (size_t i = 0; i < len; i++) if ((unsigned char)line[i] < 32) line[i] = ' ';
    stats.recorded++;
}
static void recordf_locked(const char *fmt, ...)
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;
static void recordf_locked(const char *fmt, ...) {
    char text[SST_NETDIAG_LINE];
    va_list ap; va_start(ap, fmt); vsnprintf(text, sizeof text, fmt, ap); va_end(ap);
    record_locked(text);
}

void sst_netdiag_event(const char *fmt, ...) {
    if (!fmt) return;
    char text[SST_NETDIAG_LINE];
    va_list ap; va_start(ap, fmt); vsnprintf(text, sizeof text, fmt, ap); va_end(ap);
    pthread_mutex_lock(&lk); record_locked(text); pthread_mutex_unlock(&lk);
}

void sst_netdiag_session(void) {
    pthread_mutex_lock(&lk);
    unsigned serial = prev.failure_serial;
    memset(&prev, 0, sizeof prev); prev.failure_serial = serial; // baseline: offline, idle, no players
    rtt_n = rtt_min = rtt_max = 0; rtt_sum = rtt_window_at = 0;
    pthread_mutex_unlock(&lk);
}

void sst_netdiag_rtt(unsigned ms) {
    pthread_mutex_lock(&lk);
    if (!rtt_n || ms < rtt_min) rtt_min = ms;
    if (ms > rtt_max) rtt_max = ms;
    rtt_sum += ms; rtt_n++;
    pthread_mutex_unlock(&lk);
}

void sst_netdiag_note(const SstNetDiagSnap *s, uint64_t now) {
    if (!s) return;
    pthread_mutex_lock(&lk);
    if (s->status != prev.status) recordf_locked("status: %s", status_name(s->status));
    if (s->phase != prev.phase) {
        if (s->phase == 2) recordf_locked("phase: TCP connect (attempt %u)", s->attempts);
        else if (s->phase == 5) recordf_locked("phase: waiting to retry (reconnect in %u s)", s->retry_in_s);
        else recordf_locked("phase: %s", phase_name(s->phase));
    }
    if (s->failure_serial != prev.failure_serial && s->failure)
        recordf_locked("failure: %s%s%s", sst_netdiag_failure_name(s->failure),
                       s->failure == 8 ? reject_name(s->reject) : "",
                       s->failure == 8 && s->reject == SST_NETDIAG_REJECT_FULL && s->auto_reconnect ? ", retrying" : "");
    if (s->udp_state != prev.udp_state) recordf_locked("udp: %s", udp_name(s->udp_state));
    if (s->roster != prev.roster) recordf_locked("roster: %d remote player%s", s->roster, s->roster == 1 ? "" : "s");
    if (s->status == 2) {
        if (!rtt_window_at) { rtt_window_at = now; rtt_n = rtt_min = rtt_max = 0; rtt_sum = 0; }
        else if (now - rtt_window_at >= SST_NETDIAG_RTT_PERIOD_MS) {
            if (rtt_n)
                recordf_locked("rtt last %u s: %u samples, min %u avg %u max %u ms",
                               (unsigned)((now - rtt_window_at) / 1000), rtt_n, rtt_min,
                               (unsigned)(rtt_sum / rtt_n), rtt_max);
            else recordf_locked("rtt last %u s: no replies", (unsigned)((now - rtt_window_at) / 1000));
            rtt_window_at = now; rtt_n = rtt_min = rtt_max = 0; rtt_sum = 0;
        }
    } else { rtt_window_at = 0; rtt_n = rtt_min = rtt_max = 0; rtt_sum = 0; }
    prev = *s;
    pthread_mutex_unlock(&lk);
}

void sst_netdiag_set_path(const char *path) {
    pthread_mutex_lock(&lk);
    path_set = path != NULL;
    snprintf(path_override, sizeof path_override, "%s", path ? path : "");
    pthread_mutex_unlock(&lk);
}

// Caller holds lk. Empty out = disabled.
static void resolve_path(char *out, size_t cap) {
    if (path_set) { snprintf(out, cap, "%s", path_override); return; }
    char env[1024]; // read as UTF-8: a Windows log folder may be outside the system code page
    if (!sst_path_getenv("SST_NETDIAG_LOG", env, sizeof env)) env[0] = 0;
    if (!strcmp(env, "off") || !strcmp(env, "0")) { out[0] = 0; return; }
    snprintf(out, cap, "%s", *env ? env : SST_NETDIAG_FILE);
}

// Appends bytes, rotating to <path>.1 first when the file would pass SST_NETDIAG_ROTATE_BYTES.
// Open, append, close per batch: Windows cannot rename an open file.
static bool append_file(const char *path, const char *bytes, size_t n, bool *rotated) {
    FILE *f = sst_path_fopen(path, "ab");
    if (!f) return false;
    long size = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    if (size > 0 && (unsigned long)size + n > SST_NETDIAG_ROTATE_BYTES) {
        fclose(f);
        char old[1100];
        snprintf(old, sizeof old, "%s.1", path);
        sst_path_remove(old); // Windows rename never replaces
        f = sst_path_fopen(path, sst_path_rename(path, old) == 0 ? "ab" : "wb"); // a stuck rename still bounds the size
        if (!f) return false;
        *rotated = true;
    }
    bool ok = fwrite(bytes, 1, n, f) == n;
    if (fclose(f)) ok = false;
    return ok;
}

bool sst_netdiag_flush(uint64_t now, bool force) {
    static char out[SST_NETDIAG_LINES * (SST_NETDIAG_LINE + 1) + 160]; // guarded by flush_lk
    char path[1024];
    pthread_mutex_lock(&flush_lk);
    pthread_mutex_lock(&lk);
    uint32_t pending = head - tail;
    if (!pending || (!force && pending < SST_NETDIAG_LINES / 2 && now - last_flush_at < SST_NETDIAG_FLUSH_MS)) {
        pthread_mutex_unlock(&lk); pthread_mutex_unlock(&flush_lk); return true;
    }
    last_flush_at = now;
    resolve_path(path, sizeof path);
    size_t len = 0;
    unsigned note = unreported;
    if (note) {
        char when[32]; stamp(when, sizeof when);
        len += (size_t)snprintf(out, 160, "%s %u earlier line%s dropped\n", when, note, note == 1 ? "" : "s");
    }
    for (; tail != head; tail++) {
        const char *line = ring[tail % SST_NETDIAG_LINES];
        size_t l = strnlen(line, SST_NETDIAG_LINE - 1);
        memcpy(out + len, line, l); len += l; out[len++] = '\n';
    }
    pthread_mutex_unlock(&lk);

    bool rotated = false;
    bool ok = !path[0] || append_file(path, out, len, &rotated);

    pthread_mutex_lock(&lk);
    if (!path[0]) {} // disabled: discarded on purpose, not a failure
    else if (ok) { stats.written += pending; unreported -= note; if (rotated) stats.rotations++; }
    else { stats.dropped_write += pending; unreported += pending; }
    pthread_mutex_unlock(&lk);
    pthread_mutex_unlock(&flush_lk);
    return ok;
}

void sst_netdiag_reset(void) {
    pthread_mutex_lock(&flush_lk);
    pthread_mutex_lock(&lk);
    head = tail = 0; memset(&prev, 0, sizeof prev);
    rtt_n = rtt_min = rtt_max = 0; rtt_sum = rtt_window_at = 0;
    last_flush_at = 0; unreported = 0; memset(&stats, 0, sizeof stats);
    path_set = false; path_override[0] = 0;
    pthread_mutex_unlock(&lk);
    pthread_mutex_unlock(&flush_lk);
}

SstNetDiagStats sst_netdiag_stats(void) {
    pthread_mutex_lock(&lk); SstNetDiagStats s = stats; pthread_mutex_unlock(&lk); return s;
}
