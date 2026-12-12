// End-to-end check of the on-screen co-op notices against the real network client: the real
// embedded host, the real sst_net auto-reconnect thread and a scripted fake relay on loopback
// (Session full, accept-then-close, final rejection). Samples are built exactly like the engine
// glue (runtime/ui/multiplayer_tab.mm sst_notice_frame) every ~2 ms and fed to sst_notice. The
// distinct (status, phase, failure, last_error) snapshots are printed as a trace.
// POSIX sockets only (not in the Windows network test list); no game, assets or saves.
#include "../src/sst_host.h"
#include "../src/sst_net.h"
#include "../src/sst_notice.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; fprintf(stderr, "  FAIL %s:%d: %s: ", __FILE__, __LINE__, #c); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

static uint16_t port;
static uint64_t t0, clock_ms;
static SstNoticeState notices;
static bool in_game = true;

// Every notice pushed so far, in order.
#define LOG_MAX 64
static struct { SstNoticeKind kind; char text[SST_NOTICE_TEXT]; } logged[LOG_MAX];
static int logged_n;

static void sample(void) {
    uint64_t now = sst_now_ms();
    clock_ms = now > clock_ms ? now : clock_ms + 1; // strictly increasing: births are unique
    // Same order and fields as sst_notice_frame in multiplayer_tab.mm.
    SstNoticeSample in = {0};
    SstNetDiag diag = sst_net_diag();
    in.status = diag.status;
    in.failure = diag.failure;
    in.catchup = diag.catchup; // proposed engine line; an empty world's catch-up stays silent
    snprintf(in.why, sizeof in.why, "%s", diag.last_error);
    in.generation = sst_net_generation();
    in.roster_valid = true;
    if (in.status == SST_ONLINE) {
        SstPlayer ps[SST_MAX_PLAYERS];
        int n = sst_net_players(ps, SST_MAX_PLAYERS);
        for (int i = 0; i < n; i++) {
            in.peers[in.peer_count].id = ps[i].id;
            snprintf(in.peers[in.peer_count].name, sizeof in.peers[0].name, "%s", ps[i].name);
            in.peer_count++;
        }
        in.roster_valid = sst_net_generation() == in.generation;
    }
    in.in_game = in_game;
    in.drawable = in_game;
    sst_notice_observe(&notices, &in, clock_ms);
    for (int i = 0; i < notices.count; i++) {
        const SstNotice *n = &notices.notices[i];
        if (n->born_ms != clock_ms || logged_n == LOG_MAX) continue;
        logged[logged_n].kind = n->kind;
        snprintf(logged[logged_n].text, sizeof logged[0].text, "%s", n->text);
        logged_n++;
        fprintf(stderr, "  %6llu ms NOTICE \"%s\"\n", (unsigned long long)(now - t0), n->text);
    }
    static SstStatus st = (SstStatus)-1; static SstNetPhase ph = (SstNetPhase)-1;
    static SstNetFailure fa = (SstNetFailure)-1; static char why[160] = "\1";
    if (diag.status != st || diag.phase != ph || diag.failure != fa || strcmp(why, diag.last_error)) {
        static const char *names[] = {"OFFLINE", "CONNECTING", "ONLINE", "FAILED"};
        fprintf(stderr, "  %6llu ms net %-10s phase=%-18s failure=%2d why=\"%s\"\n", (unsigned long long)(now - t0),
                names[diag.status], sst_net_phase_name(diag.phase), (int)diag.failure, diag.last_error);
        st = diag.status; ph = diag.phase; fa = diag.failure; snprintf(why, sizeof why, "%s", diag.last_error);
    }
}

static int count_kind(SstNoticeKind kind, const char *text) {
    int n = 0;
    for (int i = 0; i < logged_n; i++) if (logged[i].kind == kind && (!text || strstr(logged[i].text, text))) n++;
    return n;
}
static int count_text(const char *text) {
    int n = 0;
    for (int i = 0; i < logged_n; i++) if (strstr(logged[i].text, text)) n++;
    return n;
}

// ---------------------------------------------------------------- scripted fake relay
typedef enum { FAKE_SESSION_FULL, FAKE_CLOSE, FAKE_REJECT } FakeMode;
static int fake_fd = -1, fake_accepted;
static FakeMode fake_script[8];
static int fake_script_n;

static void send_all(int fd, const uint8_t *b, size_t n) {
    while (n) { ssize_t w = send(fd, b, n, MSG_NOSIGNAL); if (w <= 0) return; b += w; n -= (size_t)w; }
}
static void frame_out(int fd, uint8_t type, const uint8_t *body, size_t n) {
    uint8_t b[400]; uint32_t len = (uint32_t)n + 1;
    memcpy(b, &len, 4); b[4] = type; memcpy(b + 5, body, n);
    send_all(fd, b, n + 5);
}
static size_t put_s(uint8_t *b, const char *s) { size_t n = strlen(s); b[0] = (uint8_t)n; memcpy(b + 1, s, n); return n + 1; }

static void fake_start(void) {
    fake_fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1; setsockopt(fake_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    for (int i = 0; i < 50 && bind(fake_fd, (void *)&a, sizeof a); i++) usleep(100000);
    if (listen(fake_fd, 4)) { perror("fake relay listen"); exit(2); }
    fcntl(fake_fd, F_SETFL, O_NONBLOCK);
    fake_accepted = 0;
}
static void fake_stop(void) { if (fake_fd >= 0) close(fake_fd); fake_fd = -1; }
static void fake_tick(void) {
    if (fake_fd < 0) return;
    int c = accept(fake_fd, NULL, NULL);
    if (c < 0) return;
    FakeMode mode = fake_accepted < fake_script_n ? fake_script[fake_accepted] : FAKE_CLOSE;
    fake_accepted++;
    uint8_t buf[512]; struct timeval tv = {0, 500000};
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    (void)!recv(c, buf, sizeof buf, 0); // the HELLO
    uint8_t b[200];
    if (mode == FAKE_SESSION_FULL) frame_out(c, 0x05, b, put_s(b, "Session full"));
    if (mode == FAKE_REJECT) frame_out(c, 0x05, b, put_s(b, "Room closed by the host."));
    close(c);
}

// ---------------------------------------------------------------- real host and raw peers
static void host_up(void) {
    char why[160];
    for (int i = 0; i < 50; i++) {
        if (sst_host_start(port, "coop", why, sizeof why)) { port = sst_host_port(); return; }
        usleep(100000);
    }
    fprintf(stderr, "host start failed: %s\n", why); exit(2);
}
static int peer_join(const char *name) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    if (connect(fd, (void *)&a, sizeof a)) { perror("peer connect"); exit(2); }
    uint8_t b[200]; size_t n = 0;
    b[n++] = SST_PROTO & 255; b[n++] = SST_PROTO >> 8;
    n += put_s(b + n, name); n += put_s(b + n, "coop"); n += put_s(b + n, "team");
    for (int i = 0; i < 16; i++) b[n++] = (uint8_t)(name[0] * 31 + i);
    frame_out(fd, 0x01, b, n);
    return fd;
}

// Sample every ~2 ms until cond() holds or ms elapse; returns whether cond() held.
static bool pump(uint64_t ms, bool (*cond)(void)) {
    uint64_t end = sst_now_ms() + ms;
    while (sst_now_ms() < end) {
        sample(); fake_tick();
        if (cond && cond()) return true;
        usleep(2000);
    }
    return cond ? cond() : true;
}
static bool is_online(void) { return sst_net_diag().status == SST_ONLINE; }
static bool is_failed(void) { return sst_net_diag().status == SST_FAILED; }
static bool is_refused(void) { SstNetDiag d = sst_net_diag(); return d.status == SST_CONNECTING && d.failure == SST_FAIL_CONNECT_REFUSED; }
static int want_peers;
static bool roster_is(void) { SstPlayer ps[SST_MAX_PLAYERS]; return is_online() && sst_net_players(ps, SST_MAX_PLAYERS) == want_peers; }
static int want_logged;
static bool logged_reached(void) { return logged_n >= want_logged; }

int main(void) {
    setvbuf(stderr, NULL, _IONBF, 0);
    t0 = sst_now_ms();
    sst_notice_init(&notices);
    host_up();
    SstConfig cfg = {.port = port, .auto_reconnect = true};
    snprintf(cfg.host, sizeof cfg.host, "127.0.0.1");
    snprintf(cfg.name, sizeof cfg.name, "Link");
    snprintf(cfg.room, sizeof cfg.room, "coop");
    snprintf(cfg.team, sizeof cfg.team, "team");

    fprintf(stderr, "-- first join: silent\n");
    sst_net_start(&cfg);
    CHECK(pump(3000, is_online), "client never came online");
    pump(SST_NOTICE_ROSTER_SETTLE_MS + 100, NULL); // past the WELCOME/JOIN replay window
    CHECK(logged_n == 0, "first join produced %d notices", logged_n);

    fprintf(stderr, "-- teammate joins and leaves in gameplay\n");
    int zelda = peer_join("Zelda");
    want_peers = 1; CHECK(pump(2000, roster_is), "Zelda never appeared");
    CHECK(count_kind(SST_NOTICE_PEER_JOINED, "Zelda joined") == 1, "no Zelda joined notice");
    close(zelda);
    want_logged = logged_n + 1; pump(3000, logged_reached);
    CHECK(count_kind(SST_NOTICE_PEER_LEFT, "Zelda left") == 1, "no Zelda left notice");

    fprintf(stderr, "-- teammate joins while on the title screen: dropped, not shown later\n");
    in_game = false;
    int groose = peer_join("Groose");
    want_peers = 1; CHECK(pump(2000, roster_is), "Groose never appeared");
    pump(200, NULL);
    in_game = true; pump(500, NULL);
    CHECK(count_text("Groose") == 0, "title-screen join was shown in gameplay");
    close(groose);
    want_logged = logged_n + 1; pump(3000, logged_reached);
    CHECK(count_kind(SST_NOTICE_PEER_LEFT, "Groose left") == 1, "leave after a title-screen join not shown");

    fprintf(stderr, "-- auto-reconnect: host gone, Session full, accept-then-close, host back\n");
    int before = logged_n;
    sst_host_stop();
    fake_script[0] = FAKE_SESSION_FULL; fake_script[1] = FAKE_CLOSE; fake_script_n = 2;
    fake_start();
    want_logged = before + 1; pump(3000, logged_reached);
    CHECK(count_kind(SST_NOTICE_RECONNECTING, "Co-op link lost") == 1, "no reconnecting notice");
    uint64_t until = sst_now_ms() + 12000;
    bool full_seen = false, full_hint_ok = true;
    while (fake_accepted < 2 && sst_now_ms() < until) {
        pump(50, NULL);
        SstNetDiag fd = sst_net_diag();
        if (fd.session_full) {
            full_seen = true;
            const char *hint = sst_net_diag_hint(&fd);
            if (!strstr(hint, "4 players") || strstr(hint, "Room and Team")) full_hint_ok = false;
        }
    }
    CHECK(fake_accepted == 2, "fake relay saw %d attempts", fake_accepted);
    CHECK(full_seen, "a Session full rejection never showed in the diagnostics");
    CHECK(full_hint_ok, "the Session full hint blamed the build/Room/Team instead of the 4-player cap");
    pump(100, NULL);
    fake_stop();
    host_up();
    CHECK(pump(12000, is_online), "never reconnected");
    pump(100, NULL);
    CHECK(count_kind(SST_NOTICE_LINK_LOST, NULL) == 0, "a normal retry cycle produced a link-lost/stopped notice");
    CHECK(count_kind(SST_NOTICE_RECONNECTED, "Co-op link restored.") == 1, "no restored notice");
    CHECK(logged_n == before + 2, "expected exactly lost + restored, got %d notices", logged_n - before);

    fprintf(stderr, "-- Disconnect while retrying: silent despite the stale reason\n");
    before = logged_n;
    sst_host_stop();
    CHECK(pump(5000, is_refused), "no refused retry");
    sst_net_stop();
    pump(200, NULL);
    SstNetDiag d = sst_net_diag();
    fprintf(stderr, "  after sst_net_stop: status=%d failure=%d last_error=\"%s\"\n", (int)d.status, (int)d.failure, d.last_error);
    CHECK(count_text("reconnect stopped") == 0, "Disconnect while retrying showed \"reconnect stopped\"");
    CHECK(sst_notice_visible(&notices, clock_ms, (SstNotice[SST_NOTICE_MAX]){0}, SST_NOTICE_MAX) == 0,
          "the reconnecting toast survived Disconnect");
    host_up();
    sst_net_start(&cfg);
    CHECK(pump(3000, is_online), "manual rejoin failed");
    pump(100, NULL);
    CHECK(count_kind(SST_NOTICE_RECONNECTED, NULL) == 1, "manual rejoin after Disconnect said restored");

    fprintf(stderr, "-- retrying ends in a final rejection\n");
    before = logged_n;
    sst_host_stop();
    fake_script[0] = FAKE_REJECT; fake_script_n = 1;
    fake_start();
    CHECK(pump(6000, is_failed), "never FAILED");
    pump(100, NULL);
    fake_stop();
    CHECK(count_kind(SST_NOTICE_LINK_LOST, "Co-op reconnect stopped: Room closed by the host.") == 1, "no stopped notice");

    sst_net_stop();
    fprintf(stderr, "%s (%d notices)\n", failures ? "FAILED" : "notice_net_test OK", logged_n);
    return failures ? 1 : 0;
}
