// Outage carry keeper (docs/world-sync.md "Game restarted during an outage"): the bridge's use of
// save_0/sst-outage-v1.bin across game restarts. Real files in a private temporary folder.
#include "../src/sst_scene_history.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define HOUR 3600u
static char dir[256], path[300], inner[340];
static const unsigned scene_bit = 7;

static bool exists(void) { struct stat st; return stat(path, &st) == 0; }
static bool is_dir(void) { struct stat st; return stat(path, &st) == 0 && S_ISDIR(st.st_mode); }
static void clear(void) { remove(inner); remove(path); assert(!exists()); }
static void make_dir(bool nonempty) {
    clear(); assert(mkdir(path, 0700) == 0);
    if (nonempty) { FILE *f = fopen(inner, "wb"); assert(f); fputc(1, f); fclose(f); }
}

// One game process: the bridge's catch-up queue, world and session key.
typedef struct {
    SstOutageKeeper k;
    SstSceneCatchup c;
    SstWorld w;
    char session[SST_OUTAGE_SESSION];
} Game;
static void start(Game *g) {
    memset(g, 0, sizeof *g);
    sst_scene_catchup_reset(&g->c);
    sst_outage_keeper_init(&g->k, path);
}
// Joined "room/team" at wall time `online`, then the link dropped and an offline switch rose.
static void outage(Game *g, uint64_t online) {
    start(g);
    SstOutageEvent e = sst_outage_keeper_ready(&g->k, &g->c, g->session, sizeof g->session, 0, online, NULL);
    assert(e == SST_OUTAGE_MISSING);
    snprintf(g->session, sizeof g->session, "room/team");
    sst_scene_catchup_arm(&g->c);
    assert(sst_outage_keeper_online(&g->k, g->session, &g->w, 10, online, NULL) == 0);
    g->c.rose[scene_bit / 8] |= 1u << (scene_bit % 8);
    sst_outage_keeper_offline(&g->k, &g->c, &g->w, g->session, 20, online + 60);
    assert(exists());
}

// 1. A game closed during an outage must not keep queueing scene switches for that session
// forever: later solo launches stop being an outage after SST_OUTAGE_MAX_AGE_S.
static void expiry(void) {
    const uint64_t t0 = 1800000000u;
    Game g; unsigned queued;
    outage(&g, t0);
    // Restart within the window: restored, armed, session seeded.
    start(&g);
    assert(sst_outage_keeper_ready(&g.k, &g.c, g.session, sizeof g.session, 0, t0 + 2 * HOUR, &queued) == SST_OUTAGE_RESTORED);
    assert(queued == 1 && g.c.armed && !strcmp(g.session, "room/team"));
    // Solo play in that launch rewrites the file; the outage start must not move with it.
    unsigned more = 9; g.c.rose[more / 8] |= 1u << (more % 8);
    sst_outage_keeper_offline(&g.k, &g.c, &g.w, g.session, 100, t0 + 20 * HOUR);
    SstOutageCarry back;
    assert(sst_outage_load(&back, path) == SST_HISTORY_OK && back.since == t0);
    // Next launch, past the limit: dropped, never armed, no session seeded, file removed.
    start(&g);
    assert(sst_outage_keeper_ready(&g.k, &g.c, g.session, sizeof g.session, 0, t0 + SST_OUTAGE_MAX_AGE_S + 1, &queued) ==
           SST_OUTAGE_EXPIRED);
    assert(!queued && !g.c.armed && !sst_scene_catchup_pending(&g.c) && !g.session[0] && !exists());
    // Solo play afterwards writes nothing (not armed).
    sst_outage_keeper_offline(&g.k, &g.c, &g.w, g.session, 100, t0 + SST_OUTAGE_MAX_AGE_S + 99);
    assert(!exists());
    // A clock set far back (stamp in the future) cannot keep a carry alive either.
    outage(&g, t0);
    start(&g);
    assert(sst_outage_keeper_ready(&g.k, &g.c, g.session, sizeof g.session, 0, t0 - 2 * HOUR, &queued) == SST_OUTAGE_EXPIRED);
    assert(!g.c.armed && !exists());
    // A clock stepped back a little (time sync, VM drift) is inside the slack: the carry is kept.
    outage(&g, t0);
    start(&g);
    assert(sst_outage_keeper_ready(&g.k, &g.c, g.session, sizeof g.session, 0, t0 - 60, &queued) == SST_OUTAGE_RESTORED);
    assert(queued == 1 && g.c.armed && exists());
    SstOutageCarry edge = {.since = t0};
    assert(!sst_outage_expired(&edge, t0) && !sst_outage_expired(&edge, t0 - HOUR) && sst_outage_expired(&edge, t0 - HOUR - 1));
    assert(!sst_outage_expired(&edge, t0 + SST_OUTAGE_MAX_AGE_S) && sst_outage_expired(&edge, t0 + SST_OUTAGE_MAX_AGE_S + 1));
    edge.since = 0; assert(sst_outage_expired(&edge, t0));
    clear();
    fprintf(stderr, "  expiry: restored inside the window, dropped after it; solo rewrites keep the stamp\n");
}

// 2. A read error that is not "missing" (Windows sharing violation, EISDIR here) is retried, and the
// file is never removed or overwritten unless it was read.
static void read_retry(void) {
    const uint64_t t0 = 1800000000u;
    Game g, first; unsigned queued;
    outage(&first, t0);
    SstOutageCarry carried; assert(sst_outage_load(&carried, path) == SST_HISTORY_OK);
    // Transient: two failures, then the file reads.
    make_dir(false);
    start(&g);
    assert(sst_outage_keeper_ready(&g.k, &g.c, g.session, sizeof g.session, 1000, t0 + HOUR, &queued) == SST_OUTAGE_RETRY);
    sst_scene_catchup_arm(&g.c); g.c.rose[0] |= 1; // anything worth writing
    sst_outage_keeper_offline(&g.k, &g.c, &g.w, g.session, 1001, t0 + HOUR);
    assert(is_dir()); // not replaced
    sst_scene_catchup_reset(&g.c);
    sst_outage_keeper_offline(&g.k, &g.c, &g.w, g.session, 1002, t0 + HOUR);
    assert(is_dir()); // empty capture: not removed either
    assert(sst_outage_keeper_ready(&g.k, &g.c, g.session, sizeof g.session, 1003, t0 + HOUR, &queued) == SST_OUTAGE_NONE);
    assert(sst_outage_keeper_ready(&g.k, &g.c, g.session, sizeof g.session, 2000, t0 + HOUR, &queued) == SST_OUTAGE_RETRY);
    clear(); assert(sst_outage_save(&carried, path));
    assert(sst_outage_keeper_ready(&g.k, &g.c, g.session, sizeof g.session, 3000, t0 + HOUR, &queued) == SST_OUTAGE_RESTORED);
    assert(queued == 1 && g.c.armed && !strcmp(g.session, "room/team"));
    // Persistent: give up after a few attempts and leave the file alone for this run.
    make_dir(false);
    start(&g);
    SstOutageEvent e = SST_OUTAGE_NONE; uint64_t now = 0;
    for (unsigned i = 0; i < 20 && e != SST_OUTAGE_GAVE_UP; i++, now += 1000) {
        e = sst_outage_keeper_ready(&g.k, &g.c, g.session, sizeof g.session, now, t0 + HOUR, &queued);
        assert(e == SST_OUTAGE_RETRY || e == SST_OUTAGE_GAVE_UP);
    }
    assert(e == SST_OUTAGE_GAVE_UP && g.k.load_failures >= 3);
    assert(sst_outage_keeper_ready(&g.k, &g.c, g.session, sizeof g.session, now + 9000, t0 + HOUR, &queued) == SST_OUTAGE_NONE);
    sst_scene_catchup_arm(&g.c); g.c.rose[0] |= 1;
    sst_outage_keeper_offline(&g.k, &g.c, &g.w, g.session, now + 9000, t0 + HOUR);
    snprintf(g.session, sizeof g.session, "room/team");
    sst_outage_keeper_online(&g.k, g.session, &g.w, now + 9001, t0 + HOUR, NULL);
    assert(is_dir());
    // A read that succeeds only after the first online pass compares sessions itself: another
    // team's carry is neither restored nor handed over, then removed.
    clear(); assert(sst_outage_save(&carried, path));
    make_dir(false);
    start(&g);
    assert(sst_outage_keeper_ready(&g.k, &g.c, g.session, sizeof g.session, 0, t0 + HOUR, &queued) == SST_OUTAGE_RETRY);
    snprintf(g.session, sizeof g.session, "other/team");
    assert(sst_outage_keeper_online(&g.k, g.session, &g.w, 10, t0 + HOUR, NULL) == 0 && is_dir());
    clear(); assert(sst_outage_save(&carried, path));
    assert(sst_outage_keeper_ready(&g.k, &g.c, g.session, sizeof g.session, 2000, t0 + HOUR, &queued) ==
           SST_OUTAGE_OTHER_SESSION);
    assert(!queued && !g.c.armed && !strcmp(g.session, "other/team"));
    bool dropped = false;
    assert(sst_outage_keeper_online(&g.k, g.session, &g.w, 2010, t0 + HOUR, &dropped) == 0 && !exists());
    clear();
    fprintf(stderr, "  read errors: retried, never removed or overwritten unread; late read checks the session\n");
}

// 3. Removing the file online fails (still open elsewhere): retried with a growing, capped backoff,
// not every tick. The same backoff applies to offline writes.
static void remove_backoff(void) {
    const uint64_t t0 = 1800000000u;
    Game g; unsigned queued;
    outage(&g, t0);
    start(&g);
    assert(sst_outage_keeper_ready(&g.k, &g.c, g.session, sizeof g.session, 0, t0 + HOUR, &queued) == SST_OUTAGE_RESTORED);
    make_dir(true); // remove() fails: not empty
    uint64_t now = 100, attempts = 0, last_backoff = 0;
    for (; now < 400000; now += 16) {
        uint64_t before = g.k.backoff_ms;
        sst_outage_keeper_online(&g.k, g.session, &g.w, now, t0 + HOUR, NULL);
        if (g.k.backoff_ms != before) { attempts++; assert(g.k.retry_at == now + g.k.backoff_ms); }
        assert(g.k.backoff_ms >= last_backoff && g.k.backoff_ms <= 60000);
        last_backoff = g.k.backoff_ms;
    }
    assert(is_dir() && attempts >= 3 && attempts < 20 && last_backoff == 60000);
    clear();
    sst_outage_keeper_online(&g.k, g.session, &g.w, g.k.retry_at, t0 + HOUR, NULL);
    assert(g.k.clean && !g.k.backoff_ms && !g.k.retry_at);
    // Offline write failures back off the same way.
    make_dir(true);
    g.k.clean = false; memset(&g.k.written, 0, sizeof g.k.written);
    sst_scene_catchup_arm(&g.c); g.c.rose[0] |= 1;
    sst_outage_keeper_offline(&g.k, &g.c, &g.w, g.session, now, t0 + HOUR);
    assert(g.k.backoff_ms == 1000 && g.k.retry_at == now + 1000);
    sst_outage_keeper_offline(&g.k, &g.c, &g.w, g.session, now + 1000, t0 + HOUR);
    assert(g.k.backoff_ms == 2000);
    clear();
    sst_outage_keeper_offline(&g.k, &g.c, &g.w, g.session, now + 3000, t0 + HOUR);
    assert(exists() && !g.k.backoff_ms);
    clear();
    fprintf(stderr, "  remove/write failures: capped backoff, reset on success\n");
}

int main(void) {
    snprintf(dir, sizeof dir, "/tmp/sst-outage-keeper-%ld", (long)getpid());
    assert(mkdir(dir, 0700) == 0);
    snprintf(path, sizeof path, "%s/sst-outage-v1.bin", dir);
    snprintf(inner, sizeof inner, "%s/held", path);
    expiry();
    read_retry();
    remove_backoff();
    clear(); rmdir(dir);
    puts("outage keeper PASS: carry expires, read errors retried without touching the file, removal backs off");
    return 0;
}
