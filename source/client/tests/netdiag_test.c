// sst-netdiag.log (sst_netdiag.h): one line per transition, the 30 s RTT summary, rotation at 256 KiB,
// tolerated write failures and ring overflow, and a real client session that writes no names, room,
// team, host address or host-supplied text.
#include "../src/sst_net.h"
#include "../src/sst_netdiag.h"
#include <arpa/inet.h>
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define DIR "build/netdiag-test"
static char *slurp(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { char *empty = calloc(1, 1); assert(empty); return empty; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1); assert(b);
    assert(fread(b, 1, (size_t)n, f) == (size_t)n); b[n] = 0; fclose(f); return b;
}
static bool file_has(const char *path, const char *needle) {
    char *log = slurp(path); bool found = strstr(log, needle) != NULL; free(log); return found;
}
static int count(const char *hay, const char *needle) {
    int n = 0; for (const char *p = hay; (p = strstr(p, needle)); p += strlen(needle)) n++; return n;
}
static long file_size(const char *path) { struct stat st; return stat(path, &st) ? -1 : (long)st.st_size; }
static void fresh(const char *path) {
    char old[256]; snprintf(old, sizeof old, "%s.1", path); remove(path); remove(old);
    sst_netdiag_reset(); sst_netdiag_set_path(path);
}

static void transitions_once(void) {
    const char *path = DIR "/transitions.log"; fresh(path);
    SstNetDiagSnap s = {.status = SST_CONNECTING, .phase = SST_PHASE_RESOLVE, .auto_reconnect = true};
    for (int i = 0; i < 50; i++) sst_netdiag_note(&s, 100 + i); // a per-frame caller adds nothing
    assert(sst_netdiag_stats().recorded == 2);
    s.phase = SST_PHASE_TCP_CONNECT; s.attempts = 1;
    for (int i = 0; i < 5; i++) sst_netdiag_note(&s, 200);
    s.failure = SST_FAIL_CONNECT_REFUSED; s.failure_serial = 1;
    for (int i = 0; i < 5; i++) sst_netdiag_note(&s, 300);
    s.failure_serial = 2; sst_netdiag_note(&s, 310); // the same class again on the next attempt
    s.phase = SST_PHASE_BACKOFF; s.retry_in_s = 2; sst_netdiag_note(&s, 320);
    s.retry_in_s = 1; sst_netdiag_note(&s, 1320); // the countdown alone is no transition
    s.failure = SST_FAIL_REJECTED; s.reject = SST_NETDIAG_REJECT_FULL; s.failure_serial = 3; sst_netdiag_note(&s, 1400);
    // Online: roster and UDP changes, then the RTT summary every 30 s.
    s = (SstNetDiagSnap){.status = SST_ONLINE, .phase = SST_PHASE_ONLINE, .failure_serial = 3, .roster = 2,
                         .udp_state = 3};
    sst_netdiag_note(&s, 10000);
    sst_netdiag_rtt(20); sst_netdiag_rtt(40); sst_netdiag_rtt(30);
    sst_netdiag_note(&s, 39999);
    assert(!file_has(path, "rtt")); // nothing written yet either: no flush happened
    s.udp_state = 4; s.roster = 1;
    sst_netdiag_note(&s, 40000);
    sst_netdiag_note(&s, 40001);
    sst_netdiag_note(&s, 70000); // a window without replies says so
    s.status = SST_CONNECTING; s.phase = SST_PHASE_BACKOFF; s.roster = 0; s.udp_state = 0;
    sst_netdiag_note(&s, 70100);
    sst_netdiag_rtt(999); // offline samples never form a summary
    s.status = SST_ONLINE; s.phase = SST_PHASE_ONLINE; sst_netdiag_note(&s, 80000); sst_netdiag_note(&s, 109999);
    // Not due: under a second since the last flush and far from half a ring.
    assert(sst_netdiag_flush(1000, true));
    unsigned recorded = sst_netdiag_stats().recorded;
    sst_netdiag_event("probe line");
    assert(sst_netdiag_flush(1500, false) && !file_has(path, "probe line"));
    assert(sst_netdiag_flush(2000, false) && file_has(path, "probe line"));
    char *log = slurp(path);
    struct { const char *text; int n; } expect[] = {
        {"status: connecting\n", 2}, {"phase: resolving address\n", 1}, {"phase: TCP connect (attempt 1)\n", 1},
        {"phase: waiting to retry (reconnect in 2 s)\n", 1}, {"failure: rejected by host (session full), retrying\n", 1},
        {"status: online\n", 2}, {"phase: online\n", 2}, {"udp: probing\n", 1}, {"udp: active\n", 1}, {"udp: off\n", 1},
        {"roster: 2 remote players\n", 1}, {"roster: 1 remote player\n", 1}, {"roster: 0 remote players\n", 1},
        {"rtt last 30 s: 3 samples, min 20 avg 30 max 40 ms\n", 1}, {"rtt last 30 s: no replies\n", 1},
    };
    for (size_t i = 0; i < sizeof expect / sizeof *expect; i++)
        if (count(log, expect[i].text) != expect[i].n) { fprintf(stderr, "%s---\nwant %dx: %s", log, expect[i].n, expect[i].text); assert(0); }
    assert(count(log, "failure: connect refused\n") == 2);
    assert(count(log, "rtt last") == 2 && count(log, "phase: waiting to retry") == 2);
    assert(count(log, "\n") == (int)recorded + 1 && sst_netdiag_stats().written == recorded + 1);
    // Every line starts with a UTC stamp.
    for (const char *line = log; *line; line = strchr(line, '\n') + 1) assert(line[4] == '-' && line[19] == 'Z');
    free(log);
}

static void write_failure_and_overflow(void) {
    const char *path = DIR "/failure.log"; fresh(path);
    sst_netdiag_set_path(DIR "/missing-folder/x.log");
    for (int i = 0; i < 3; i++) sst_netdiag_event("lost %d", i);
    assert(!sst_netdiag_flush(1, true)); // fails, drops, never retries the same lines
    assert(sst_netdiag_stats().dropped_write == 3);
    assert(sst_netdiag_flush(2, true)); // nothing pending
    sst_netdiag_set_path(path);
    // Overflow the ring without a flush: the oldest lines go, the count is reported.
    for (int i = 0; i < SST_NETDIAG_LINES + 10; i++) sst_netdiag_event("line %d", i);
    assert(sst_netdiag_stats().dropped_ring == 10);
    assert(sst_netdiag_flush(3, true));
    char *log = slurp(path);
    assert(strstr(log, " 13 earlier lines dropped\n") && !strstr(log, "lost ") && !strstr(log, " line 9\n"));
    assert(strstr(log, " line 10\n") && strstr(log, " line 137\n"));
    free(log);
    sst_netdiag_event("after");
    assert(sst_netdiag_flush(4, true));
    log = slurp(path); assert(count(log, "dropped") == 1 && strstr(log, " after\n")); free(log);
    // Disabled ("" path) discards quietly.
    sst_netdiag_set_path("");
    sst_netdiag_event("discarded"); assert(sst_netdiag_flush(5, true));
    log = slurp(path); assert(!strstr(log, "discarded")); free(log);
}

static void rotation(void) {
    const char *path = DIR "/rotate.log"; fresh(path);
    FILE *f = fopen(DIR "/rotate.log.1", "wb"); assert(f); fputs("stale\n", f); fclose(f);
    f = fopen(path, "wb"); assert(f);
    long filled = SST_NETDIAG_ROTATE_BYTES - 40;
    for (long i = 0; i < filled; i++) fputc(i % 64 == 63 ? '\n' : 'x', f);
    fclose(f);
    sst_netdiag_event("fits");
    assert(sst_netdiag_flush(1, true) && file_size(path) > filled && file_size(path) <= (long)SST_NETDIAG_ROTATE_BYTES);
    assert(!sst_netdiag_stats().rotations);
    sst_netdiag_event("rotates now");
    assert(sst_netdiag_flush(2, true) && sst_netdiag_stats().rotations == 1);
    char *old = slurp(DIR "/rotate.log.1"), *now = slurp(path);
    assert(!strstr(old, "stale") && strstr(old, " fits\n") && !strstr(old, "rotates now"));
    assert(strstr(now, " rotates now\n") && file_size(path) < 200);
    free(old); free(now);
}

// ---- a real session against a loopback host
static int listener;
static atomic_int step;
#define NAME "LinkPrivateName"
#define ROOM "K7QM2P"
#define TEAM "TeamSecretSquad"
#define PEER "Hylia Knight"
static void exact(int fd, void *out, size_t n) {
    unsigned char *p = out;
    while (n) { ssize_t got = recv(fd, p, n, 0); assert(got > 0); p += got; n -= (size_t)got; }
}
static void read_frame(int fd, unsigned char *type) {
    unsigned n; unsigned char body[512];
    exact(fd, &n, 4); assert(n && n <= sizeof body); exact(fd, type, 1); if (n > 1) exact(fd, body, n - 1);
}
static void send_frame(int fd, unsigned char type, const unsigned char *body, unsigned n) {
    unsigned char b[300]; unsigned len = n + 1; assert(n + 5 <= sizeof b);
    memcpy(b, &len, 4); b[4] = type; memcpy(b + 5, body, n);
    assert(send(fd, b, n + 5, MSG_NOSIGNAL) == (ssize_t)n + 5);
}
static unsigned put_str(unsigned char *b, const char *s) { unsigned n = (unsigned)strlen(s); b[0] = (unsigned char)n; memcpy(b + 1, s, n); return n + 1; }
static void wait_step(int target) { while (atomic_load(&step) < target) usleep(1000); }
static void *host(void *unused) {
    (void)unused;
    int fd = accept(listener, NULL, NULL); assert(fd >= 0);
    unsigned char type, b[256]; unsigned n = 0;
    read_frame(fd, &type); assert(type == 0x01);
    b[n++] = 1; b[n++] = 0; b[n++] = 1;                                  // WELCOME: id 1, one player
    b[n++] = 2; b[n++] = 0; n += put_str(b + n, PEER); n += put_str(b + n, TEAM); n += put_str(b + n, "F000"); b[n++] = 0;
    send_frame(fd, 0x02, b, n);
    usleep(350000);
    n = 0; b[n++] = 3; b[n++] = 0; n += put_str(b + n, "Zelda Secret"); n += put_str(b + n, TEAM);
    send_frame(fd, 0x03, b, n);                                          // JOIN: two remote players
    usleep(350000);
    b[0] = 3; b[1] = 0; send_frame(fd, 0x04, b, 2);                      // LEAVE: one again
    usleep(350000);
    atomic_store(&step, 1); wait_step(2);
    close(fd);                                                           // connection closed, retry
    fd = accept(listener, NULL, NULL); assert(fd >= 0);
    read_frame(fd, &type); assert(type == 0x01);
    n = put_str(b, "Session full: " PEER " at 203.0.113.9 is hosting");
    send_frame(fd, 0x05, b, n);
    while (recv(fd, b, sizeof b, 0) > 0) {}
    close(fd);
    return NULL;
}
static void real_session(void) {
    const char *path = DIR "/session.log"; fresh(path);
    listener = socket(AF_INET, SOCK_STREAM, 0); assert(listener >= 0);
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(!bind(listener, (void *)&address, sizeof address) && !listen(listener, 2));
    socklen_t size = sizeof address; assert(!getsockname(listener, (void *)&address, &size));
    pthread_t thread; assert(!pthread_create(&thread, NULL, host, NULL));
    SstConfig config = {.host = "127.0.0.1", .port = ntohs(address.sin_port), .name = NAME, .room = ROOM, .team = TEAM,
                        .auto_reconnect = true};
    sst_net_start(&config);
    wait_step(1);
    assert(sst_net_status(NULL, 0) == SST_ONLINE);
    atomic_store(&step, 2);
    uint64_t until = sst_now_ms() + 8000;
    while (!sst_net_diag().session_full && sst_now_ms() < until) usleep(5000);
    assert(sst_net_diag().session_full);
    usleep(150000);
    sst_net_stop(); // the network thread writes its last lines before it exits
    pthread_join(thread, NULL); close(listener);
    char *log = slurp(path);
    const char *secret[] = {"127.0.0.1", "203.0.113", NAME, ROOM, TEAM, PEER, "Hylia", "Zelda", "Session full", "hosting", "F000"};
    for (size_t i = 0; i < sizeof secret / sizeof *secret; i++)
        if (strstr(log, secret[i])) { fprintf(stderr, "%s---\nleaked: %s\n", log, secret[i]); assert(0); }
    char join[96]; snprintf(join, sizeof join, "join: protocol %d, host set, port %u, UDP off, reconnect on\n", SST_PROTO, config.port);
    struct { const char *text; int n; } expect[] = {
        {join, 1}, {"status: online\n", 1}, {"phase: protocol handshake\n", 2}, {"phase: TCP connect (attempt 1)\n", 1},
        {"phase: TCP connect (attempt 2)\n", 1}, {"roster: 1 remote player\n", 2}, {"roster: 2 remote players\n", 1},
        {"roster: 0 remote players\n", 1}, {"failure: connection closed\n", 1},
        {"failure: rejected by host (session full), retrying\n", 1}, {"phase: waiting to retry (reconnect in 1 s)\n", 1},
        {"networking stopped\n", 1}, {"status: offline\n", 1},
    };
    for (size_t i = 0; i < sizeof expect / sizeof *expect; i++)
        if (count(log, expect[i].text) != expect[i].n) { fprintf(stderr, "%s---\nwant %dx: %s", log, expect[i].n, expect[i].text); assert(0); }
    assert(!strstr(log, "udp: ") && !sst_netdiag_stats().dropped_write);
    free(log);
}

int main(void) {
    mkdir("build", 0755); mkdir(DIR, 0755);
    transitions_once();
    write_failure_and_overflow();
    rotation();
    real_session();
    sst_netdiag_reset();
    puts("netdiag: transitions once, RTT summary, flush pacing, write failure, ring overflow, rotation, private session PASS");
}
