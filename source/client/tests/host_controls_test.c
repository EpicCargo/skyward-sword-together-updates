// Host controls on the embedded host: list, remove (kick) and lock. Removal and lock are plain
// ERROR frames (protocol unchanged); the client must treat both as final, unlike "Session full".
// Loopback only.
#include "sst_test.h"
#include "../src/sst_host.h"

enum { T_WELCOME = 0x02, T_LEAVE = 0x04, T_ERROR = 0x05, T_PING = 0x06, T_PONG = 0x07, T_SCENE = 0x10 };

static SstConfig config(uint16_t port) {
    SstConfig c = {.port = port, .auto_reconnect = true, .use_udp = false};
    snprintf(c.host, sizeof c.host, "127.0.0.1");
    snprintf(c.name, sizeof c.name, "victim");
    snprintf(c.room, sizeof c.room, "room");
    return c;
}
static uint16_t join(RawPeer *p, uint16_t port, const char *name, uint8_t session) {
    if (!raw_connect(p, port) || !raw_hello(p, SST_PROTO, name, "room", "", session)) return 0;
    uint8_t body[64]; size_t n = 0;
    if (raw_expect(p, T_WELCOME, body, sizeof body, &n, 2000) != T_WELCOME || n < 2) return 0;
    return (uint16_t)(body[0] | body[1] << 8);
}
// Joins and expects ERROR as the first answer; copies its text.
static bool refused(uint16_t port, uint8_t session, char *text, size_t cap) {
    RawPeer p; uint8_t body[128] = {0}; size_t n = 0;
    bool ok = raw_connect(&p, port) && raw_hello(&p, SST_PROTO, "late", "room", "", session) &&
              raw_read(&p, body, sizeof body, &n, 2000) == T_ERROR && n >= 1 && body[0] + 1u == n;
    if (ok) snprintf(text, cap, "%.*s", body[0], (const char *)body + 1);
    raw_close(&p);
    return ok;
}
static size_t roster(SstHostPlayer *out) { return sst_host_players(out, 8); }
static const SstHostPlayer *listed(const SstHostPlayer *r, size_t n, uint16_t id) {
    for (size_t i = 0; i < n; i++) if (r[i].id == id) return &r[i];
    return NULL;
}
static bool sees_leave(RawPeer *p, uint16_t id) {
    uint8_t body[64]; size_t n = 0;
    for (;;) {
        if (raw_expect(p, T_LEAVE, body, sizeof body, &n, 2000) != T_LEAVE) return false;
        if (n == 2 && (body[0] | body[1] << 8) == id) return true;
    }
}
static bool pong(RawPeer *p) {
    uint8_t b[4] = {1, 2, 3, 4}, body[8]; size_t n = 0;
    return raw_send(p, T_PING, b, 4) && raw_expect(p, T_PONG, body, sizeof body, &n, 2000) == T_PONG &&
           n == 4 && !memcmp(body, b, 4);
}
static void scene(RawPeer *p, const char *stage, uint8_t room) {
    uint8_t b[32]; size_t n = put_str(b, stage);
    b[n++] = room; b[n++] = 0; b[n++] = 0;
    raw_send(p, T_SCENE, b, n);
}

static void kick_is_final_and_spares_others(void) {
    char why[160];
    CHECK(sst_host_start(0, "room", why, sizeof why));
    uint16_t port = sst_host_port();
    SstHostPlayer r[8]; size_t n;
    CHECK(sst_host_players(r, 8) == 0);
    SstConfig c = config(port);
    sst_net_start(&c);
    CHECK(WAIT_UNTIL(sst_net_status(NULL, 0) == SST_ONLINE, 3000));
    uint16_t victim = sst_net_my_id();
    RawPeer a, b;
    uint16_t ida = join(&a, port, "alpha", 1), idb = join(&b, port, "bravo", 2);
    CHECK(ida && idb && victim);
    scene(&a, "F000", 3);
    CHECK(WAIT_UNTIL((n = roster(r)) == 3 && listed(r, n, ida) && listed(r, n, ida)->stage[0], 2000));
    const SstHostPlayer *pa = listed(r, n, ida);
    CHECK(pa && !strcmp(pa->name, "alpha") && !strcmp(pa->stage, "F000") && pa->room == 3);
    CHECK(listed(r, n, victim) && !strcmp(listed(r, n, victim)->name, "victim"));
    sleep_ms(30);
    n = roster(r);
    CHECK(listed(r, n, victim) && listed(r, n, victim)->connected_ms >= 30 && listed(r, n, victim)->connected_ms < 10000);
    CHECK(!sst_host_kick(0, NULL) && !sst_host_kick(4242, NULL));

    SstNetDiag before = sst_net_diag();
    CHECK(sst_host_kick(victim, "afk"));
    char text[160] = "";
    CHECK(WAIT_UNTIL(sst_net_status(text, sizeof text) == SST_FAILED, 3000));
    CHECK(!strcmp(text, "Removed by the host: afk"));
    SstNetDiag d = sst_net_diag();
    CHECK(d.failure == SST_FAIL_REJECTED && !d.session_full);
    CHECK(strstr(sst_net_diag_hint(&d), "removed you") != NULL);
    CHECK(sees_leave(&a, victim) && sees_leave(&b, victim));
    sleep_ms(2600); // past the 1 s first retry: a retryable rejection would have reconnected
    d = sst_net_diag();
    fprintf(stderr, "  attempts %u -> %u, handshakes %u -> %u\n", before.attempts, d.attempts, before.handshakes, d.handshakes);
    CHECK(d.status == SST_FAILED && d.attempts == before.attempts && d.handshakes == before.handshakes);
    n = roster(r);
    CHECK(n == 2 && !listed(r, n, victim) && listed(r, n, ida) && listed(r, n, idb));
    CHECK(pong(&a) && pong(&b));
    sst_net_stop();

    // A removed session is refused for a while with the same final text, even if it rejoins.
    CHECK(sst_host_kick(idb, NULL));
    CHECK(sees_leave(&a, idb));
    raw_close(&b);
    CHECK(refused(port, 2, text, sizeof text) && !strcmp(text, "Removed by the host"));
    CHECK(pong(&a));
    n = roster(r);
    CHECK(n == 1 && listed(r, n, ida));
    raw_close(&a);
    sst_host_stop();
    CHECK(sst_host_players(r, 8) == 0 && !sst_host_kick(ida, NULL));
}

static void lock_refuses_new_joins_and_unlock_admits(void) {
    char why[160], text[160] = "";
    CHECK(sst_host_start(0, "room", why, sizeof why));
    uint16_t port = sst_host_port();
    RawPeer a, b;
    uint16_t ida = join(&a, port, "alpha", 1), idb = join(&b, port, "bravo", 2);
    CHECK(ida && idb);
    SstHostPlayer r[8]; size_t n;
    CHECK(WAIT_UNTIL(roster(r) == 2, 2000));
    CHECK(!sst_host_locked());
    sst_host_lock(true);
    CHECK(sst_host_locked());
    sleep_ms(300); // applied by the host thread within one poll (~10 ms); slack for a loaded machine
    CHECK(refused(port, 3, text, sizeof text) && !strcmp(text, "Session locked by the host"));
    CHECK(pong(&a) && pong(&b));

    // A player who was in the session may reconnect (a dropped link keeps its slot and ID).
    raw_close(&a);
    CHECK(sees_leave(&b, ida));
    RawPeer a2; CHECK(join(&a2, port, "alpha", 1) == ida);

    // A real client against a locked host: final, no reconnect loop.
    SstConfig c = config(port);
    sst_net_start(&c);
    CHECK(WAIT_UNTIL(sst_net_status(text, sizeof text) == SST_FAILED, 3000));
    CHECK(!strcmp(text, "Session locked by the host"));
    SstNetDiag d = sst_net_diag();
    CHECK(d.failure == SST_FAIL_REJECTED && !d.session_full);
    CHECK(strstr(sst_net_diag_hint(&d), "locked") != NULL);
    unsigned attempts = d.attempts;
    sleep_ms(2600);
    d = sst_net_diag();
    CHECK(d.status == SST_FAILED && d.attempts == attempts && !d.handshakes);
    sst_net_stop();

    // Removing a player while locked: it leaves, and the others stay. (Its session is now held for
    // SST_HOST_KICK_HOLD_MS, which answers before the lock check can.)
    CHECK(sst_host_kick(idb, NULL));
    CHECK(sees_leave(&a2, idb));
    raw_close(&b);

    sst_host_lock(false);
    CHECK(!sst_host_locked());
    sleep_ms(300);
    RawPeer e; uint16_t ide = join(&e, port, "echo", 5);
    CHECK(ide && ide != ida);
    CHECK(refused(port, 2, text, sizeof text) && !strcmp(text, "Removed by the host")); // hold outlives the lock
    sst_net_start(&c);
    CHECK(WAIT_UNTIL(sst_net_status(NULL, 0) == SST_ONLINE, 3000));
    CHECK(WAIT_UNTIL((n = roster(r)) == 3 && listed(r, n, ida) && listed(r, n, ide) && listed(r, n, sst_net_my_id()), 2000));
    CHECK(pong(&a2) && pong(&e));
    sst_net_stop();
    raw_close(&a2); raw_close(&e);
    sst_host_stop();
    CHECK(!sst_host_locked());
}

// A manual Join picks a new session id, so host controls key on the player (name + team) too.
static void controls_survive_a_manual_rejoin(void) {
    char why[160], text[160] = "";
    CHECK(sst_host_start(0, "room", why, sizeof why));
    uint16_t port = sst_host_port();
    RawPeer a, b;
    uint16_t ida = join(&a, port, "alpha", 1), idb = join(&b, port, "bravo", 2);
    CHECK(ida && idb);
    SstHostPlayer r[8];
    CHECK(WAIT_UNTIL(roster(r) == 2, 2000));
    // Removed: the same player under a fresh session is still refused (not only its old session).
    CHECK(sst_host_kick(idb, NULL));
    CHECK(sees_leave(&a, idb));
    raw_close(&b);
    RawPeer b2; uint8_t body[128] = {0}; size_t n = 0;
    CHECK(raw_connect(&b2, port) && raw_hello(&b2, SST_PROTO, "bravo", "room", "", 0x22));
    CHECK(raw_read(&b2, body, sizeof body, &n, 2000) == T_ERROR && n >= 1 && body[0] + 1u == n &&
          !memcmp(body + 1, "Removed by the host", 19));
    raw_close(&b2);
    // A real client that is removed and presses Join again (new session) ends final too.
    SstConfig c = config(port);
    sst_net_start(&c);
    CHECK(WAIT_UNTIL(sst_net_status(NULL, 0) == SST_ONLINE, 3000));
    CHECK(sst_host_kick(sst_net_my_id(), NULL));
    CHECK(WAIT_UNTIL(sst_net_status(NULL, 0) == SST_FAILED, 3000));
    sst_net_start(&c);
    CHECK(WAIT_UNTIL(sst_net_status(text, sizeof text) == SST_FAILED, 3000));
    CHECK(!strcmp(text, "Removed by the host"));
    sst_net_stop();
    // Locked: a player admitted before the lock may come back under a fresh session; others may not.
    sst_host_lock(true);
    sleep_ms(300);
    raw_close(&a);
    RawPeer a2; CHECK(join(&a2, port, "alpha", 0x11) != 0);
    CHECK(refused(port, 0x33, text, sizeof text) && !strcmp(text, "Session locked by the host"));
    // Same name in another team is a different player.
    RawPeer x; CHECK(raw_connect(&x, port) && raw_hello(&x, SST_PROTO, "alpha", "room", "other", 0x44));
    n = 0; CHECK(raw_read(&x, body, sizeof body, &n, 2000) == T_ERROR && body[0] + 1u == n &&
                 !memcmp(body + 1, "Session locked by the host", 26));
    raw_close(&x);
    CHECK(pong(&a2));
    raw_close(&a2);
    sst_host_stop();
}

// Every client without a name joins as "Player", so name + team alone is not one player. A host
// control aimed at one of them must leave the others (the host's own game included) alone.
static bool answer(uint16_t port, const char *name, uint8_t session, char *text, size_t cap) {
    RawPeer p; uint8_t body[128] = {0}; size_t n = 0;
    bool ok = raw_connect(&p, port) && raw_hello(&p, SST_PROTO, name, "room", "", session);
    int type = ok ? raw_read(&p, body, sizeof body, &n, 2000) : 0;
    if (type == T_ERROR && n >= 1 && body[0] + 1u == n) snprintf(text, cap, "%.*s", body[0], (const char *)body + 1);
    else snprintf(text, cap, "%s", type == T_WELCOME ? "welcome" : "?");
    raw_close(&p);
    return ok;
}
static void same_name_players_stay_distinct(void) {
    char why[160], text[160] = "";
    CHECK(sst_host_start(0, "room", why, sizeof why));
    uint16_t port = sst_host_port();
    RawPeer a, b, c;
    uint16_t ida = join(&a, port, "Player", 1), idb = join(&b, port, "Player", 2), idc = join(&c, port, "Player", 3);
    CHECK(ida && idb && idc);
    SstHostPlayer r[8];
    CHECK(WAIT_UNTIL(roster(r) == 3, 2000));
    // Locked: a new player is not admitted for sharing the default name of players who are here.
    sst_host_lock(true);
    sleep_ms(300);
    CHECK(pong(&a) && pong(&b) && pong(&c)); // all three active: none is a silent link to replace
    CHECK(answer(port, "Player", 0x33, text, sizeof text) && !strcmp(text, "Session locked by the host"));
    // Removing one "Player" keeps the others admitted and does not refuse them: a dropped link
    // reconnects under its own session, during the lock and during the removal hold.
    CHECK(sst_host_kick(idb, NULL));
    CHECK(sees_leave(&a, idb));
    raw_close(&b);
    raw_close(&a);
    RawPeer a2; CHECK(join(&a2, port, "Player", 1) == ida);
    CHECK(pong(&c));
    // The removed one stays out: its old session, and a fresh one under the same name.
    CHECK(answer(port, "Player", 2, text, sizeof text) && !strcmp(text, "Removed by the host"));
    CHECK(answer(port, "Player", 0x44, text, sizeof text) && !strcmp(text, "Removed by the host"));
    // Unlocked, a session the host already knows as someone else is still not the removed player.
    sst_host_lock(false);
    sleep_ms(300);
    raw_close(&c);
    RawPeer c2; CHECK(join(&c2, port, "Player", 3) == idc);
    raw_close(&a2); raw_close(&c2);
    sst_host_stop();
}

// A join the host refuses after the lock check must not take an admitted player's place or close
// a connection: that player's own session still reconnects.
static void refused_join_leaves_admitted_players_alone(void) {
    char why[160], text[160] = "";
    CHECK(sst_host_start(0, "room", why, sizeof why));
    uint16_t port = sst_host_port();
    RawPeer a, b, c, d;
    uint16_t ida = join(&a, port, "Player", 1), idb = join(&b, port, "Player", 2);
    uint16_t idc = join(&c, port, "Player", 3), idd = join(&d, port, "Player", 4);
    CHECK(ida && idb && idc && idd);
    SstHostPlayer r[8];
    CHECK(WAIT_UNTIL(roster(r) == 4, 2000));
    sst_host_lock(true);
    sleep_ms(300);
    // Every admitted "Player" was heard from just now: none is a silent link to replace.
    CHECK(pong(&a) && pong(&b) && pong(&c) && pong(&d));
    CHECK(answer(port, "Player", 0x55, text, sizeof text) && !strcmp(text, "Session locked by the host"));
    CHECK(pong(&a) && pong(&b) && pong(&c) && pong(&d));
    raw_close(&a);
    RawPeer a2; CHECK(join(&a2, port, "Player", 1) == ida);
    raw_close(&a2); raw_close(&b); raw_close(&c); raw_close(&d);
    sst_host_stop();
}

// The host closed this socket (EOF after any frames still queued).
static bool sees_close(RawPeer *p) {
    uint8_t body[256]; size_t n;
    uint64_t end = sst_now_ms() + 3000;
    while (sst_now_ms() < end) {
        if (raw_read(p, body, sizeof body, &n, (int)(end - sst_now_ms())) >= 0) continue;
        SstPoll pf = {p->fd, POLLIN, 0}; char c;
        return sst_socket_poll(&pf, 1, 0) > 0 && recv(p->fd, &c, 1, 0) == 0;
    }
    return false;
}
// Locked: an admitted player whose link died silently presses Join again (a fresh session) before
// the host notices. Its old connection has said nothing for over SST_HOST_REJOIN_SILENT_MS, so the
// new session replaces it (same ID, a full session is no obstacle); one heard from lately is not
// replaced by a same-named newcomer.
static void locked_rejoin_replaces_a_silent_link(void) {
    char why[160], text[160] = "";
    CHECK(sst_host_start(0, "room", why, sizeof why));
    uint16_t port = sst_host_port();
    RawPeer a, b, c, d;
    uint16_t ida = join(&a, port, "alpha", 1), idb = join(&b, port, "bravo", 2);
    uint16_t idc = join(&c, port, "charlie", 3), idd = join(&d, port, "delta", 4);
    CHECK(ida && idb && idc && idd);
    SstHostPlayer r[8]; size_t n;
    CHECK(WAIT_UNTIL(roster(r) == 4, 2000));
    sst_host_lock(true);
    sleep_ms(300);
    // Heard from just now: a same-named newcomer is somebody else.
    CHECK(pong(&a));
    CHECK(answer(port, "alpha", 0x11, text, sizeof text) && !strcmp(text, "Session locked by the host"));
    CHECK(pong(&a));
    // Silent past the limit (the link died without a FIN): Join again takes its place.
    sleep_ms(SST_HOST_REJOIN_SILENT_MS + 300);
    CHECK(pong(&b) && pong(&c) && pong(&d));
    RawPeer a2; CHECK(join(&a2, port, "alpha", 0x12) == ida);
    CHECK(sees_close(&a));
    raw_close(&a);
    CHECK(pong(&a2) && pong(&b));
    CHECK(WAIT_UNTIL((n = roster(r)) == 4 && listed(r, n, ida), 2000));
    // The admitted entry followed the new session: it rejoins under it, and a same-named
    // newcomer cannot take over the new, active link.
    RawPeer a3; CHECK(join(&a3, port, "alpha", 0x12) == ida);
    CHECK(sees_close(&a2));
    raw_close(&a2);
    CHECK(pong(&a3));
    CHECK(answer(port, "alpha", 0x13, text, sizeof text) && !strcmp(text, "Session locked by the host"));
    // An admitted player who is silent but has another name is never replaced by someone else.
    sleep_ms(SST_HOST_REJOIN_SILENT_MS + 300);
    CHECK(answer(port, "echo", 0x14, text, sizeof text) && !strcmp(text, "Session locked by the host"));
    CHECK(pong(&a3) && pong(&b) && pong(&c) && pong(&d));
    raw_close(&a3); raw_close(&b); raw_close(&c); raw_close(&d);
    sst_host_stop();

    // Same names: Join again takes the entry of the "Player" who is gone, not a quiet one who is
    // still connected (an idle client is often quiet for 2 s).
    CHECK(sst_host_start(0, "room", why, sizeof why));
    port = sst_host_port();
    RawPeer p1, p2, p3;
    uint16_t id1 = join(&p1, port, "Player", 1), id2 = join(&p2, port, "Player", 2), id3 = join(&p3, port, "Player", 3);
    CHECK(id1 && id2 && id3);
    CHECK(WAIT_UNTIL(roster(r) == 3, 2000));
    sst_host_lock(true);
    sleep_ms(300);
    raw_close(&p3);
    CHECK(sees_leave(&p2, id3));
    sleep_ms(SST_HOST_REJOIN_SILENT_MS + 300);
    CHECK(pong(&p2)); // p1 stays quiet past the limit
    RawPeer p4; uint16_t id4 = join(&p4, port, "Player", 0x55);
    CHECK(id4 && id4 != id1 && id4 != id2);
    CHECK(pong(&p1) && pong(&p2) && pong(&p4));
    CHECK(WAIT_UNTIL((n = roster(r)) == 3 && listed(r, n, id1) && listed(r, n, id2), 2000));
    raw_close(&p1); raw_close(&p2); raw_close(&p4);
    sst_host_stop();
}

int main(void) {
    setvbuf(stderr, NULL, _IONBF, 0);
    setenv("SST_HOST_BIND", "127.0.0.1", 1);
    RUN(kick_is_final_and_spares_others);
    RUN(lock_refuses_new_joins_and_unlock_admits);
    RUN(controls_survive_a_manual_rejoin);
    RUN(same_name_players_stay_distinct);
    RUN(refused_join_leaves_admitted_players_alone);
    RUN(locked_rejoin_replaces_a_silent_link);
    TEST_EXIT();
}
