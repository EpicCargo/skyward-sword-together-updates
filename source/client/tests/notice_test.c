// CPU tests for the on-screen co-op notice state machine (src/sst_notice.c). Standalone: no
// sockets, no network thread; samples are built by hand the way the engine's render thread
// builds them from sst_net_diag()/sst_net_generation()/sst_net_players().
#include "../src/sst_notice.h"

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
    CHECK(visible(&st, 100, v) == 1 && v[0].kind == SST_NOTICE_RECONNECTING);
    CHECK(strcmp(v[0].text, "Co-op link lost: relay stopped answering. Reconnecting...") == 0);
    for (uint64_t t = 200; t < 3000; t += 100) sst_notice_observe(&st, &lost, t); // backoff attempts
    CHECK(visible(&st, 3000, v) == 1 && v[0].born_ms == 100);
    SstNoticeSample back = online(2, 0); add_peer(&back, 2, "Zelda"); add_peer(&back, 4, "Fi");
    sst_notice_observe(&st, &back, 3100);
    CHECK(visible(&st, 3100, v) == 1 && v[0].kind == SST_NOTICE_RECONNECTED); // replaces the lost toast
    CHECK(!has(&st, 3100, SST_NOTICE_PEER_JOINED, NULL));
    // a later real join after the reconnect is still news
    add_peer(&back, 5, "Impa"); sst_notice_observe(&st, &back, 3200);
    CHECK(has(&st, 3200, SST_NOTICE_PEER_JOINED, "Impa"));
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
    CHECK(has(&st, 100, SST_NOTICE_LINK_LOST, "Co-op link lost: connection lost."));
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
    SstNoticeSample title = online(1, 0); title.drawable = false; sst_notice_observe(&t, &title, 0);
    SstNoticeSample tl = offline(SST_CONNECTING, 1, "connection lost"); tl.drawable = false;
    for (uint64_t ms = 100; ms < 20000; ms += 100) sst_notice_observe(&t, &tl, ms);
    tl.drawable = true; sst_notice_observe(&t, &tl, 20000);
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
    CHECK(has(&st, 300, SST_NOTICE_RECONNECTING, "Reconnecting..."));
}

int main(void) {
    RUN(test_startup_is_silent);
    RUN(test_welcome_roster_is_baseline);
    RUN(test_join_and_leave);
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
    fprintf(stderr, "%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
