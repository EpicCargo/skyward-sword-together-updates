// Late-joiner catch-up progress end to end: the real embedded host holding a maximal team world
// (every flag key a teammate can cache, every chest identity), the real sst_net thread, and the
// game side simulated at the bridge's 30 Hz: one sst_net_poll_flags/sst_net_poll_chests per frame and one
// notice sample built like the engine glue (multiplayer_tab.mm sst_notice_frame, plus the proposed
// `in.catchup = diag.catchup` line). Checks the SstNetDiag progress counters against what the game
// actually consumed, the "Catching up" / "Caught up (...)" notices, a link lost mid catch-up and a
// quick reconnect catch-up. POSIX sockets only; no game, assets or saves.
#include "../src/sst_chest.h"
#include "../src/sst_host.h"
#include "../src/sst_net.h"
#include "../src/sst_notice.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; fprintf(stderr, "  FAIL %s:%d: %s: ", __FILE__, __LINE__, #c); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

#define KEYS (16u * 65536u)
static uint16_t port;
static uint64_t t0, clock_ms;
static SstNoticeState notices;

#define LOG_MAX 64
static struct { SstNoticeKind kind; char text[SST_NOTICE_TEXT]; uint64_t at; } logged[LOG_MAX];
static int logged_n;

static void sample(void) {
    uint64_t now = sst_now_ms();
    clock_ms = now > clock_ms ? now : clock_ms + 1;
    SstNoticeSample in = {0};
    SstNetDiag diag = sst_net_diag();
    in.status = diag.status;
    in.failure = diag.failure;
    in.udp_state = diag.udp_state;
    in.catchup = diag.catchup; // the proposed engine wiring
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
    in.in_game = in.drawable = true;
    sst_notice_observe(&notices, &in, clock_ms);
    for (int i = 0; i < notices.count; i++) {
        const SstNotice *n = &notices.notices[i];
        if (n->born_ms != clock_ms || logged_n == LOG_MAX) continue;
        logged[logged_n].kind = n->kind; logged[logged_n].at = now;
        snprintf(logged[logged_n].text, sizeof logged[0].text, "%s", n->text);
        logged_n++;
        fprintf(stderr, "  %6llu ms NOTICE \"%s\"\n", (unsigned long long)(now - t0), n->text);
    }
}
static int count_kind(SstNoticeKind kind, int from) {
    int n = 0;
    for (int i = from; i < logged_n; i++) n += logged[i].kind == kind;
    return n;
}
static const char *last_text(SstNoticeKind kind) {
    for (int i = logged_n - 1; i >= 0; i--) if (logged[i].kind == kind) return logged[i].text;
    return "";
}

// ---------------------------------------------------------------- game side
static uint8_t *story_seen, *flag_seen;
static unsigned story_consumed, flags_consumed, chests_consumed;
static void take_flag(uint8_t kind, uint16_t index, uint8_t value, uint16_t from, void *user) {
    (void)value; (void)user;
    unsigned k = (unsigned)kind * 65536u + index;
    if (from || k >= KEYS) return; // only the host's replay
    if (!flag_seen[k]) { flag_seen[k] = 1; flags_consumed++; }
    if (!kind && !story_seen[index]) { story_seen[index] = 1; story_consumed++; }
}
static void take_chest(const SstChestReward *r, void *user) { (void)user; if (!r->from) chests_consumed++; }
static void consumed_reset(void) {
    memset(story_seen, 0, 65536); memset(flag_seen, 0, KEYS); story_consumed = flags_consumed = chests_consumed = 0;
}
// One world tick: the engine bridge (runtime/hle/sst_world.c) drains one queue's worth every 33 ms;
// the notices are sampled on the same beat here.
static void game_frame(void) {
    sst_net_poll_flags(take_flag, NULL);
    sst_net_poll_chests(take_chest, NULL);
    sample();
    usleep(33000);
}
static bool frames_until(uint64_t ms, bool (*cond)(void)) {
    uint64_t end = sst_now_ms() + ms;
    while (sst_now_ms() < end) { game_frame(); if (cond && cond()) return true; }
    return cond ? cond() : true;
}

// ---------------------------------------------------------------- host and a raw teammate
static void host_up(void) {
    char why[160];
    for (int i = 0; i < 50; i++) {
        if (sst_host_start(port, "coop", why, sizeof why)) { port = sst_host_port(); return; }
        usleep(100000);
    }
    fprintf(stderr, "host start failed: %s\n", why); exit(2);
}
static uint8_t *out; static size_t out_n, out_cap;
static void frame_out(uint8_t type, const uint8_t *body, size_t n) {
    if (out_n + n + 5 > out_cap) { out_cap = (out_n + n + 5) * 2; out = realloc(out, out_cap); if (!out) exit(2); }
    uint32_t len = (uint32_t)n + 1;
    memcpy(out + out_n, &len, 4); out[out_n + 4] = type; memcpy(out + out_n + 5, body, n);
    out_n += n + 5;
}
static void flush_out(int fd) {
    const uint8_t *b = out; size_t n = out_n;
    while (n) { ssize_t w = send(fd, b, n, MSG_NOSIGNAL); if (w <= 0) { perror("teammate send"); exit(2); } b += w; n -= (size_t)w; }
    out_n = 0;
}
static size_t put_s(uint8_t *b, const char *s) { size_t n = strlen(s); b[0] = (uint8_t)n; memcpy(b + 1, s, n); return n + 1; }

// The world a long-running team builds up: every flag key the host caches and every chest identity
// it admits. Returns the teammate's socket after the host has processed all of it (PING/PONG).
static unsigned seeded_story, seeded_chests;
static int seed_world(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    if (connect(fd, (void *)&a, sizeof a)) { perror("teammate connect"); exit(2); }
    uint8_t b[200]; size_t n = 0;
    b[n++] = SST_PROTO & 255; b[n++] = SST_PROTO >> 8;
    n += put_s(b + n, "Zelda"); n += put_s(b + n, "coop"); n += put_s(b + n, "team");
    for (int i = 0; i < 16; i++) b[n++] = (uint8_t)(0x5a + i);
    frame_out(0x01, b, n);
    // Chests first: a quest receipt clears its story flag in the cache, and those are reserved anyway.
    static const uint16_t items[] = {2, 3, 4, 32, 33, 1, 94, 50, 28, 48, 161, 113};
    seeded_chests = 0;
    for (unsigned i = 0; i < SST_CHESTS; i++) {
        SstChestReward r = {.index = (uint16_t)i, .item = sst_chest_known_item(i)};
        for (unsigned j = 0; !sst_chest_valid(&r) && j < sizeof items / sizeof *items; j++) r.item = items[j];
        if (!sst_chest_valid(&r)) continue;
        uint8_t c[4] = {(uint8_t)i, (uint8_t)(i >> 8), (uint8_t)r.item, (uint8_t)(r.item >> 8)};
        frame_out(0x23, c, 4); seeded_chests++;
    }
    seeded_story = 0;
    for (unsigned k = 0; k < KEYS; k++) {
        unsigned kind = k >> 16, index = k & 0xffff;
        if (!kind && !sst_chest_quest_reserved(index) && !sst_chest_trial_reserved(index)) seeded_story++;
        uint8_t f[4] = {(uint8_t)kind, (uint8_t)index, (uint8_t)(index >> 8), 1};
        frame_out(0x20, f, 4);
        if (out_n > (1u << 20)) flush_out(fd);
    }
    uint8_t ping[4] = {1, 2, 3, 4}; frame_out(0x06, ping, 4);
    flush_out(fd);
    // Wait for the PONG: every frame before it has been applied to the host's cache.
    uint8_t rb[65536]; size_t have = 0; uint64_t until = sst_now_ms() + 30000;
    struct timeval tv = {0, 200000}; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    for (;;) {
        if (sst_now_ms() > until) { fprintf(stderr, "no PONG from the host\n"); exit(2); }
        ssize_t r = recv(fd, rb + have, sizeof rb - have, 0);
        if (r > 0) have += (size_t)r;
        size_t off = 0; bool pong = false;
        while (have - off >= 5) {
            uint32_t len; memcpy(&len, rb + off, 4);
            if (have - off < 4 + (size_t)len) break;
            if (rb[off + 4] == 0x07) pong = true;
            off += 4 + len;
        }
        memmove(rb, rb + off, have - off); have -= off;
        if (pong) return fd;
        if (have == sizeof rb) have = 0;
    }
}

static bool is_online(void) { return sst_net_diag().status == SST_ONLINE; }
static bool catchup_complete(void) { SstNetCatchup c = sst_net_diag().catchup; return !c.active && c.complete; }
static bool link_down(void) { return sst_net_diag().status != SST_ONLINE; }
static uint32_t prev_serial;
static bool reconnected_and_done(void) {
    SstNetDiag d = sst_net_diag();
    return d.status == SST_ONLINE && d.catchup.serial != prev_serial && d.catchup.complete;
}

int main(void) {
    setvbuf(stderr, NULL, _IONBF, 0);
    t0 = sst_now_ms();
    story_seen = calloc(65536, 1); flag_seen = calloc(KEYS, 1);
    if (!story_seen || !flag_seen) return 2;
    sst_notice_init(&notices);
    host_up();
    int zelda = seed_world();
    fprintf(stderr, "-- seeded %u story flags (%u keys) and %u chests in %llu ms\n", seeded_story, KEYS, seeded_chests,
            (unsigned long long)(sst_now_ms() - t0));

    SstConfig cfg = {.port = port, .auto_reconnect = true};
    snprintf(cfg.host, sizeof cfg.host, "127.0.0.1");
    snprintf(cfg.name, sizeof cfg.name, "Link");
    snprintf(cfg.room, sizeof cfg.room, "coop");
    snprintf(cfg.team, sizeof cfg.team, "team");

    fprintf(stderr, "-- late join in gameplay: maximal world\n");
    sst_net_start(&cfg);
    while (!is_online() && sst_now_ms() - t0 < 60000) { sample(); usleep(2000); }
    CHECK(is_online(), "never came online");
    uint64_t online_at = sst_now_ms();
    SstNetCatchup first = sst_net_diag().catchup;
    CHECK(first.serial == 1 && first.active && !first.marker, "serial %u active %d", first.serial, first.active);
    bool saw_progress = false, saw_pending = false; unsigned last_flags = 0; bool monotonic = true;
    uint64_t end = sst_now_ms() + 60000;
    while (!catchup_complete() && sst_now_ms() < end) {
        game_frame();
        SstNetCatchup c = sst_net_diag().catchup;
        if (c.active && c.flags && c.flags < KEYS) saw_progress = true;
        if (c.active && c.pending) saw_pending = true;
        if (c.flags < last_flags) monotonic = false;
        last_flags = c.flags;
    }
    frames_until(100, NULL);
    SstNetCatchup done = sst_net_diag().catchup;
    fprintf(stderr, "  catch-up: %u flags (%u story), %u chests, %u receipts, %llu ms; game consumed %u/%u/%u\n",
            done.flags, done.story_flags, done.chests, done.receipts, (unsigned long long)done.elapsed_ms,
            flags_consumed, story_consumed, chests_consumed);
    CHECK(done.complete && done.marker && !done.active && !done.aborted && !done.pending && done.serial == 1, "not complete");
    CHECK(saw_progress && saw_pending && monotonic, "progress %d pending %d monotonic %d", saw_progress, saw_pending, monotonic);
    CHECK(done.story_flags == seeded_story && story_consumed == seeded_story, "story %u consumed %u seeded %u",
          done.story_flags, story_consumed, seeded_story);
    CHECK(done.flags == flags_consumed && done.flags > KEYS - 65536, "flags %u consumed %u", done.flags, flags_consumed);
    CHECK(done.chests == seeded_chests && chests_consumed == seeded_chests, "chests %u consumed %u seeded %u",
          done.chests, chests_consumed, seeded_chests);
    CHECK(done.elapsed_ms >= SST_NOTICE_CATCHUP_SLOW_MS, "a maximal catch-up took only %llu ms", (unsigned long long)done.elapsed_ms);
    CHECK(count_kind(SST_NOTICE_CATCHING_UP, 0) == 1, "catching-up notices: %d", count_kind(SST_NOTICE_CATCHING_UP, 0));
    for (int i = 0; i < logged_n; i++)
        if (logged[i].kind == SST_NOTICE_CATCHING_UP)
            CHECK(logged[i].at - online_at >= SST_NOTICE_CATCHUP_SLOW_MS, "announced after %llu ms",
                  (unsigned long long)(logged[i].at - online_at));
    char want[SST_NOTICE_TEXT];
    snprintf(want, sizeof want, "Caught up (%u story flags, %u chests).", seeded_story, seeded_chests);
    CHECK(count_kind(SST_NOTICE_CAUGHT_UP, 0) == 1 && !strcmp(last_text(SST_NOTICE_CAUGHT_UP), want),
          "got \"%s\", want \"%s\"", last_text(SST_NOTICE_CAUGHT_UP), want);
    frames_until(SST_NOTICE_SHOW_MS + 200, NULL);
    CHECK(!sst_notice_pending(&notices), "notices still up after the caught-up toast");

    fprintf(stderr, "-- rejoin, then the host goes away mid catch-up\n");
    int before = logged_n;
    consumed_reset();
    sst_net_stop(); sst_net_start(&cfg);
    end = sst_now_ms() + 30000;
    while (!count_kind(SST_NOTICE_CATCHING_UP, before) && sst_now_ms() < end) game_frame();
    CHECK(count_kind(SST_NOTICE_CATCHING_UP, before) == 1, "no progress notice on the slow rejoin");
    SstNetCatchup mid = sst_net_diag().catchup;
    CHECK(mid.serial == 2 && mid.active, "serial %u active %d", mid.serial, mid.active);
    sst_host_stop(); close(zelda);
    CHECK(frames_until(5000, link_down), "the link never dropped");
    frames_until(200, NULL);
    SstNetCatchup cut = sst_net_diag().catchup;
    CHECK(cut.aborted && !cut.active && !cut.complete && cut.serial == 2, "aborted %d active %d complete %d",
          cut.aborted, cut.active, cut.complete);
    CHECK(count_kind(SST_NOTICE_CAUGHT_UP, before) == 0, "a cut catch-up reported caught up");
    CHECK(count_kind(SST_NOTICE_RECONNECTING, before) == 1, "no reconnecting notice");
    for (int i = 0; i < notices.count; i++)
        CHECK(notices.notices[i].kind != SST_NOTICE_CATCHING_UP, "progress notice survived the lost link");

    fprintf(stderr, "-- host back with an empty world: quick reconnect catch-up is silent\n");
    before = logged_n;
    prev_serial = cut.serial;
    host_up();
    CHECK(frames_until(20000, reconnected_and_done), "no reconnect catch-up");
    frames_until(SST_NOTICE_CATCHUP_SLOW_MS + 500, NULL);
    SstNetCatchup quick = sst_net_diag().catchup;
    fprintf(stderr, "  reconnect catch-up %u: %u flags, %u chests, %llu ms\n", quick.serial, quick.flags, quick.chests,
            (unsigned long long)quick.elapsed_ms);
    CHECK(quick.serial == 3 && quick.complete && !quick.flags && !quick.chests && !quick.story_flags, "stale counts");
    CHECK(count_kind(SST_NOTICE_CATCHING_UP, before) == 0 && count_kind(SST_NOTICE_CAUGHT_UP, before) == 0,
          "a quick catch-up was announced");
    CHECK(count_kind(SST_NOTICE_RECONNECTED, before) == 1, "no restored notice");

    sst_net_stop();
    sst_host_stop();
    free(story_seen); free(flag_seen); free(out);
    fprintf(stderr, "%s (%d notices)\n", failures ? "FAILED" : "catchup_net_test OK", logged_n);
    return failures ? 1 : 0;
}
