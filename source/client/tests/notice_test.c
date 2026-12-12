// CPU tests for the on-screen co-op notice state machine (src/sst_notice.c). Standalone: no
// sockets, no network thread; samples are built by hand the way the engine's render thread
// builds them from sst_net_diag()/sst_net_generation()/sst_net_players().
#include "../src/sst_notice.h"
#include "../src/sst_udp.h"

#include <stdio.h>
#include <string.h>

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RUN(fn) do { int before = failures; fn(); fprintf(stderr, "[ %s ] %s\n", failures == before ? " OK " : "FAIL", #fn); } while (0)

static SstNoticeSample online(uint32_t gen, int unused) { (void)unused; SstNoticeSample s = {0}; s.status = SST_ONLINE; s.generation = gen; s.roster_valid = true; s.in_game = s.drawable = true; return s; }
static void add_peer(SstNoticeSample *s, uint16_t id, const char *name) {
    s->peers[s->peer_count].id = id;
    snprintf(s->peers[s->peer_count].name, SST_STR, "%s", name);
    s->peer_count++;
}
static SstNoticeSample offline(SstStatus st, uint32_t gen, const char *why) {
    SstNoticeSample s = {0}; s.status = st; s.generation = gen; s.roster_valid = true; s.in_game = s.drawable = true;
    snprintf(s.why, sizeof s.why, "%s", why); return s;
}
static int visible(const SstNoticeState *st, uint64_t now, SstNotice *out) { return sst_notice_visible(st, now, out, SST_NOTICE_MAX); }
static bool has(const SstNoticeState *st, uint64_t now, SstNoticeKind kind, const char *text) {
    SstNotice v[SST_NOTICE_MAX]; int n = visible(st, now, v);
    for (int i = 0; i < n; i++) if (v[i].kind == kind && (!text || strstr(v[i].text, text))) return true;
    return false;
}

// Already connected at startup with a teammate present: nothing is news.
static void test_startup_is_silent(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); add_peer(&s, 2, "Zelda");
    sst_notice_observe(&st, &s, 1000);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 1000, v) == 0);
    CHECK(!sst_notice_pending(&st));
}

// First connect from offline: the WELCOME roster is a baseline, not a flood of "joined".
static void test_welcome_roster_is_baseline(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = offline(SST_OFFLINE, 0, ""); sst_notice_observe(&st, &s, 0);
    s = offline(SST_CONNECTING, 0, ""); sst_notice_observe(&st, &s, 100);
    s = online(1, 0); add_peer(&s, 2, "Zelda"); add_peer(&s, 3, "Groose");
    sst_notice_observe(&st, &s, 200);
    sst_notice_observe(&st, &s, 300);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 300, v) == 0); // and no "restored": nothing was lost
}

// Joining a built-in host as the 4th player: WELCOME carries no list, then one JOIN per present
// player follows. A sample between them must not announce the three as new arrivals; a real
// fourth arrival after the settle window still is.
static void test_host_join_replay_is_baseline(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = offline(SST_CONNECTING, 0, ""); sst_notice_observe(&st, &s, 0);
    s = online(1, 0); sst_notice_observe(&st, &s, 100);                  // WELCOME: nobody yet
    add_peer(&s, 1, "Host"); sst_notice_observe(&st, &s, 105);           // JOIN replay trickles in
    add_peer(&s, 2, "Zelda"); add_peer(&s, 3, "Groose"); sst_notice_observe(&st, &s, 120);
    CHECK(!has(&st, 120, SST_NOTICE_PEER_JOINED, NULL));
    sst_notice_observe(&st, &s, 100 + SST_NOTICE_ROSTER_SETTLE_MS + 500);
    CHECK(!has(&st, 100 + SST_NOTICE_ROSTER_SETTLE_MS + 500, SST_NOTICE_PEER_JOINED, NULL));
    add_peer(&s, 5, "Fi"); sst_notice_observe(&st, &s, 3000);
    CHECK(has(&st, 3000, SST_NOTICE_PEER_JOINED, "Fi joined"));
    // a leave in the settle window still settles normally
    SstNoticeSample three = online(1, 0); add_peer(&three, 1, "Host"); add_peer(&three, 3, "Groose"); add_peer(&three, 5, "Fi");
    sst_notice_observe(&st, &three, 3100);
    sst_notice_observe(&st, &three, 3100 + SST_NOTICE_LEAVE_SETTLE_MS);
    CHECK(has(&st, 3100 + SST_NOTICE_LEAVE_SETTLE_MS, SST_NOTICE_PEER_LEFT, "Zelda left"));
}

static void test_join_and_leave(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); sst_notice_observe(&st, &s, 0);
    add_peer(&s, 2, "Zelda"); sst_notice_observe(&st, &s, 100);
    CHECK(has(&st, 100, SST_NOTICE_PEER_JOINED, "Zelda joined"));
    SstNoticeSample gone = online(1, 0);
    sst_notice_observe(&st, &gone, 5000);
    CHECK(!has(&st, 5000, SST_NOTICE_PEER_LEFT, NULL)); // settling: could be a teardown
    CHECK(sst_notice_pending(&st));
    sst_notice_observe(&st, &gone, 5000 + SST_NOTICE_LEAVE_SETTLE_MS);
    CHECK(has(&st, 5000 + SST_NOTICE_LEAVE_SETTLE_MS, SST_NOTICE_PEER_LEFT, "Zelda left"));
    // empty name falls back
    SstNoticeSample anon = online(1, 0); add_peer(&anon, 9, "");
    sst_notice_observe(&st, &anon, 6000);
    CHECK(has(&st, 6000, SST_NOTICE_PEER_JOINED, "A player joined"));
}

// Times out ~4 s after it first becomes drawable, fading over the last 500 ms.
static void test_timeout_and_fade(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); sst_notice_observe(&st, &s, 0);
    add_peer(&s, 2, "Zelda"); sst_notice_observe(&st, &s, 1000);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 1000, v) == 1 && sst_notice_alpha(&v[0], 1000) == 1.0f);
    CHECK(visible(&st, 1000 + SST_NOTICE_SHOW_MS - 250, v) == 1);
    float a = sst_notice_alpha(&v[0], 1000 + SST_NOTICE_SHOW_MS - 250);
    CHECK(a > 0.4f && a < 0.6f);
    CHECK(visible(&st, 1000 + SST_NOTICE_SHOW_MS, v) == 0);
    sst_notice_observe(&st, &s, 1000 + SST_NOTICE_SHOW_MS);
    CHECK(!sst_notice_pending(&st));
}

// Link teardown clears the roster while status is still ONLINE: never "left" for everyone.
static void test_teardown_is_not_a_leave(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); add_peer(&s, 2, "Zelda"); add_peer(&s, 3, "Groose");
    sst_notice_observe(&st, &s, 0);
    SstNoticeSample torn = online(1, 0); // players cleared, status not updated yet
    sst_notice_observe(&st, &torn, 100);
    torn.failure = SST_FAIL_CLOSED; snprintf(torn.why, sizeof torn.why, "relay closed the connection");
    sst_notice_observe(&st, &torn, 150);
    SstNoticeSample lost = offline(SST_CONNECTING, 1, "relay closed the connection");
    sst_notice_observe(&st, &lost, 200);
    sst_notice_observe(&st, &lost, 2000);
    CHECK(!has(&st, 2000, SST_NOTICE_PEER_LEFT, NULL));
    CHECK(has(&st, 2000, SST_NOTICE_RECONNECTING, "Co-op link lost: relay closed the connection. Reconnecting..."));
}

// Lost -> retries (one toast, not one per attempt) -> restored; roster rebaselined silently.
static void test_reconnect_cycle(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); add_peer(&s, 2, "Zelda"); sst_notice_observe(&st, &s, 0);
    SstNoticeSample lost = offline(SST_CONNECTING, 1, "relay stopped answering.");
    sst_notice_observe(&st, &lost, 100);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 100, v) == 0 && sst_notice_pending(&st)); // grace: it may come right back
    sst_notice_observe(&st, &lost, 100 + SST_NOTICE_LINK_GRACE_MS);
    CHECK(visible(&st, 100 + SST_NOTICE_LINK_GRACE_MS, v) == 1 && v[0].kind == SST_NOTICE_RECONNECTING);
    CHECK(strcmp(v[0].text, "Co-op link lost: relay stopped answering. Reconnecting...") == 0);
    for (uint64_t t = 1200; t < 3000; t += 100) sst_notice_observe(&st, &lost, t); // backoff attempts
    CHECK(visible(&st, 3000, v) == 1 && v[0].born_ms == 100);
    SstNoticeSample back = online(2, 0); add_peer(&back, 2, "Zelda"); add_peer(&back, 4, "Fi");
    sst_notice_observe(&st, &back, 3100);
    CHECK(visible(&st, 3100, v) == 1 && v[0].kind == SST_NOTICE_RECONNECTED); // replaces the lost toast
    CHECK(!has(&st, 3100, SST_NOTICE_PEER_JOINED, NULL));
    // a later real join after the reconnect (past the JOIN-replay settle window) is still news
    const uint64_t later = 3100 + SST_NOTICE_ROSTER_SETTLE_MS;
    add_peer(&back, 5, "Impa"); sst_notice_observe(&st, &back, later);
    CHECK(has(&st, later, SST_NOTICE_PEER_JOINED, "Impa"));
}

// A handshake can complete between two frames without a visible non-online sample.
static void test_generation_jump_rebaselines(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); add_peer(&s, 2, "Zelda"); sst_notice_observe(&st, &s, 0);
    SstNoticeSample next = online(2, 0); add_peer(&next, 7, "Zelda");
    sst_notice_observe(&st, &next, 100);
    sst_notice_observe(&st, &next, 1000);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 1000, v) == 0);
    // torn sample (generation moved while sampling): ignored
    SstNoticeSample torn = online(3, 0); torn.roster_valid = false;
    sst_notice_observe(&st, &torn, 1100);
    CHECK(visible(&st, 1100, v) == 0 && !sst_notice_pending(&st));
}

// Live-socket replacement keeps the ID and sends JOIN without LEAVE: no notice.
static void test_socket_replace_is_silent(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); add_peer(&s, 2, "Zelda"); sst_notice_observe(&st, &s, 0);
    SstNoticeSample gap = online(1, 0); sst_notice_observe(&st, &gap, 100); // brief roster gap
    sst_notice_observe(&st, &s, 200);
    sst_notice_observe(&st, &s, 2000);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 2000, v) == 0 && !sst_notice_pending(&st));
}

// Pressing Disconnect sets no reason: silent, and the next manual join is not "restored".
static void test_user_disconnect_is_silent(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); add_peer(&s, 2, "Zelda"); sst_notice_observe(&st, &s, 0);
    SstNoticeSample empty = online(1, 0); sst_notice_observe(&st, &empty, 100); // thread exiting
    SstNoticeSample off = offline(SST_OFFLINE, 1, ""); sst_notice_observe(&st, &off, 150);
    sst_notice_observe(&st, &off, 2000);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 2000, v) == 0);
    SstNoticeSample c = offline(SST_CONNECTING, 1, ""); sst_notice_observe(&st, &c, 3000);
    SstNoticeSample again = online(2, 0); sst_notice_observe(&st, &again, 3100);
    CHECK(visible(&st, 3100, v) == 0);
}

// No auto-reconnect: lost goes straight to OFFLINE with the reason.
static void test_lost_without_reconnect(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); sst_notice_observe(&st, &s, 0);
    SstNoticeSample off = offline(SST_OFFLINE, 1, "connection lost"); sst_notice_observe(&st, &off, 100);
    sst_notice_observe(&st, &off, 100 + SST_NOTICE_LINK_GRACE_MS);
    CHECK(has(&st, 100 + SST_NOTICE_LINK_GRACE_MS, SST_NOTICE_LINK_LOST, "Co-op link lost: connection lost."));
}

// Retrying ends in a final rejection: show the final reason once.
static void test_retry_gives_up(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); sst_notice_observe(&st, &s, 0);
    SstNoticeSample lost = offline(SST_CONNECTING, 1, "relay closed the connection"); sst_notice_observe(&st, &lost, 100);
    SstNoticeSample fail = offline(SST_FAILED, 1, "protocol mismatch (this game: protocol 47; host differs). Everyone needs the same SST build.");
    sst_notice_observe(&st, &fail, 5000);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 5000, v) == 1 && v[0].kind == SST_NOTICE_LINK_LOST);
    CHECK(strstr(v[0].text, "Co-op reconnect stopped: protocol mismatch") && !strstr(v[0].text, ".."));
    sst_notice_observe(&st, &fail, 5100);
    CHECK(visible(&st, 5100, v) == 1);
    // ... and pressing Disconnect while retrying removes the stale "reconnecting" toast
    SstNoticeState st2; sst_notice_init(&st2);
    sst_notice_observe(&st2, &s, 0); sst_notice_observe(&st2, &lost, 100);
    SstNoticeSample off = offline(SST_OFFLINE, 1, ""); sst_notice_observe(&st2, &off, 200);
    CHECK(visible(&st2, 200, v) == 0);
}

// sst_net_stop keeps the last retry's error text: Disconnect while retrying shows OFFLINE with a
// stale reason. That is not "reconnect stopped", and the next manual join is not "restored".
static void test_disconnect_while_retrying_stale_reason(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); add_peer(&s, 2, "Zelda"); sst_notice_observe(&st, &s, 0);
    SstNoticeSample lost = offline(SST_CONNECTING, 1, "relay closed the connection"); sst_notice_observe(&st, &lost, 100);
    SstNoticeSample retry = offline(SST_CONNECTING, 1, "connect 127.0.0.1:7623: Connection refused");
    for (uint64_t t = 200; t < 3000; t += 100) sst_notice_observe(&st, &retry, t);
    CHECK(has(&st, 3000, SST_NOTICE_RECONNECTING, "relay closed the connection")); // first reason kept
    SstNoticeSample off = offline(SST_OFFLINE, 1, "connect 127.0.0.1:7623: Connection refused");
    sst_notice_observe(&st, &off, 3100);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 3100, v) == 0);
    SstNoticeSample c = offline(SST_CONNECTING, 1, ""); sst_notice_observe(&st, &c, 4000);
    SstNoticeSample again = online(2, 0); add_peer(&again, 2, "Zelda"); sst_notice_observe(&st, &again, 4100);
    CHECK(visible(&st, 4100, v) == 0);
    // FAILED with an empty reason still says it stopped
    SstNoticeState st2; sst_notice_init(&st2);
    sst_notice_observe(&st2, &s, 0); sst_notice_observe(&st2, &lost, 100);
    SstNoticeSample fail = offline(SST_FAILED, 1, ""); sst_notice_observe(&st2, &fail, 200);
    CHECK(visible(&st2, 200, v) == 1 && strcmp(v[0].text, "Co-op reconnect stopped.") == 0);
}

// Roster changes on the title screen / file select are dropped, not shown once gameplay starts;
// link changes there are still deferred. The baseline keeps tracking, so later news is right.
static void test_title_roster_dropped(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); s.in_game = s.drawable = false; sst_notice_observe(&st, &s, 0);
    add_peer(&s, 2, "Zelda"); sst_notice_observe(&st, &s, 100);
    CHECK(!sst_notice_pending(&st));
    SstNoticeSample gone = online(1, 0); gone.in_game = gone.drawable = false;
    sst_notice_observe(&st, &gone, 200); sst_notice_observe(&st, &gone, 200 + SST_NOTICE_LEAVE_SETTLE_MS);
    CHECK(!sst_notice_pending(&st));
    add_peer(&gone, 3, "Groose"); sst_notice_observe(&st, &gone, 1000);
    SstNoticeSample play = gone; play.in_game = play.drawable = true; // gameplay starts 1 s later
    sst_notice_observe(&st, &play, 2000);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 2000, v) == 0);
    // Groose was baselined while on the title: leaving in gameplay is news
    SstNoticeSample empty = online(1, 0);
    sst_notice_observe(&st, &empty, 3000); sst_notice_observe(&st, &empty, 3000 + SST_NOTICE_LEAVE_SETTLE_MS);
    CHECK(has(&st, 3000 + SST_NOTICE_LEAVE_SETTLE_MS, SST_NOTICE_PEER_LEFT, "Groose left"));
    // a link loss on the title is still deferred (shown when gameplay starts)
    SstNoticeState t; sst_notice_init(&t);
    SstNoticeSample on = online(1, 0); on.in_game = on.drawable = false; sst_notice_observe(&t, &on, 0);
    SstNoticeSample lost = offline(SST_CONNECTING, 1, "connection lost"); lost.in_game = lost.drawable = false;
    sst_notice_observe(&t, &lost, 100);
    lost.in_game = lost.drawable = true; sst_notice_observe(&t, &lost, 2000);
    CHECK(has(&t, 2000, SST_NOTICE_RECONNECTING, "connection lost"));
}

// In gameplay with the menu open: a join is deferred and shown once the menu closes.
static void test_menu_open_defers_roster(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); s.drawable = false; sst_notice_observe(&st, &s, 0);
    add_peer(&s, 2, "Zelda"); sst_notice_observe(&st, &s, 100);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 100, v) == 0 && sst_notice_pending(&st));
    s.drawable = true; sst_notice_observe(&st, &s, 3000);
    CHECK(has(&st, 3000, SST_NOTICE_PEER_JOINED, "Zelda joined"));
    CHECK(has(&st, 3000 + SST_NOTICE_SHOW_MS - 1, SST_NOTICE_PEER_JOINED, NULL)); // full 4 s from 3000
}

// Title screen / loading: nothing is drawn; the 4 s clock starts at the first drawable frame,
// and a notice that never becomes drawable is dropped instead of appearing much later.
static void test_not_drawable(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); add_peer(&s, 2, "Zelda"); s.drawable = false;
    sst_notice_observe(&st, &s, 0);
    SstNoticeSample lost = offline(SST_CONNECTING, 1, "relay closed the connection"); lost.drawable = false;
    sst_notice_observe(&st, &lost, 100);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 100, v) == 0 && sst_notice_pending(&st));
    sst_notice_observe(&st, &lost, 3000); // door load
    lost.drawable = true; sst_notice_observe(&st, &lost, 3500);
    CHECK(visible(&st, 3500 + SST_NOTICE_SHOW_MS - 1, v) == 1);
    // title screen: auto-connect flaps long before gameplay; nothing shows up later
    SstNoticeState t; sst_notice_init(&t);
    SstNoticeSample title = online(1, 0); title.in_game = title.drawable = false; sst_notice_observe(&t, &title, 0);
    SstNoticeSample tl = offline(SST_CONNECTING, 1, "connection lost"); tl.in_game = tl.drawable = false;
    for (uint64_t ms = 100; ms < 20000; ms += 100) sst_notice_observe(&t, &tl, ms);
    tl.in_game = tl.drawable = true; sst_notice_observe(&t, &tl, 20000);
    CHECK(visible(&t, 20000, v) == 0 && !sst_notice_pending(&t));
}

// Bounded: many joins keep only the newest SST_NOTICE_MAX; long names/reasons stay terminated.
static void test_bounds(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); sst_notice_observe(&st, &s, 0);
    char longname[SST_STR + 10]; memset(longname, 'n', sizeof longname); longname[sizeof longname - 1] = 0;
    for (int i = 0; i < 10; i++) { add_peer(&s, (uint16_t)(10 + i), i == 9 ? longname : "P"); sst_notice_observe(&st, &s, 100 + (uint64_t)i); }
    SstNotice v[SST_NOTICE_MAX];
    int n = visible(&st, 200, v);
    CHECK(n == SST_NOTICE_MAX && v[n - 1].peer == 19);
    for (int i = 0; i < n; i++) CHECK(memchr(v[i].text, 0, sizeof v[i].text) != NULL);
    char why[200]; memset(why, 'w', sizeof why); why[sizeof why - 1] = 0;
    SstNoticeSample lost = offline(SST_CONNECTING, 1, ""); memcpy(lost.why, why, sizeof lost.why - 1); lost.why[sizeof lost.why - 1] = 0;
    sst_notice_observe(&st, &lost, 300);
    sst_notice_observe(&st, &lost, 300 + SST_NOTICE_LINK_GRACE_MS);
    CHECK(has(&st, 300 + SST_NOTICE_LINK_GRACE_MS, SST_NOTICE_RECONNECTING, "Reconnecting..."));
}

static SstNoticeSample failing(SstStatus st, SstNetFailure f, const char *why) {
    SstNoticeSample s = offline(st, 0, why); s.failure = f; return s;
}

// A first join that never reaches ONLINE (refused, timed out) is announced once per failure class
// while retrying, not on every backoff retry, and success afterwards says "connected".
static void test_first_join_failure_retrying(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = offline(SST_OFFLINE, 0, ""); sst_notice_observe(&st, &s, 0);
    s = offline(SST_CONNECTING, 0, ""); sst_notice_observe(&st, &s, 10);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 10, v) == 0); // still dialing: nothing to say yet
    SstNoticeSample r = failing(SST_CONNECTING, SST_FAIL_CONNECT_REFUSED, "connect 192.0.2.1:7623: Connection refused");
    sst_notice_observe(&st, &r, 100);
    CHECK(has(&st, 100, SST_NOTICE_JOIN_FAILED, "Co-op join failed: connect 192.0.2.1:7623: Connection refused. Is the host hosting on that port? Retrying..."));
    sst_notice_observe(&st, &r, 2000); sst_notice_observe(&st, &r, 4200); // further retries, same class
    CHECK(visible(&st, 4200, v) == 0); // shown once for SHOW_MS, not re-announced every retry
    SstNoticeSample t = failing(SST_CONNECTING, SST_FAIL_CONNECT_TIMEOUT, "connect 192.0.2.1:7623: timed out");
    sst_notice_observe(&st, &t, 5000);
    CHECK(has(&st, 5000, SST_NOTICE_JOIN_FAILED, "timed out. Check the address and the host's TCP port forward."));
    SstNoticeSample on = online(1, 0); add_peer(&on, 2, "Zelda"); sst_notice_observe(&st, &on, 6000);
    CHECK(has(&st, 6000, SST_NOTICE_RECONNECTED, "Co-op connected."));
    CHECK(!has(&st, 6000, SST_NOTICE_JOIN_FAILED, NULL)); // one link notice at a time
    CHECK(!has(&st, 6000, SST_NOTICE_PEER_JOINED, NULL)); // WELCOME roster is a baseline
}

// A final rejection (protocol, room, team) on the first join says "rejected" with the host's reason.
static void test_first_join_rejected(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = offline(SST_CONNECTING, 0, ""); sst_notice_observe(&st, &s, 0);
    SstNoticeSample f = failing(SST_FAILED, SST_FAIL_REJECTED, "Room does not match the host");
    sst_notice_observe(&st, &f, 100);
    CHECK(has(&st, 100, SST_NOTICE_JOIN_FAILED, "Co-op join rejected: Room does not match the host."));
    sst_notice_observe(&st, &f, 200);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 200, v) == 1);
    // Disconnect, then a new join with a different problem is announced fresh.
    SstNoticeSample off = failing(SST_OFFLINE, SST_FAIL_REJECTED, "Room does not match the host");
    sst_notice_observe(&st, &off, 5000);
    SstNoticeSample p = failing(SST_FAILED, SST_FAIL_REJECTED,
        "Update the mod: protocol mismatch (you 46, host 47)");
    sst_notice_observe(&st, &p, 5100);
    CHECK(has(&st, 5100, SST_NOTICE_JOIN_FAILED, "rejected: Update the mod: protocol mismatch (you 46, host 47)."));
    // Real UI: Join from FAILED stops and restarts in one call, so the sampler sees FAILED, then
    // CONNECTING with no failure (never OFFLINE). A second rejection of the same class is still news.
    SstNoticeSample again = offline(SST_CONNECTING, 0, ""); sst_notice_observe(&st, &again, 9000);
    SstNoticeSample team = failing(SST_FAILED, SST_FAIL_REJECTED, "Team must match the host");
    sst_notice_observe(&st, &team, 9100);
    CHECK(has(&st, 9100, SST_NOTICE_JOIN_FAILED, "Co-op join rejected: Team must match the host."));
}

// Joined from the title screen: the failure cannot be drawn yet. It is re-announced (not lost)
// once gameplay starts, unlike stale roster news.
static void test_first_join_failure_deferred(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = offline(SST_CONNECTING, 0, ""); s.in_game = s.drawable = false; sst_notice_observe(&st, &s, 0);
    SstNoticeSample r = failing(SST_CONNECTING, SST_FAIL_HANDSHAKE_TIMEOUT,
        "Host accepted TCP but sent no co-op welcome within 10000 ms");
    r.in_game = r.drawable = false;
    sst_notice_observe(&st, &r, 100);
    sst_notice_observe(&st, &r, 100 + SST_NOTICE_UNSHOWN_MS + 1); // dropped unshown, re-armed
    sst_notice_observe(&st, &r, 100 + SST_NOTICE_UNSHOWN_MS + 2); // re-announced
    r.in_game = r.drawable = true;
    sst_notice_observe(&st, &r, 30000);
    CHECK(has(&st, 30000, SST_NOTICE_JOIN_FAILED, "Is that an SST host or relay?"));
}

// A lost link that stops retrying is explained once ("reconnect stopped"), not twice.
static void test_lost_then_rejected_no_join_notice(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample on = online(1, 0); sst_notice_observe(&st, &on, 0);
    SstNoticeSample lost = failing(SST_CONNECTING, SST_FAIL_CLOSED, "relay closed the connection"); lost.generation = 1;
    sst_notice_observe(&st, &lost, 100);
    SstNoticeSample fail = failing(SST_FAILED, SST_FAIL_REJECTED, "Team must match the host"); fail.generation = 1;
    sst_notice_observe(&st, &fail, 200);
    sst_notice_observe(&st, &fail, 300);
    CHECK(has(&st, 300, SST_NOTICE_LINK_LOST, "Co-op reconnect stopped: Team must match the host."));
    CHECK(!has(&st, 300, SST_NOTICE_JOIN_FAILED, NULL));
}

// Online with UDP enabled but the host never answers UDP: one notice per session, not per reconnect.
static void test_udp_blocked_notice(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = offline(SST_CONNECTING, 0, ""); sst_notice_observe(&st, &s, 0);
    SstNoticeSample on = online(1, 0); on.udp_state = SST_UDP_STATE_PROBING; sst_notice_observe(&st, &on, 100);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 100, v) == 0);
    on.udp_state = SST_UDP_STATE_BLOCKED; sst_notice_observe(&st, &on, 3200);
    CHECK(has(&st, 3200, SST_NOTICE_UDP_BLOCKED, "Co-op movement uses TCP: the host never answered UDP."));
    sst_notice_observe(&st, &on, 8000);
    CHECK(visible(&st, 8000, v) == 0); // not repeated while still blocked
    SstNoticeSample relay = online(2, 0); relay.udp_state = SST_UDP_STATE_NOT_OFFERED; sst_notice_observe(&st, &relay, 9000);
    CHECK(visible(&st, 9000, v) == 0); // a TCP-only relay is not "blocked"
    SstNoticeSample again = online(3, 0); again.udp_state = SST_UDP_STATE_BLOCKED; sst_notice_observe(&st, &again, 10000);
    CHECK(!has(&st, 10000, SST_NOTICE_UDP_BLOCKED, NULL)); // auto-reconnect, same session: not again
    // Disconnect and join again (maybe another host): still blocked is news again.
    SstNoticeSample off = offline(SST_OFFLINE, 3, ""); sst_notice_observe(&st, &off, 11000);
    SstNoticeSample dial = offline(SST_CONNECTING, 3, ""); sst_notice_observe(&st, &dial, 11100);
    SstNoticeSample fresh = online(4, 0); fresh.udp_state = SST_UDP_STATE_BLOCKED; sst_notice_observe(&st, &fresh, 12000);
    CHECK(has(&st, 12000, SST_NOTICE_UDP_BLOCKED, NULL));
}

// Opt-in save binding: the pause is explained once, deferred until it can be drawn, and only an
// announced pause gets a "resumed".
static void test_save_bind_notice(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample on = online(1, 0); sst_notice_observe(&st, &on, 0);
    SstNotice v[SST_NOTICE_MAX];
    sst_notice_observe(&st, &on, 100); CHECK(visible(&st, 100, v) == 0); // default: never mentioned
    on.save_paused = true; sst_notice_observe(&st, &on, 200);
    CHECK(has(&st, 200, SST_NOTICE_SAVE_PAUSED, "not the save file you joined with"));
    CHECK(has(&st, 200, SST_NOTICE_SAVE_PAUSED, "Load that file again, or disconnect and join again"));
    sst_notice_observe(&st, &on, 6000); CHECK(visible(&st, 6000, v) == 0); // once, not every frame
    // A link drop says nothing about the save ("resumed" would be wrong); the link notices keep
    // their own slot, and a pause still on when the link returns is said again.
    SstNoticeSample lost = offline(SST_CONNECTING, 1, "timed out"); lost.save_paused = true;
    // (A link loss is held for its 1 s grace before it is shown.)
    sst_notice_observe(&st, &lost, 6100); sst_notice_observe(&st, &lost, 7200);
    CHECK(has(&st, 7200, SST_NOTICE_RECONNECTING, NULL) && !has(&st, 7200, SST_NOTICE_SAVE_RESUMED, NULL));
    SstNoticeSample back = online(2, 0); back.save_paused = true; sst_notice_observe(&st, &back, 7300);
    CHECK(has(&st, 7300, SST_NOTICE_RECONNECTED, NULL) && has(&st, 7300, SST_NOTICE_SAVE_PAUSED, NULL));
    back.save_paused = false; sst_notice_observe(&st, &back, 12000);
    CHECK(has(&st, 12000, SST_NOTICE_SAVE_RESUMED, "resumed"));
    // Disconnected (or never connected) with another file loaded: no co-op toast at all.
    sst_notice_init(&st); SstNoticeSample solo = offline(SST_OFFLINE, 0, ""); sst_notice_observe(&st, &solo, 0);
    solo.save_paused = true; sst_notice_observe(&st, &solo, 100);
    solo.save_paused = false; sst_notice_observe(&st, &solo, 200);
    CHECK(visible(&st, 200, v) == 0 && !sst_notice_pending(&st));
    // A Disconnect while paused is not a "resumed".
    sst_notice_init(&st); on = online(1, 0); sst_notice_observe(&st, &on, 0);
    on.save_paused = true; sst_notice_observe(&st, &on, 100);
    solo = offline(SST_OFFLINE, 1, ""); solo.save_paused = true; sst_notice_observe(&st, &solo, 5000);
    CHECK(!has(&st, 5000, SST_NOTICE_SAVE_RESUMED, NULL));
    // Paused while the menu is open: shown when it closes.
    sst_notice_init(&st); on = online(1, 0); sst_notice_observe(&st, &on, 0);
    on.save_paused = true; on.drawable = false; sst_notice_observe(&st, &on, 100);
    CHECK(visible(&st, 100, v) == 0);
    on.drawable = true; sst_notice_observe(&st, &on, 3000);
    CHECK(has(&st, 3000, SST_NOTICE_SAVE_PAUSED, NULL));
    // A pause that ends before anyone saw it leaves nothing behind.
    sst_notice_init(&st); on = online(1, 0); sst_notice_observe(&st, &on, 0);
    on.save_paused = true; on.drawable = false; sst_notice_observe(&st, &on, 100);
    on.save_paused = false; sst_notice_observe(&st, &on, 200);
    on.drawable = true; sst_notice_observe(&st, &on, 300);
    CHECK(visible(&st, 300, v) == 0 && !sst_notice_pending(&st));
    // Never drawable for SST_NOTICE_UNSHOWN_MS: dropped, then said again while still paused.
    sst_notice_init(&st); on = online(1, 0); sst_notice_observe(&st, &on, 0);
    on.save_paused = true; on.drawable = false; sst_notice_observe(&st, &on, 100);
    sst_notice_observe(&st, &on, 100 + SST_NOTICE_UNSHOWN_MS);
    on.drawable = true; sst_notice_observe(&st, &on, 200 + SST_NOTICE_UNSHOWN_MS);
    CHECK(has(&st, 200 + SST_NOTICE_UNSHOWN_MS, SST_NOTICE_SAVE_PAUSED, NULL));
}

// The verdict that feeds diagnostics, the checker and the notice.
static void test_udp_state_verdict(void) {
    CHECK(sst_udp_state(false, true, 9000, true, false, 9, 0) == SST_UDP_STATE_OFF);
    CHECK(sst_udp_state(true, false, 9000, true, false, 9, 0) == SST_UDP_STATE_OFF);
    CHECK(sst_udp_state(true, true, 100, false, false, 0, 0) == SST_UDP_STATE_WAITING);
    CHECK(sst_udp_state(true, true, SST_UDP_OFFER_GRACE_MS, false, false, 0, 0) == SST_UDP_STATE_NOT_OFFERED);
    CHECK(sst_udp_state(true, true, 9000, true, false, SST_UDP_BLOCKED_PROBES - 1, 0) == SST_UDP_STATE_PROBING);
    CHECK(sst_udp_state(true, true, 9000, true, false, SST_UDP_BLOCKED_PROBES, 0) == SST_UDP_STATE_BLOCKED);
    CHECK(sst_udp_state(true, true, 9000, true, true, 9, 9) == SST_UDP_STATE_ACTIVE);
    CHECK(sst_udp_state(true, true, 9000, true, false, 20, 4) == SST_UDP_STATE_LOST);
    for (int k = SST_UDP_STATE_OFF; k <= SST_UDP_STATE_LOST; k++) CHECK(sst_udp_state_text((SstUdpState)k)[0]);
}

// A torn first sample (the generation moved while sampling) is no baseline: the next, consistent
// sample of the same session must stay silent instead of announcing everyone as joined.
static void test_startup_torn_roster_is_silent(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(5, 0); add_peer(&s, 2, "Ann"); add_peer(&s, 3, "Bob");
    s.roster_valid = false; sst_notice_observe(&st, &s, 1000);
    s.roster_valid = true; sst_notice_observe(&st, &s, 1016);
    CHECK(!has(&st, 1016, SST_NOTICE_PEER_JOINED, NULL));
    CHECK(!sst_notice_pending(&st));
    // The session it then baselined is still watched: a later departure is news.
    SstNoticeSample later = online(5, 0); add_peer(&later, 2, "Ann");
    sst_notice_observe(&st, &later, 2000);
    sst_notice_observe(&st, &later, 2000 + SST_NOTICE_LEAVE_SETTLE_MS + 100);
    CHECK(has(&st, 2000 + SST_NOTICE_LEAVE_SETTLE_MS + 100, SST_NOTICE_PEER_LEFT, "Bob"));
}

// ---------------------------------------------------------------- handshake catch-up progress
static SstNetCatchup cu(uint32_t serial, bool active) { SstNetCatchup c = {0}; c.serial = serial; c.active = active; return c; }
static SstNetCatchup cu_done(uint32_t serial, unsigned story, unsigned chests) {
    SstNetCatchup c = cu(serial, false); c.marker = c.complete = true; c.story_flags = story; c.chests = chests; return c;
}
// Feed `s` every 16 ms over [from, to).
static void frames(SstNoticeState *st, const SstNoticeSample *s, uint64_t from, uint64_t to) {
    for (uint64_t t = from; t < to; t += 16) sst_notice_observe(st, s, t);
}
static int count_kind(const SstNoticeState *st, SstNoticeKind kind) {
    int n = 0; for (int i = 0; i < st->count; i++) n += st->notices[i].kind == kind; return n;
}

// A quick catch-up (well under 1.5 s) is silent: no progress and no "caught up".
static void test_catchup_quick_is_silent(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); sst_notice_observe(&st, &s, 0);
    s.catchup = cu(1, true); frames(&st, &s, 16, 1200);
    s.catchup = cu_done(1, 40, 3); frames(&st, &s, 1200, 6000);
    CHECK(st.count == 0 && !sst_notice_pending(&st));
}

// A slow one: "Catching up" after 1.5 s of gameplay, held fully visible while it runs (longer than
// the normal 4 s), then replaced by "Caught up (N story flags, M chests)".
static void test_catchup_slow_progress_then_done(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); sst_notice_observe(&st, &s, 0);
    s.catchup = cu(1, true);
    frames(&st, &s, 16, 1400);
    CHECK(!has(&st, 1400, SST_NOTICE_CATCHING_UP, NULL));
    frames(&st, &s, 1400, 1600);
    CHECK(has(&st, 1600, SST_NOTICE_CATCHING_UP, "Catching up with your team..."));
    frames(&st, &s, 1600, 9000); // 7.4 s more: still up, still opaque, announced once
    SstNotice v[SST_NOTICE_MAX]; int n = visible(&st, 9000, v);
    CHECK(n == 1 && v[0].kind == SST_NOTICE_CATCHING_UP && sst_notice_alpha(&v[0], 9000) == 1.0f);
    s.catchup = cu_done(1, 1234, 1); sst_notice_observe(&st, &s, 9016);
    CHECK(!has(&st, 9016, SST_NOTICE_CATCHING_UP, NULL));
    CHECK(has(&st, 9016, SST_NOTICE_CAUGHT_UP, "Caught up (1234 story flags, 1 chest)."));
    frames(&st, &s, 9032, 9016 + SST_NOTICE_SHOW_MS + 100); // shown once, then gone
    CHECK(st.count == 0);
    s.catchup = cu_done(1, 1, 0); frames(&st, &s, 14000, 15000); // same serial: no repeat
    CHECK(st.count == 0);
}

// Waiting on the title screen or a loading screen does not count; only gameplay time waited does.
// A catch-up that completes before gameplay starts is never announced.
static void test_catchup_only_in_game(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); s.in_game = s.drawable = false; sst_notice_observe(&st, &s, 0);
    s.catchup = cu(1, true); frames(&st, &s, 16, 20000);
    s.in_game = s.drawable = true; frames(&st, &s, 20000, 21000); // 1 s of gameplay: not yet
    CHECK(!has(&st, 21000, SST_NOTICE_CATCHING_UP, NULL));
    s.in_game = s.drawable = false; frames(&st, &s, 21000, 25000); // a load
    s.in_game = s.drawable = true; frames(&st, &s, 25000, 25400);
    CHECK(!has(&st, 25400, SST_NOTICE_CATCHING_UP, NULL));
    frames(&st, &s, 25400, 25700); // 1.0 + 0.6 s of gameplay
    CHECK(has(&st, 25700, SST_NOTICE_CATCHING_UP, NULL));
    // Completing while off-game (back on the title screen): withdrawn, nothing reported later.
    s.in_game = s.drawable = false; s.catchup = cu_done(1, 9, 9); sst_notice_observe(&st, &s, 26000);
    s.in_game = s.drawable = true; frames(&st, &s, 26016, 27000);
    CHECK(st.count == 0);
    // Completing entirely off-game.
    sst_notice_init(&st);
    s.in_game = s.drawable = false; s.catchup = cu(0, false); sst_notice_observe(&st, &s, 0);
    s.catchup = cu(2, true); frames(&st, &s, 16, 30000);
    s.catchup = cu_done(2, 500, 50); frames(&st, &s, 30000, 30100);
    s.in_game = s.drawable = true; frames(&st, &s, 30100, 35000);
    CHECK(st.count == 0);
}

// Menu open while announced: deferred like other notices, shown once it closes.
static void test_catchup_menu_defers(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); sst_notice_observe(&st, &s, 0);
    s.catchup = cu(1, true); s.drawable = false; frames(&st, &s, 16, 2000);
    CHECK(count_kind(&st, SST_NOTICE_CATCHING_UP) == 1 && !has(&st, 2000, SST_NOTICE_CATCHING_UP, NULL));
    s.drawable = true; sst_notice_observe(&st, &s, 2016);
    CHECK(has(&st, 2016, SST_NOTICE_CATCHING_UP, NULL));
}

// Link lost mid catch-up: progress withdrawn, no "caught up" from the dead connection. The
// reconnect's own catch-up (new serial) starts over: quick is silent; slow is announced again and
// reports only its own counts.
static void test_catchup_reconnect(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); sst_notice_observe(&st, &s, 0);
    s.catchup = cu(1, true); frames(&st, &s, 16, 2000);
    CHECK(has(&st, 2000, SST_NOTICE_CATCHING_UP, NULL));
    SstNoticeSample lost = offline(SST_CONNECTING, 1, "Connection closed by the host");
    lost.failure = SST_FAIL_CLOSED;
    lost.catchup = cu(1, false); lost.catchup.aborted = true; lost.catchup.story_flags = 77;
    sst_notice_observe(&st, &lost, 2016);
    CHECK(!has(&st, 2016, SST_NOTICE_CATCHING_UP, NULL) && count_kind(&st, SST_NOTICE_RECONNECTING) == 1);
    frames(&st, &lost, 2032, 4000);
    SstNoticeSample back = online(2, 0); back.catchup = cu(2, true);
    sst_notice_observe(&st, &back, 4000);
    CHECK(has(&st, 4000, SST_NOTICE_RECONNECTED, "restored"));
    back.catchup = cu_done(2, 3, 0); frames(&st, &back, 4016, 9000);
    CHECK(count_kind(&st, SST_NOTICE_CAUGHT_UP) == 0 && count_kind(&st, SST_NOTICE_CATCHING_UP) == 0);
    // Teardown while ONLINE (failure set) also withdraws, and a slow reconnect catch-up is new news.
    SstNoticeSample again = online(3, 0); again.catchup = cu(3, true); frames(&st, &again, 9000, 11000);
    CHECK(has(&st, 11000, SST_NOTICE_CATCHING_UP, NULL));
    again.failure = SST_FAIL_SILENT; sst_notice_observe(&st, &again, 11016);
    CHECK(count_kind(&st, SST_NOTICE_CATCHING_UP) == 0);
    SstNoticeSample fourth = online(4, 0); fourth.catchup = cu(4, true); frames(&st, &fourth, 12000, 14000);
    fourth.catchup = cu_done(4, 1, 2); sst_notice_observe(&st, &fourth, 14000);
    CHECK(has(&st, 14000, SST_NOTICE_CAUGHT_UP, "Caught up (1 story flag, 2 chests)."));
}

// Catch-up notices have their own slot: they never replace link, UDP or roster notices.
static void test_catchup_own_slot(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); sst_notice_observe(&st, &s, 0);
    s.udp_state = SST_UDP_STATE_BLOCKED; s.catchup = cu(1, true);
    add_peer(&s, 2, "Zelda"); frames(&st, &s, 300, 2000);
    CHECK(has(&st, 2000, SST_NOTICE_UDP_BLOCKED, NULL) && has(&st, 2000, SST_NOTICE_PEER_JOINED, "Zelda"));
    CHECK(has(&st, 2000, SST_NOTICE_CATCHING_UP, NULL));
    s.catchup = cu_done(1, 0, 0); sst_notice_observe(&st, &s, 2016);
    CHECK(has(&st, 2016, SST_NOTICE_UDP_BLOCKED, NULL) && has(&st, 2016, SST_NOTICE_CAUGHT_UP, "(0 story flags, 0 chests)"));
    CHECK(count_kind(&st, SST_NOTICE_CATCHING_UP) == 0);
}

// The host has finished but the game holds its queues (event, pause, file hold, unsupported
// executable): gameplay is not waiting on the catch-up, so nothing is announced, and an announced
// notice is not held up forever. Draining again resumes the clock; completion still reports.
static void test_catchup_stalled_consumer(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); sst_notice_observe(&st, &s, 0);
    s.catchup = cu(1, true); s.catchup.marker = true; s.catchup.pending = 9000;
    s.catchup.drain_age_ms = UINT64_MAX; frames(&st, &s, 16, 6000); // never polled
    CHECK(st.count == 0);
    s.catchup.drain_age_ms = SST_NOTICE_CATCHUP_STALL_MS; frames(&st, &s, 6000, 9000); // held
    CHECK(st.count == 0);
    s.catchup.drain_age_ms = 20; frames(&st, &s, 9000, 10600); // draining: 1.5 s of waiting
    CHECK(has(&st, 10600, SST_NOTICE_CATCHING_UP, NULL));
    s.catchup.drain_age_ms = 5000; frames(&st, &s, 10600, 10600 + SST_NOTICE_SHOW_MS + 100);
    CHECK(count_kind(&st, SST_NOTICE_CATCHING_UP) == 0); // expired normally, not stuck on screen
    s.catchup.drain_age_ms = 0; frames(&st, &s, 15000, 20000); // announced once per catch-up
    CHECK(count_kind(&st, SST_NOTICE_CATCHING_UP) == 0);
    s.catchup = cu_done(1, 5, 6); sst_notice_observe(&st, &s, 20000);
    CHECK(has(&st, 20000, SST_NOTICE_CAUGHT_UP, "Caught up (5 story flags, 6 chests)."));
}

// No catch-up input (an engine without the wiring): all zero, never anything.
static void test_catchup_absent(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); frames(&st, &s, 0, 10000);
    CHECK(st.count == 0);
}

// ---------------------------------------------------------------- spam, priority and text safety
// A link that drops and is back within the grace shows one short notice, never "lost" then
// "restored"; more quick drops soon after are silent.
static void test_brief_drop_coalesced(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample on = online(1, 0); add_peer(&on, 2, "Zelda"); sst_notice_observe(&st, &on, 0);
    SstNoticeSample lost = offline(SST_CONNECTING, 1, "relay closed the connection"); lost.failure = SST_FAIL_CLOSED;
    for (uint64_t t = 1000; t < 1600; t += 16) {
        sst_notice_observe(&st, &lost, t);
        CHECK(!has(&st, t, SST_NOTICE_RECONNECTING, NULL));
    }
    SstNoticeSample back = online(2, 0); add_peer(&back, 2, "Zelda"); sst_notice_observe(&st, &back, 1600);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 1600, v) == 1 && strcmp(v[0].text, "Co-op link dropped briefly and is back.") == 0);
    CHECK(count_kind(&st, SST_NOTICE_RECONNECTING) == 0);
    // another quick drop 10 s later: nothing at all
    lost.generation = 2; sst_notice_observe(&st, &lost, 10000);
    back.generation = 3; sst_notice_observe(&st, &back, 10400);
    sst_notice_observe(&st, &back, 11000);
    CHECK(visible(&st, 11000, v) == 0 && !sst_notice_pending(&st));
    // after the quiet window a quick drop is reported once more
    lost.generation = 3; sst_notice_observe(&st, &lost, 1600 + SST_NOTICE_FLAP_QUIET_MS);
    back.generation = 4; sst_notice_observe(&st, &back, 1600 + SST_NOTICE_FLAP_QUIET_MS + 200);
    CHECK(has(&st, 1600 + SST_NOTICE_FLAP_QUIET_MS + 200, SST_NOTICE_RECONNECTED, "dropped briefly"));
}

// A link flapping (down 300 ms, up 2 s) for a minute: a couple of notices, not one per flap.
static void test_flapping_link_is_not_spam(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample on = online(1, 0); sst_notice_observe(&st, &on, 0);
    uint64_t seen[64]; int distinct = 0;
    uint32_t gen = 1;
    for (uint64_t t = 16; t < 60000; t += 16) {
        bool down = (t % 2300) < 300;
        SstNoticeSample in = down ? offline(SST_CONNECTING, gen, "connection reset") : online(gen, 0);
        if (down) in.failure = SST_FAIL_CLOSED;
        else if (st.status != SST_ONLINE) { gen++; in.generation = gen; }
        sst_notice_observe(&st, &in, t);
        SstNotice v[SST_NOTICE_MAX]; int n = visible(&st, t, v);
        for (int i = 0; i < n; i++) {
            bool known = false;
            for (int k = 0; k < distinct; k++) known |= seen[k] == v[i].born_ms;
            if (!known && distinct < 64) seen[distinct++] = v[i].born_ms;
        }
    }
    CHECK(distinct >= 1 && distinct <= 2);
}

// A loss longer than the grace is shown, then "restored" replaces it.
static void test_slow_restore_shows_loss(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample on = online(1, 0); sst_notice_observe(&st, &on, 0);
    SstNoticeSample lost = offline(SST_CONNECTING, 1, "relay closed the connection");
    sst_notice_observe(&st, &lost, 1000);
    sst_notice_observe(&st, &lost, 1000 + SST_NOTICE_LINK_GRACE_MS);
    CHECK(has(&st, 1000 + SST_NOTICE_LINK_GRACE_MS, SST_NOTICE_RECONNECTING, "Reconnecting..."));
    SstNoticeSample back = online(2, 0); sst_notice_observe(&st, &back, 3000);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 3000, v) == 1 && strcmp(v[0].text, "Co-op link restored.") == 0);
}

// Cutscenes, dialogue, native pause and death (held) defer notices; the clock starts afterwards.
static void test_held_defers(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); sst_notice_observe(&st, &s, 0);
    s.held = true; add_peer(&s, 2, "Zelda"); sst_notice_observe(&st, &s, 100);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 100, v) == 0 && sst_notice_pending(&st)); // in game: deferred, not dropped
    sst_notice_observe(&st, &s, 5000);
    s.held = false; sst_notice_observe(&st, &s, 6000);
    CHECK(has(&st, 6000, SST_NOTICE_PEER_JOINED, "Zelda joined"));
    CHECK(has(&st, 6000 + SST_NOTICE_SHOW_MS - 1, SST_NOTICE_PEER_JOINED, NULL));
}

// A link still down after a long cutscene is shown when it ends, not dropped as stale.
static void test_long_cutscene_keeps_link_problem(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample on = online(1, 0); sst_notice_observe(&st, &on, 0);
    SstNoticeSample lost = offline(SST_CONNECTING, 1, "relay stopped answering"); lost.held = true;
    for (uint64_t t = 100; t < 100 + SST_NOTICE_UNSHOWN_MS + 5000; t += 100) sst_notice_observe(&st, &lost, t);
    lost.held = false; sst_notice_observe(&st, &lost, 25000);
    CHECK(has(&st, 25000, SST_NOTICE_RECONNECTING, "relay stopped answering"));
}

// A full queue keeps problems: news makes room, and problems are listed first.
static void test_problems_first_and_kept(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample s = online(1, 0); s.drawable = false; sst_notice_observe(&st, &s, 0); // menu open
    s.udp_state = SST_UDP_STATE_BLOCKED; sst_notice_observe(&st, &s, 100);
    for (int i = 0; i < 6; i++) { add_peer(&s, (uint16_t)(10 + i), "P"); sst_notice_observe(&st, &s, 200 + (uint64_t)i); }
    CHECK(st.count == SST_NOTICE_MAX && count_kind(&st, SST_NOTICE_UDP_BLOCKED) == 1);
    s.drawable = true; sst_notice_observe(&st, &s, 1000);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 1000, v) == SST_NOTICE_MAX && v[0].kind == SST_NOTICE_UDP_BLOCKED);
    CHECK(v[SST_NOTICE_MAX - 1].peer == 15); // the newest news is kept
    SstNotice one;
    CHECK(sst_notice_visible(&st, 1000, &one, 1) == 1 && one.kind == SST_NOTICE_UDP_BLOCKED);
    // a link loss on top still finds room and is drawn above the news
    SstNoticeSample lost = offline(SST_CONNECTING, 1, "connection lost"); sst_notice_observe(&st, &lost, 1100);
    sst_notice_observe(&st, &lost, 1100 + SST_NOTICE_LINK_GRACE_MS);
    CHECK(visible(&st, 1100 + SST_NOTICE_LINK_GRACE_MS, v) >= 2 && sst_notice_is_problem(v[0].kind) &&
          sst_notice_is_problem(v[1].kind));
    CHECK(count_kind(&st, SST_NOTICE_RECONNECTING) == 1);
}

// A teammate back soon after "left" is "back"; one gone for a while "joined"; a round trip that
// was never seen (menu open) or shorter than the settle time is silent.
static void test_peer_back(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample with = online(1, 0); add_peer(&with, 2, "Zelda");
    SstNoticeSample without = online(1, 0);
    sst_notice_observe(&st, &with, 0);
    sst_notice_observe(&st, &without, 1000); sst_notice_observe(&st, &with, 1000 + SST_NOTICE_LEAVE_SETTLE_MS - 100);
    sst_notice_observe(&st, &with, 4000);
    CHECK(!sst_notice_pending(&st)); // quick teammate reconnect: nothing
    sst_notice_observe(&st, &without, 5000); sst_notice_observe(&st, &without, 5000 + SST_NOTICE_LEAVE_SETTLE_MS);
    CHECK(has(&st, 5000 + SST_NOTICE_LEAVE_SETTLE_MS, SST_NOTICE_PEER_LEFT, "Zelda left"));
    sst_notice_observe(&st, &with, 8000);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 8000, v) == 1 && strcmp(v[0].text, "Zelda is back.") == 0);
    // left while the menu was open, back before it closed: nothing to say
    without.drawable = with.drawable = false;
    sst_notice_observe(&st, &without, 20000); sst_notice_observe(&st, &without, 20000 + SST_NOTICE_LEAVE_SETTLE_MS);
    sst_notice_observe(&st, &with, 23000);
    with.drawable = true; sst_notice_observe(&st, &with, 24000);
    CHECK(visible(&st, 24000, v) == 0);
    // gone longer than SST_NOTICE_REJOIN_MS: a normal join
    without.drawable = true;
    sst_notice_observe(&st, &without, 30000); sst_notice_observe(&st, &without, 30000 + SST_NOTICE_LEAVE_SETTLE_MS);
    sst_notice_observe(&st, &with, 30000 + SST_NOTICE_LEAVE_SETTLE_MS + SST_NOTICE_REJOIN_MS);
    CHECK(has(&st, 30000 + SST_NOTICE_LEAVE_SETTLE_MS + SST_NOTICE_REJOIN_MS, SST_NOTICE_PEER_JOINED, "Zelda joined"));
}

static bool valid_utf8(const char *t) {
    const unsigned char *u = (const unsigned char *)t;
    while (*u) {
        int need = *u < 0x80 ? 0 : (*u & 0xe0) == 0xc0 ? 1 : (*u & 0xf0) == 0xe0 ? 2 : (*u & 0xf8) == 0xf0 ? 3 : -1;
        if (need < 0) return false;
        u++;
        for (int i = 0; i < need; i++, u++) if ((*u & 0xc0) != 0x80) return false;
    }
    return true;
}

// Long multi-byte reasons and names are cut on a character boundary; control bytes become spaces.
static void test_text_utf8_and_plain(void) {
    SstNoticeState st; sst_notice_init(&st);
    SstNoticeSample on = online(1, 0); sst_notice_observe(&st, &on, 0);
    SstNoticeSample lost = offline(SST_CONNECTING, 1, "");
    lost.why[0] = 'x'; lost.why[1] = '\n';                                  // a stray newline
    for (size_t i = 2; i + 3 < sizeof lost.why; i += 3) memcpy(lost.why + i, "\xe6\x8e\xa5", 3);
    lost.why[sizeof lost.why - 1] = 0;
    sst_notice_observe(&st, &lost, 100); sst_notice_observe(&st, &lost, 100 + SST_NOTICE_LINK_GRACE_MS);
    SstNotice v[SST_NOTICE_MAX];
    CHECK(visible(&st, 100 + SST_NOTICE_LINK_GRACE_MS, v) == 1);
    CHECK(valid_utf8(v[0].text) && !strchr(v[0].text, '\n') && strstr(v[0].text, "Reconnecting..."));
    // first join, retrying: the shorter reason cut
    SstNoticeState j; sst_notice_init(&j);
    SstNoticeSample dial = offline(SST_CONNECTING, 0, ""); sst_notice_observe(&j, &dial, 0);
    SstNoticeSample f = lost; f.generation = 0; f.failure = SST_FAIL_CONNECT_TIMEOUT;
    sst_notice_observe(&j, &f, 100);
    CHECK(visible(&j, 100, v) == 1 && v[0].kind == SST_NOTICE_JOIN_FAILED);
    CHECK(valid_utf8(v[0].text) && strstr(v[0].text, "Retrying..."));
    // names: a 3-byte character split by an older peer's byte cut, and a newline
    SstNoticeSample s = online(2, 0);
    for (int i = 0; i < 21; i++) memcpy(s.peers[0].name + 3 * i, "\xe6\x8e\xa5", 3);
    s.peers[0].name[SST_STR - 2] = 0; // 62 bytes: the last character is cut in half
    s.peers[0].id = 4; s.peer_count = 1;
    sst_notice_observe(&st, &s, 5000);
    sst_notice_observe(&st, &s, 6000); // still none: the reconnect baselines peer 4
    s.peers[0].id = 6; sst_notice_observe(&st, &s, 6100);
    add_peer(&s, 5, "Ze\nlda"); sst_notice_observe(&st, &s, 6200);
    CHECK(has(&st, 6200, SST_NOTICE_PEER_JOINED, "Ze lda joined"));
    CHECK(count_kind(&st, SST_NOTICE_PEER_JOINED) == 2);
    int n = visible(&st, 6200, v);
    for (int i = 0; i < n; i++) CHECK(valid_utf8(v[i].text) && !strchr(v[i].text, '\n'));
}

int main(void) {
    RUN(test_startup_is_silent);
    RUN(test_startup_torn_roster_is_silent);
    RUN(test_welcome_roster_is_baseline);
    RUN(test_join_and_leave);
    RUN(test_host_join_replay_is_baseline);
    RUN(test_timeout_and_fade);
    RUN(test_teardown_is_not_a_leave);
    RUN(test_reconnect_cycle);
    RUN(test_generation_jump_rebaselines);
    RUN(test_socket_replace_is_silent);
    RUN(test_user_disconnect_is_silent);
    RUN(test_lost_without_reconnect);
    RUN(test_retry_gives_up);
    RUN(test_disconnect_while_retrying_stale_reason);
    RUN(test_title_roster_dropped);
    RUN(test_menu_open_defers_roster);
    RUN(test_not_drawable);
    RUN(test_bounds);
    RUN(test_first_join_failure_retrying);
    RUN(test_first_join_rejected);
    RUN(test_first_join_failure_deferred);
    RUN(test_lost_then_rejected_no_join_notice);
    RUN(test_udp_blocked_notice);
    RUN(test_udp_state_verdict);
    RUN(test_save_bind_notice);
    RUN(test_catchup_quick_is_silent);
    RUN(test_catchup_slow_progress_then_done);
    RUN(test_catchup_only_in_game);
    RUN(test_catchup_menu_defers);
    RUN(test_catchup_reconnect);
    RUN(test_catchup_own_slot);
    RUN(test_catchup_stalled_consumer);
    RUN(test_catchup_absent);
    RUN(test_brief_drop_coalesced);
    RUN(test_flapping_link_is_not_spam);
    RUN(test_slow_restore_shows_loss);
    RUN(test_held_defers);
    RUN(test_long_cutscene_keeps_link_problem);
    RUN(test_problems_first_and_kept);
    RUN(test_peer_back);
    RUN(test_text_utf8_and_plain);
    fprintf(stderr, "%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
