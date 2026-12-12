// Session-001 networking regressions: handshake, timeout, reconnect, protocol mismatch,
// disconnect cleanup and save independence of the handshake. Loopback only.
#include "sst_test.h"
#include "../src/sst_host.h"
#include "../src/sst_udp.h"

static bool online(void) { return sst_net_status(NULL, 0) == SST_ONLINE; }

static SstConfig config(uint16_t port, bool reconnect) {
    SstConfig c = {.port = port, .auto_reconnect = reconnect, .use_udp = false};
    snprintf(c.host, sizeof c.host, "127.0.0.1");
    snprintf(c.name, sizeof c.name, "tester");
    snprintf(c.room, sizeof c.room, "room");
    return c;
}

// 1. Successful local connection and protocol handshake against the embedded host.
static void handshake_succeeds(void) {
    char why[160];
    CHECK(sst_host_start(0, "room", why, sizeof why));
    uint16_t port = sst_host_port();
    CHECK(port != 0);
    uint32_t generation = sst_net_generation();
    SstConfig c = config(port, false);
    sst_net_start(&c);
    CHECK(WAIT_UNTIL(online(), 3000));
    CHECK(sst_net_my_id() != 0);
    CHECK(sst_net_generation() == generation + 1);
    // A second game on another PC joins through the same listener.
    RawPeer peer;
    CHECK(raw_connect(&peer, port));
    CHECK(raw_hello(&peer, SST_PROTO, "friend", "room", "", 7));
    uint8_t body[256]; size_t n = 0;
    CHECK(raw_expect(&peer, 0x02, body, sizeof body, &n, 2000) == 0x02);
    SstPlayer players[4];
    CHECK(WAIT_UNTIL(sst_net_players(players, 4) == 1, 2000));
    raw_close(&peer);
    sst_net_stop();
    sst_host_stop();
}

// 2. Unreachable host: no SYN-ACK and no RST. A conditional-accept listener that never
// accepts reproduces a silently dropping firewall entirely on loopback.
static void unreachable_host_times_out(void) {
#ifdef _WIN32
    sst_socket_init();
    SstSocket s = socket(AF_INET, SOCK_STREAM, 0);
    BOOL on = TRUE;
    CHECK(!setsockopt(s, SOL_SOCKET, SO_CONDITIONAL_ACCEPT, (const char *)&on, sizeof on));
    struct sockaddr_in a = {.sin_family = AF_INET};
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(!bind(s, (void *)&a, sizeof a) && !listen(s, 1));
    SstSocklen len = sizeof a; getsockname(s, (void *)&a, &len);
    uint16_t port = ntohs(a.sin_port);
    SstConfig c = config(port, false);
    uint64_t t0 = sst_now_ms();
    sst_net_start(&c);
    char why[160] = "";
    CHECK(WAIT_UNTIL(sst_net_status(why, sizeof why) == SST_OFFLINE && why[0], 9000));
    uint64_t took = sst_now_ms() - t0;
    char expected[64]; snprintf(expected, sizeof expected, "connect 127.0.0.1:%u: timed out", port);
    fprintf(stderr, "  reported after %llu ms: %s\n", (unsigned long long)took, why);
    CHECK(!strncmp(why, expected, strlen(expected)));
    CHECK(took >= 4500 && took < 8000);
    sst_net_stop();
    sst_socket_close(s);
#else
    fprintf(stderr, "  skipped: needs SO_CONDITIONAL_ACCEPT (Windows)\n");
#endif
}

// A port with no listener is refused (RST), which must not be reported as a timeout.
static void closed_port_is_refused(void) {
    uint16_t port;
    SstSocket s = listen_loopback(&port);
    sst_socket_close(s); // nothing listens there now
    SstConfig c = config(port, false);
    sst_net_start(&c);
    char why[160] = "";
    CHECK(WAIT_UNTIL(sst_net_status(why, sizeof why) == SST_OFFLINE && why[0], 9000));
    fprintf(stderr, "  reported: %s\n", why);
    CHECK(strstr(why, "timed out") == NULL);
    sst_net_stop();
}

// 3. Reconnection after the host restarts on the same port.
static void reconnects_after_host_restart(void) {
    char why[160];
    CHECK(sst_host_start(0, "room", why, sizeof why));
    uint16_t port = sst_host_port();
    SstConfig c = config(port, true);
    sst_net_start(&c);
    CHECK(WAIT_UNTIL(online(), 3000));
    uint32_t generation = sst_net_generation();
    sst_host_stop();
    CHECK(WAIT_UNTIL(!online(), 3000));
    bool restarted = sst_host_start(port, "room", why, sizeof why);
    if (!restarted) fprintf(stderr, "  host restart on port %u failed: %s\n", port, why);
    CHECK(restarted);
    CHECK(WAIT_UNTIL(online(), 8000));
    CHECK(sst_net_generation() > generation);
    sst_net_stop();
    sst_host_stop();
}

// 3b. Every successful handshake restarts the backoff. A link that drops every ~30 s (or a host
// restarted several times within a minute) must not escalate each reconnect toward 30 s.
static void repeated_drops_keep_short_backoff(void) {
    char why[160];
    CHECK(sst_host_start(0, "room", why, sizeof why));
    uint16_t port = sst_host_port();
    SstConfig c = config(port, true);
    sst_net_start(&c);
    CHECK(WAIT_UNTIL(online(), 3000));
    for (int drop = 0; drop < 4; drop++) {
        uint32_t generation = sst_net_generation();
        sst_host_stop();
        CHECK(WAIT_UNTIL(!online(), 3000));
        CHECK(sst_host_start(port, "room", why, sizeof why));
        uint64_t t0 = sst_now_ms();
        CHECK(WAIT_UNTIL(online() && sst_net_generation() != generation, 9000));
        uint64_t took = sst_now_ms() - t0;
        fprintf(stderr, "  reconnect %d after %llu ms\n", drop + 1, (unsigned long long)took);
        CHECK(took < 2500);
    }
    sst_net_stop();
    sst_host_stop();
}

// 4. Protocol version mismatch: the host refuses, and the client stops instead of retrying.
static void protocol_mismatch_is_rejected(void) {
    char why[160];
    CHECK(sst_host_start(0, "room", why, sizeof why));
    RawPeer old;
    CHECK(raw_connect(&old, sst_host_port()));
    CHECK(raw_hello(&old, SST_PROTO - 1, "old", "room", "", 1));
    uint8_t body[256] = {0}; size_t n = 0;
    CHECK(raw_expect(&old, 0x05, body, sizeof body - 1, &n, 2000) == 0x05);
    { static const char pre[] = "Update the mod: protocol mismatch (you ";
      CHECK(n > sizeof pre - 1 && body[0] >= sizeof pre - 1 && !memcmp(body + 1, pre, sizeof pre - 1)); }
    raw_close(&old);
    sst_host_stop();

    // Client side: a host from another build answers ERROR. auto_reconnect must not loop.
    uint16_t port; SstSocket l = listen_loopback(&port);
    SstConfig c = config(port, true);
    sst_net_start(&c);
    SstSocket fd = accept_within(l, 3000);
    CHECK(fd != SST_INVALID_SOCKET);
    RawPeer host = {.fd = fd};
    CHECK(raw_read(&host, body, sizeof body, &n, 2000) == 0x01);
    CHECK(n >= 2 && (body[0] | body[1] << 8) == SST_PROTO);
    uint8_t err[64]; size_t e = put_str(err, "Update the mod: protocol mismatch");
    CHECK(raw_send(&host, 0x05, err, e));
    char text[160] = "";
    CHECK(WAIT_UNTIL(sst_net_status(text, sizeof text) == SST_FAILED, 3000));
    CHECK(strstr(text, "protocol mismatch") != NULL);
    CHECK(accept_within(l, 2500) == SST_INVALID_SOCKET); // no reconnect attempt
    sst_net_stop();
    raw_close(&host);
    sst_socket_close(l);
}

// True when s is complete UTF-8 (no truncated or stray sequences).
static bool utf8_whole(const char *s) {
    const unsigned char *u = (const unsigned char *)s;
    while (*u) {
        int len = *u < 0x80 ? 1 : (*u & 0xe0) == 0xc0 ? 2 : (*u & 0xf0) == 0xe0 ? 3 : (*u & 0xf8) == 0xf0 ? 4 : 0;
        if (!len) return false;
        for (int i = 1; i < len; i++) if ((u[i] & 0xc0) != 0x80) return false;
        u += len;
    }
    return true;
}

// 4b. Host-supplied and local error text is cut on character boundaries: the protocol-mismatch
// rewrite (90-byte reason cap), the 160-byte last_error cap, and caller-sized status buffers.
static void error_text_keeps_characters(void) {
    uint16_t port; SstSocket l = listen_loopback(&port);
    SstConfig c = config(port, false);
    sst_net_start(&c);
    SstSocket fd = accept_within(l, 3000);
    CHECK(fd != SST_INVALID_SOCKET);
    RawPeer host = {.fd = fd};
    uint8_t body[256] = {0}; size_t n = 0;
    CHECK(raw_read(&host, body, sizeof body, &n, 2000) == 0x01);
    // 89 ASCII bytes, then U+00E9 at bytes 89..90: "%.90s" would keep only its lead byte.
    char reason[128] = "protocol mismatch: ";
    while (strlen(reason) < 89) strcat(reason, "x");
    strcat(reason, "\xc3\xa9 tail");
    uint8_t err[160]; size_t e = put_str(err, reason);
    CHECK(raw_send(&host, 0x05, err, e));
    char text[160] = "";
    CHECK(WAIT_UNTIL(sst_net_status(text, sizeof text) == SST_FAILED, 3000));
    CHECK(utf8_whole(text));
    CHECK(!strncmp(text, reason, 89) && !strncmp(text + 89, " (this game: protocol", 21));
    SstNetDiag d = sst_net_diag();
    CHECK(utf8_whole(d.last_error) && !strcmp(d.last_error, text));
    sst_net_stop();
    raw_close(&host);
    sst_socket_close(l);

    // A 200-byte two-byte-character message: last_error keeps 79 whole characters (158 bytes),
    // and a small caller buffer keeps whole characters too.
    char long_text[256] = "";
    for (int i = 0; i < 100; i++) strcat(long_text, "\xc3\xa9");
    sst_net_set_offline_error(SST_FAIL_ADDRESS, long_text);
    CHECK(sst_net_status(text, sizeof text) == SST_OFFLINE);
    CHECK(utf8_whole(text) && strlen(text) == 158 && !strncmp(text, long_text, 158));
    char small[10];
    sst_net_status(small, sizeof small);
    CHECK(utf8_whole(small) && strlen(small) == 8);
    d = sst_net_diag();
    CHECK(utf8_whole(d.last_error) && strlen(d.last_error) == 158);
    // Control: with one leading ASCII byte both cuts land on boundaries, so nothing extra is dropped.
    long_text[0] = 'a'; memmove(long_text + 1, long_text + 2, strlen(long_text + 2) + 1);
    sst_net_set_offline_error(SST_FAIL_ADDRESS, long_text);
    sst_net_status(text, sizeof text);
    CHECK(utf8_whole(text) && strlen(text) == 159);
    sst_net_status(small, sizeof small);
    CHECK(utf8_whole(small) && strlen(small) == 9);
    sst_net_stop();
}

// 4c. An over-long multibyte Room is cut the same way by host and client, so they still match.
static void long_room_cut_matches(void) {
    char room[80] = "";
    while (strlen(room) < 62) strcat(room, "r");
    strcat(room, "\xc3\xa9\xc3\xa9"); // byte 63 would be the lead byte of the first U+00E9
    char why[160];
    CHECK(sst_host_start(0, room, why, sizeof why));
    CHECK(utf8_whole(why));
    SstConfig c = config(sst_host_port(), false);
    sst_utf8_copy(c.room, sizeof c.room, room);
    CHECK(strlen(c.room) == 62);
    sst_net_start(&c);
    CHECK(WAIT_UNTIL(online(), 3000));
    sst_net_stop();
    sst_host_stop();
}

// 5. Disconnect cleanup: departed peers vanish and the host frees their slot.
static void disconnect_cleans_up(void) {
    char why[160];
    CHECK(sst_host_start(0, "room", why, sizeof why));
    uint16_t port = sst_host_port();
    SstConfig c = config(port, false);
    sst_net_start(&c);
    CHECK(WAIT_UNTIL(online(), 3000));
    RawPeer peers[3];
    for (int i = 0; i < 3; i++) {
        CHECK(raw_connect(&peers[i], port));
        CHECK(raw_hello(&peers[i], SST_PROTO, "p", "room", "", (uint8_t)(10 + i)));
        CHECK(raw_expect(&peers[i], 0x02, NULL, 0, NULL, 2000) == 0x02);
    }
    SstPlayer list[8];
    CHECK(WAIT_UNTIL(sst_net_players(list, 8) == 3, 2000));
    // Session is full (4): a fifth player is refused.
    RawPeer extra;
    CHECK(raw_connect(&extra, port));
    CHECK(raw_hello(&extra, SST_PROTO, "x", "room", "", 99));
    CHECK(raw_expect(&extra, 0x05, NULL, 0, NULL, 2000) == 0x05);
    raw_close(&extra);
    raw_close(&peers[0]);
    CHECK(WAIT_UNTIL(sst_net_players(list, 8) == 2, 2000));
    // The freed slot is reusable.
    CHECK(raw_connect(&extra, port));
    CHECK(raw_hello(&extra, SST_PROTO, "late", "room", "", 42));
    CHECK(raw_expect(&extra, 0x02, NULL, 0, NULL, 2000) == 0x02);
    CHECK(WAIT_UNTIL(sst_net_players(list, 8) == 3, 2000));
    // Local stop clears the remote list.
    sst_net_stop();
    CHECK(sst_net_players(list, 8) == 0);
    CHECK(sst_net_status(NULL, 0) == SST_OFFLINE);
    raw_close(&extra); raw_close(&peers[1]); raw_close(&peers[2]);
    sst_host_stop();
}

// 5b. A full session is transient: a restarted game (new session) can reach the host before
// its previous socket is reaped, or while a crashed player's ghost awaits the host timeout.
// Auto-reconnect must keep retrying and join once a slot frees, never stop as FAILED.
static void full_session_retries(void) {
    char why[160];
    CHECK(sst_host_start(0, "room", why, sizeof why));
    uint16_t port = sst_host_port();
    RawPeer peers[4];
    for (int i = 0; i < 4; i++) {
        CHECK(raw_connect(&peers[i], port));
        CHECK(raw_hello(&peers[i], SST_PROTO, "p", "room", "", (uint8_t)(20 + i)));
        CHECK(raw_expect(&peers[i], 0x02, NULL, 0, NULL, 2000) == 0x02);
    }
    SstConfig c = config(port, true);
    sst_net_start(&c);
    char text[160] = "";
    CHECK(WAIT_UNTIL((sst_net_status(text, sizeof text), strstr(text, "Session full") != NULL), 3000));
    sleep_ms(300);
    CHECK(sst_net_status(text, sizeof text) != SST_FAILED);
    raw_close(&peers[0]);
    CHECK(WAIT_UNTIL(online(), 6000));
    sst_net_stop();
    for (int i = 1; i < 4; i++) raw_close(&peers[i]);
    sst_host_stop();

    // Without auto-reconnect the rejection is final and reported.
    CHECK(sst_host_start(0, "room", why, sizeof why));
    port = sst_host_port();
    for (int i = 0; i < 4; i++) {
        CHECK(raw_connect(&peers[i], port));
        CHECK(raw_hello(&peers[i], SST_PROTO, "p", "room", "", (uint8_t)(30 + i)));
        CHECK(raw_expect(&peers[i], 0x02, NULL, 0, NULL, 2000) == 0x02);
    }
    c = config(port, false);
    sst_net_start(&c);
    CHECK(WAIT_UNTIL(sst_net_status(text, sizeof text) != SST_CONNECTING, 3000));
    CHECK(strstr(text, "Session full") != NULL);
    CHECK(sst_net_status(NULL, 0) != SST_ONLINE);
    sst_net_stop();
    for (int i = 0; i < 4; i++) raw_close(&peers[i]);
    sst_host_stop();
}

// 6. Save-state independence: HELLO carries only protocol, name, room, team and a random
// session. No save, progression or scene data can affect whether the TCP connect succeeds.
static void hello_contains_no_save_state(void) {
    uint16_t port; SstSocket l = listen_loopback(&port);
    SstConfig c = config(port, false);
    sst_net_start(&c);
    SstScene scene = {.stage = "F000", .room = 3};
    sst_net_send_scene(&scene);               // a "progressed" player before connecting
    sst_net_send_flag(0, 123, 1);             // pending shared progress
    SstSocket fd = accept_within(l, 3000);
    CHECK(fd != SST_INVALID_SOCKET);
    RawPeer host = {.fd = fd};
    uint8_t body[300]; size_t n = 0;
    CHECK(raw_read(&host, body, sizeof body, &n, 2000) == 0x01);
    size_t expect = 2 + (1 + strlen("tester")) + (1 + strlen("room")) + 1 + 16;
    CHECK(n == expect);
    CHECK((body[0] | body[1] << 8) == SST_PROTO);
    // Before WELCOME only a 4-byte keepalive PING may follow (no scene, flags or progress).
    int t;
    while ((t = raw_read(&host, body, sizeof body, &n, 500)) != -1) CHECK(t == 0x06 && n == 4);
    sst_net_stop();
    raw_close(&host);
    sst_socket_close(l);
}

// 7. First-session setup mistakes give specific text: a port already in use, a host whose UDP
// port is taken (TCP-only, said once at Host game), and a guest with the wrong Room.
static void setup_mistakes_are_explained(void) {
    // Windows CRT strerror says "Unknown error" for socket errnos; guests must read the real cause.
    CHECK(!strcmp(sst_socket_strerror(ECONNREFUSED), "Connection refused"));
    CHECK(!strcmp(sst_socket_strerror(ETIMEDOUT), "Connection timed out"));
    CHECK(!strcmp(sst_socket_strerror(EADDRINUSE), "Address already in use"));
    char why[200];
    uint16_t port; SstSocket busy = listen_loopback(&port);
    CHECK(busy != SST_INVALID_SOCKET);
    CHECK(!sst_host_start(port, "room", why, sizeof why));
    CHECK(strstr(why, "Could not host on port") && strstr(why, "Another program"));
    sst_socket_close(busy);

    // UDP port taken, TCP free: hosting works and says movement uses TCP.
    SstSocket udp = SST_INVALID_SOCKET;
    for (int attempt = 0; attempt < 50 && udp == SST_INVALID_SOCKET; attempt++) {
        udp = socket(AF_INET, SOCK_DGRAM, 0);
        struct sockaddr_in a = {.sin_family = AF_INET}; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        SstSocklen len = sizeof a;
        if (bind(udp, (void *)&a, sizeof a) || getsockname(udp, (void *)&a, &len)) { sst_socket_close(udp); udp = SST_INVALID_SOCKET; continue; }
        port = ntohs(a.sin_port);
        if (!sst_host_start(port, "room", why, sizeof why)) { sst_socket_close(udp); udp = SST_INVALID_SOCKET; }
    }
    CHECK(udp != SST_INVALID_SOCKET);
    CHECK(strstr(why, "UDP port") && strstr(why, "movement uses TCP"));
    SstConfig c = config(port, false); c.use_udp = true;
    sst_net_start(&c);
    CHECK(WAIT_UNTIL(online(), 3000));
    CHECK(WAIT_UNTIL(sst_net_diag().udp_state == SST_UDP_STATE_NOT_OFFERED, SST_UDP_OFFER_GRACE_MS + 2000));
    sst_net_stop();
    sst_host_stop();
    sst_socket_close(udp);

    // Normal host: empty why (no warning), and a wrong Room is a final, named rejection.
    CHECK(sst_host_start(0, "room", why, sizeof why));
    CHECK(why[0] == 0);
    c = config(sst_host_port(), true);
    snprintf(c.room, sizeof c.room, "Room");
    sst_net_start(&c);
    char text[160] = "";
    CHECK(WAIT_UNTIL(sst_net_status(text, sizeof text) == SST_FAILED, 3000));
    CHECK(strstr(text, "Room does not match the host") != NULL);
    CHECK(sst_net_diag().failure == SST_FAIL_REJECTED);
    sst_net_stop();
    sst_host_stop();
}

int main(void) {
    setvbuf(stderr, NULL, _IONBF, 0);
#ifdef _WIN32
    _putenv("SST_HOST_BIND=127.0.0.1");
#else
    setenv("SST_HOST_BIND","127.0.0.1",1);
#endif
    RUN(handshake_succeeds);
    RUN(unreachable_host_times_out);
    RUN(closed_port_is_refused);
    RUN(reconnects_after_host_restart);
    RUN(repeated_drops_keep_short_backoff);
    RUN(protocol_mismatch_is_rejected);
    RUN(error_text_keeps_characters);
    RUN(long_room_cut_matches);
    RUN(disconnect_cleans_up);
    RUN(full_session_retries);
    RUN(hello_contains_no_save_state);
    RUN(setup_mistakes_are_explained);
    TEST_EXIT();
}
