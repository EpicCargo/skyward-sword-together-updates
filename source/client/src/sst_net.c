// Skyward Sword Together network client. See sst_net.h and docs/protocol.md.
#include "sst_net.h"
#include "sst_socket.h"
#include "sst_enemy_motion.h"
#include "sst_enemy_anim.h"
#include "sst_world.h"
#include "sst_udp.h"
#include "sst_props.h"
#include "sst_pickup.h"
#include "sst_debug.h"
#include "sst_rig.h"
#include "sst_netdiag.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stddef.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum {
    T_HELLO = 0x01, T_WELCOME = 0x02, T_PLAYER_JOIN = 0x03, T_PLAYER_LEAVE = 0x04, T_ERROR = 0x05,
    T_PING = 0x06, T_PONG = 0x07, T_SCENE = 0x10, T_POSE = 0x11, T_SKEL = 0x12, T_FLAG = 0x20, T_WORLD_REQUEST = 0x21,
    T_RESYNC = 0x22, T_CHEST = 0x23, T_WORLD_DONE = 0x24, T_ENEMY = 0x30, T_MOTION = 0x31, T_PROP = 0x32,
    T_PICKUP = 0x33, T_PROPS_ALL = 0x34, T_ANIM = SST_ANIM_TYPE, T_PROP_EVENT = 0x36,
};
#define MAX_FRAME 65536
#define FLAG_QUEUE 4096
#define FLAG_SLOTS (FLAG_QUEUE * 2)

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_t thread;
static atomic_bool running;
static SstConfig cfg;
static atomic_int status = SST_OFFLINE;
static atomic_uint generation;
static char last_error[160];
static uint16_t my_id;
static uint8_t session[16];
static SstSocket sock = SST_INVALID_SOCKET;
static SstSocket udp_sock = SST_INVALID_SOCKET;
static uint8_t udp_token[16];
static uint32_t udp_tx_seq, udp_rx_seq, udp_ack_seq, udp_cookie, udp_scene, udp_probe;
static unsigned udp_drop_mine, udp_drop_peer, udp_drop_epoch, udp_drop_area; // diagnostics (SST_TRACE)
static uint64_t udp_ack_at, udp_probe_at;
static uint64_t udp_probe_times[4];
static bool udp_offered, udp_active, udp_probe_pending;
static unsigned udp_sent, udp_received, udp_fallbacks;
static SstUdpBudget udp_budget;
typedef struct { uint8_t type, n; uint32_t updated; uint64_t key; uint8_t body[128]; } Live;
static Live udp_out[SST_ENEMIES + 1]; // one pose + the bridge's bounded actor set, never offline
static unsigned udp_out_n;
static unsigned udp_cursor;
static uint64_t udp_pose_at, udp_motion_spill_at;
static SstPlayer players[SST_MAX_PLAYERS];
static uint32_t presence_serial;
static bool have_scene;
static SstScene my_scene;

// outgoing reliable flags (kept until written to a live socket) and incoming flags
typedef struct { uint8_t kind, value; uint16_t index, from; } Flag;
static Flag out_flags[FLAG_QUEUE], in_flags[FLAG_QUEUE];
static int out_n, in_n;
// Incoming flags beyond FLAG_QUEUE distinct pending keys: a host replays its whole cache (up to
// 16 x 65536 keys) on every WORLD_REQUEST, including while the game cannot drain (a joiner on the
// title screen). A lazily allocated dense map over the wire key space holds the excess, so a replay
// is never truncated (which forced a recovery round trip that could overflow again). Freed when
// drained. Guarded by mu.
#define FLAG_KEYS (16u * 65536u)
typedef struct { uint8_t value[FLAG_KEYS]; uint16_t from[FLAG_KEYS]; uint64_t dirty[FLAG_KEYS / 64]; } FlagSpill;
static FlagSpill *in_spill;
static unsigned in_spill_n, in_spill_cursor;
// A repeated snapshot occupies one entry per logical flag, rather than one per packet.
static uint16_t out_flag_slots[FLAG_SLOTS], in_flag_slots[FLAG_SLOTS];
static bool recovery_needed;
static uint64_t recovery_at;
static unsigned queue_recoveries;
static SstEnemyEvent in_enemies[512];
static int enemy_n;
static SstEnemyMotion in_motion[512];
static int motion_n;
static SstEnemyAnim in_anim[512];
static int anim_n;
// Pending MOTION/ANIM coalescing index: (from, key) bucket -> queue index + 1, area checked on use.
// A queue only grows by appending an identity no entry matches, and every reset sets its count to 0,
// so the index re-syncs itself whenever its count differs. Entries are unique per (from, key, area),
// which makes a lookup the same slot the old first-match scan found, and a miss authoritative.
#define PENDING_INDEX 1024u // two buckets per queue entry: never full
typedef struct { uint16_t at[PENDING_INDEX]; int n; } PendingIndex;
static PendingIndex motion_index, anim_index;
_Static_assert(sizeof(((SstEnemyMotion *)0)->from) == 2 && sizeof(((SstEnemyMotion *)0)->key) == 8, "MOTION identity");
_Static_assert(sizeof(((SstEnemyAnim *)0)->from) == 2 && sizeof(((SstEnemyAnim *)0)->key) == 8, "ANIM identity");
typedef struct { const void *items; size_t size, from, key, scene; } PendingQueue;
#define PENDING_QUEUE(arr, T) ((PendingQueue){arr, sizeof(T), offsetof(T, from), offsetof(T, key), offsetof(T, scene)})
static unsigned pending_bucket(uint16_t from, uint64_t key) {
    return (unsigned)(((key ^ (uint64_t)from << 48) * 0x9e3779b97f4a7c15ull) >> 54) & (PENDING_INDEX - 1);
}
static bool pending_is(const PendingQueue *q, int i, uint16_t from, uint64_t key, const SstScene *scene) {
    const uint8_t *e = (const uint8_t *)q->items + (size_t)i * q->size;
    uint16_t f; uint64_t k;
    memcpy(&f, e + q->from, sizeof f); memcpy(&k, e + q->key, sizeof k);
    return f == from && k == key && sst_world_same_area((const SstScene *)(const void *)(e + q->scene), scene);
}
static int pending_probe(const PendingIndex *ix, const PendingQueue *q, uint16_t from, uint64_t key,
                         const SstScene *scene, unsigned *empty) {
    for (unsigned b = pending_bucket(from, key);; b = (b + 1) & (PENDING_INDEX - 1)) {
        unsigned h = ix->at[b];
        if (!h) { if (empty) *empty = b; return -1; }
        if (pending_is(q, (int)h - 1, from, key, scene)) return (int)h - 1;
    }
}
static void pending_add(PendingIndex *ix, const PendingQueue *q, int i) {
    const uint8_t *e = (const uint8_t *)q->items + (size_t)i * q->size;
    uint16_t f; uint64_t k; unsigned empty = 0;
    memcpy(&f, e + q->from, sizeof f); memcpy(&k, e + q->key, sizeof k);
    // Keep the first of any duplicates (only a test can write those), as the scan did.
    if (pending_probe(ix, q, f, k, (const SstScene *)(const void *)(e + q->scene), &empty) < 0)
        ix->at[empty] = (uint16_t)(i + 1);
}
// Queue index of the entry for (from, key, area), or count when there is none.
static int pending_find(PendingIndex *ix, const PendingQueue *q, int count, uint16_t from, uint64_t key,
                        const SstScene *scene) {
    if (ix->n > count) { memset(ix->at, 0, sizeof ix->at); ix->n = 0; }
    for (; ix->n < count; ix->n++) pending_add(ix, q, ix->n);
    int i = pending_probe(ix, q, from, key, scene, NULL);
    return i < 0 ? count : i;
}
static void pending_appended(PendingIndex *ix, const PendingQueue *q, int count) {
    for (; ix->n < count; ix->n++) pending_add(ix, q, ix->n);
}
#define PROP_QUEUE 128
#define PROP_POSE_TICKS 45 // 1.5 s of the 30 Hz pose source; tolerate TCP/UDP reordering
static SstProp in_props[PROP_QUEUE];
static int prop_n;
// Optional0x36 lifecycle events, kept apart so legacy prop consumers never see new phases.
#define PROP_EVENT_QUEUE 64
static SstProp in_prop_events[PROP_EVENT_QUEUE];
static int prop_event_n;
static uint64_t prop_rate_at;
static unsigned prop_carries, prop_places;
#define PICKUP_QUEUE 256
static SstPickupCommit in_pickups[PICKUP_QUEUE];
static unsigned pickup_n;
// Host refusals of this client's own claims (direction 3). One claim is in flight at a time, so a
// small queue suffices; an overflow only falls back to the bridge's bounded retries.
#define PICKUP_REFUSAL_QUEUE 16
static SstPickup in_refusals[PICKUP_REFUSAL_QUEUE];
static unsigned refusal_n;
static SstChestReward in_chests[SST_CHESTS];
static int chest_n;
static bool world_request;
static uint32_t refresh_serial, refresh_active, refresh_done;
// Handshake catch-up progress (SstNetCatchup). Its token comes from refresh_serial, so it never
// equals a tracked refresh token; a later tagged request supersedes it at the host (which then
// acknowledges only the newest token and restarts its flag pass), so the catch-up follows that
// token. Distinct keys make the restarted pass count once. Guarded by mu.
static SstNetCatchup catchup;
static uint32_t catchup_token;
static uint64_t catchup_at, flags_polled_at; // flags_polled_at: the game consumer's last sst_net_poll_flags
static uint64_t catchup_flag_seen[FLAG_KEYS / 64];
static uint64_t catchup_chest_seen[(SST_CHESTS + 63) / 64];
static bool ping_pending, have_rtt;
static uint32_t ping_token;
// Area-entry barrier: a PING queued just before each SCENE, including the one re-sent after a
// handshake. Until its PONG, the host has not processed that SCENE, so PICKUP receipts for the
// area we entered may name an incarnation that ended meanwhile (a stalled link withheld them, or
// the host broadcast them to the new connection just before the area emptied); the host replays
// the current incarnation's receipts as snapshots right after the SCENE.
static bool scene_barrier;
static uint32_t scene_barrier_token, scene_barrier_serial;
static uint64_t ping_sent_at, packet_at;
static unsigned round_trip_ms;
static atomic_int phase = SST_PHASE_IDLE;
static SstNetFailure failure;
static unsigned attempts, consecutive_failures, handshakes;
static uint64_t retry_at, handshake_at;
static unsigned connect_timeout_ms = 5000, handshake_timeout_ms = 10000;
static unsigned udp_probes_sent, udp_probes_acked;
static bool udp_probe_acked[4];
static unsigned enemy_rx_n, motion_rx_n;
// Sticky enemy-motion ownership: whoever's motion this client most recently sent or accepted
// in its area (see SST_MOTION_INCUMBENT_MS). Guarded by mu.
static uint16_t motion_incumbent; static uint64_t motion_incumbent_at; static SstScene motion_incumbent_scene;
// Join window (sst_motion_join_listening): a newly eligible client listens SST_MOTION_JOIN_MS before
// electing itself. Truly alone, it owns at once; with unposed teammates in the area it waits, so the
// lowest ID wins when players join together (sst_motion_join_owner). The game skips the election
// during a pause or cutscene, so the window does not re-arm then; the network thread keeps noting the
// incumbent's MOTION meanwhile, so the returning client still defers (motion_starve_test.py).
static uint64_t motion_eligible_since; static SstScene motion_eligible_scene;
static void note_motion_incumbent(uint16_t id, const SstScene *scene, uint64_t now) {
    if (!id || !scene) return;
    motion_incumbent = id; motion_incumbent_at = now; motion_incumbent_scene = *scene;
}
// Caller holds mu. The incumbent still inside its SST_MOTION_INCUMBENT_MS window in this area, or 0.
static uint16_t live_motion_incumbent(const SstScene *scene, uint64_t now_ms) {
    return scene && motion_incumbent_at && motion_incumbent_at <= now_ms + SST_MOTION_FUTURE_MS &&
        (motion_incumbent_at > now_ms || now_ms - motion_incumbent_at <= SST_MOTION_INCUMBENT_MS) &&
        sst_world_same_area(&motion_incumbent_scene, scene) ? motion_incumbent : 0;
}
static uint64_t enemy_rx_at, motion_rx_at;
static bool rejected_retry; // transient host rejection: end this connection, keep retrying
// A frame could not be queued (allocation failure). Like every other socket-class failure this
// ends the connection: a reconnect resends cached progress, and failure is never left set while
// ONLINE (sst_notice treats that as a teardown). Guarded by mu.
static bool send_queue_failed;

// send buffer: written by any thread, drained by the network thread
static uint8_t *sendbuf;
static size_t send_len, send_cap;

uint64_t sst_now_ms(void) {
#ifdef _WIN32
    return GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

// ---- sst-netdiag.log (sst_netdiag.h): one line per state transition, never names or addresses.
static unsigned failure_serial; // advances with every failure, so a repeated class is logged again. Guarded by mu.
// Caller holds mu.
static void netdiag_note_locked(void) {
    uint64_t now = sst_now_ms();
    SstNetDiagSnap s = {.status = (uint8_t)status, .phase = (uint8_t)phase, .failure = (uint8_t)failure,
                        .auto_reconnect = cfg.auto_reconnect, .failure_serial = failure_serial, .attempts = attempts};
    s.udp_state = (uint8_t)sst_udp_state(cfg.use_udp, status == SST_ONLINE,
                                         handshakes && now >= handshake_at ? now - handshake_at : 0,
                                         udp_offered, udp_active, udp_probes_sent, udp_probes_acked);
    // Classified here so the host's free text never reaches the file.
    if (failure == SST_FAIL_REJECTED)
        s.reject = !strncmp(last_error, "Session full", 12) ? SST_NETDIAG_REJECT_FULL
                 : strstr(last_error, "protocol") ? SST_NETDIAG_REJECT_PROTOCOL : SST_NETDIAG_REJECT_OTHER;
    if (phase == SST_PHASE_BACKOFF && retry_at > now) s.retry_in_s = (unsigned)((retry_at - now + 999) / 1000);
    for (int i = 0; i < SST_MAX_PLAYERS; i++) s.roster += players[i].active;
    sst_netdiag_note(&s, now);
}
static void netdiag_note(void) { pthread_mutex_lock(&mu); netdiag_note_locked(); pthread_mutex_unlock(&mu); }
// Network thread: notice slow transitions (UDP, roster, RTT window) and append pending lines.
static void netdiag_poll(uint64_t now) {
    static uint64_t at;
    if (now - at < 100) return;
    at = now; netdiag_note(); sst_netdiag_flush(now, false);
}

static void set_error(SstNetFailure kind, const char *fmt, ...) {
    pthread_mutex_lock(&mu);
    va_list ap; va_start(ap, fmt);
    vsnprintf(last_error, sizeof last_error, fmt, ap);
    va_end(ap);
    // Reasons and host names can be any UTF-8: a cut at the buffer size keeps whole characters.
    last_error[sst_utf8_prefix(last_error, sizeof last_error - 1)] = 0;
    failure = kind; failure_serial++;
    netdiag_note_locked();
    pthread_mutex_unlock(&mu);
    // Exportable ring: omit endpoint, room, player name and received free text.
    sst_debug_log(SST_DBG_NET,"connection failure class %u",(unsigned)kind);
}
static SstNetFailure connect_failure(int code) {
    switch(code) {
    case ECONNREFUSED:return SST_FAIL_CONNECT_REFUSED;
    case ENETUNREACH:case EHOSTUNREACH:return SST_FAIL_CONNECT_UNREACHABLE;
    case ETIMEDOUT:return SST_FAIL_CONNECT_TIMEOUT;
    default:return SST_FAIL_CONNECT_OTHER;
    }
}
static unsigned env_ms(const char *name,unsigned fallback) {
    const char *value=getenv(name);if(!value || !*value)return fallback;
    char *end;errno=0;long ms=strtol(value,&end,10);
    return !errno && end!=value && !*end && ms>=500 && ms<=60000?(unsigned)ms:fallback;
}

// ---- encoding
typedef struct { uint8_t b[512]; size_t n; } Buf;
static void put8(Buf *b, uint8_t v) { if (b->n < sizeof b->b) b->b[b->n++] = v; }
static void put16(Buf *b, uint16_t v) { put8(b, v & 0xff); put8(b, v >> 8); }
static void put32(Buf *b, uint32_t v) { put16(b, v & 0xffff); put16(b, v >> 16); }
static void putf(Buf *b, float f) { uint32_t v; memcpy(&v, &f, 4); put32(b, v); }
static void putstr(Buf *b, const char *s) {
    size_t n = sst_utf8_prefix(s, 255);
    put8(b, (uint8_t)n);
    for (size_t i = 0; i < n; i++) put8(b, (uint8_t)s[i]);
}

typedef struct { const uint8_t *p; size_t n, o; bool bad; } Rd;
static uint8_t get8(Rd *r) { if (r->o + 1 > r->n) { r->bad = true; return 0; } return r->p[r->o++]; }
static uint16_t get16(Rd *r) { uint16_t lo = get8(r); return lo | (uint16_t)get8(r) << 8; }
static uint32_t get32(Rd *r) { uint32_t lo = get16(r); return lo | (uint32_t)get16(r) << 16; }
static float getf(Rd *r) { uint32_t v = get32(r); float f; memcpy(&f, &v, 4); return f; }
static void getstr(Rd *r, char *out, size_t cap) {
    size_t n = get8(r), k = 0;
    for (size_t i = 0; i < n; i++) { uint8_t c = get8(r); if (k + 1 < cap) out[k++] = (char)c; }
    out[k] = 0;
    out[sst_utf8_prefix(out, k)] = 0; // a cut (or an older peer's cut) never ends mid-character
}

// Queue a frame for the network thread. Caller holds mu.
static bool queue_bytes(uint8_t type, const uint8_t *bytes, size_t count) {
    if((!bytes && count) || count>65535 || send_len>(4u<<20)-5-count)return false;
    size_t need = send_len + 5 + count;
    if (need > send_cap) {
        size_t capacity=need*2;
        uint8_t *next=realloc(sendbuf,capacity);
        if(!next) {
            // Caller owns mu: never recurse through set_error or discard queued bytes.
            failure=SST_FAIL_SOCKET; failure_serial++; send_queue_failed=true;
            snprintf(last_error,sizeof last_error,"Network send queue allocation failed");
            sst_debug_log(SST_DBG_NET,"send queue allocation failed; existing bytes retained");
            return false;
        }
        send_cap=capacity;sendbuf=next;
    }
    uint32_t len = (uint32_t)count + 1;
    memcpy(sendbuf + send_len, &len, 4);
    sendbuf[send_len + 4] = type;
    if (count) memcpy(sendbuf + send_len + 5, bytes, count);
    send_len = need;
    return true;
}
static bool queue_frame(uint8_t type, const Buf *body) {
    return body && body->n <= sizeof body->b && queue_bytes(type, body->b, body->n);
}

// (type, key) -> udp_out index + 1. Only a hint, checked against udp_out on every use: an entry's
// (type, key) is unique (queue_live adds one only when none matches), so a verified hint is the match
// the full scan would find, and a miss scans as before.
#define UDP_HINTS 1024u
#define UDP_HINT_PROBES 4u
static uint16_t udp_hint[UDP_HINTS];
static unsigned udp_hint_bucket(uint8_t type, uint64_t key) {
    return (unsigned)(((key ^ (uint64_t)type << 56) * 0x9e3779b97f4a7c15ull) >> 54) & (UDP_HINTS - 1);
}
static int udp_hinted(uint8_t type, uint64_t key) {
    unsigned b=udp_hint_bucket(type,key);
    for (unsigned p=0;p<UDP_HINT_PROBES;p++) {
        unsigned h=udp_hint[(b+p)&(UDP_HINTS-1)];
        if (h && h<=SST_ENEMIES+1 && udp_out[h-1].type==type && udp_out[h-1].key==key) return (int)h-1;
    }
    return -1;
}
static void udp_remember(uint8_t type, uint64_t key, unsigned slot) {
    unsigned b=udp_hint_bucket(type,key), victim=b;
    for (unsigned p=0;p<UDP_HINT_PROBES;p++) {
        unsigned at=(b+p)&(UDP_HINTS-1), h=udp_hint[at];
        if (h==slot+1) return;
        if (!h || h>SST_ENEMIES+1 || !udp_out[h-1].type) { victim=at; break; } // free or sent entry
    }
    udp_hint[victim]=(uint16_t)(slot+1);
}
static unsigned udp_live_epoch; // bumped whenever the live queue is discarded
static void udp_clear_live(void) {
    memset(udp_out,0,sizeof udp_out); udp_out_n=0; udp_cursor=0;
    memset(udp_hint,0,sizeof udp_hint);
    udp_live_epoch++;
}
static void udp_scene_request(void) {
    udp_scene=0; udp_clear_live();
    if (!++udp_cookie) ++udp_cookie;
    if (cfg.use_udp) { Buf b={0}; put32(&b,udp_cookie); queue_frame(SST_UDP_SCENE,&b); }
}
static void udp_ready(bool ready) {
    if (udp_active && !ready) udp_fallbacks++;
    if (udp_active!=ready && getenv("SST_TRACE")) fprintf(stderr,"[sst] Movement transport: %s\n",ready ? "UDP" : "TCP fallback");
    if(udp_active!=ready)sst_debug_log(SST_DBG_NET,"movement transport: %s",ready?"UDP":"TCP fallback");
    udp_active=ready;
    Buf b={0}; put32(&b,ready ? udp_probe : 0); queue_frame(SST_UDP_READY,&b);
}
// Caller holds mu. Only the network thread touches the datagram socket.
static void queue_live(uint8_t type, const Buf *body, uint64_t key) {
    if (!udp_active || !udp_scene) { queue_frame(type,body); return; }
    unsigned slot=SST_ENEMIES+1;
    unsigned motions=0; // only read for a new entry, which always takes the full scan
    int known=udp_hinted(type,key);
    if (known>=0) slot=(unsigned)known;
    else
        for (unsigned i=0;i<SST_ENEMIES+1;i++) {
            motions+=udp_out[i].type==T_MOTION;
            if (!udp_out[i].type && slot==SST_ENEMIES+1) slot=i;
            if (udp_out[i].type==type && udp_out[i].key==key) { slot=i; break; }
        }
    if (slot>=SST_ENEMIES+1 || body->n>sizeof udp_out[slot].body) return;
    Live *live=&udp_out[slot];
    if (!live->type && type==T_MOTION && motions>=SST_ENEMIES) return; // reserve the avatar's slot
    if (!live->type) { udp_out_n++; udp_remember(type,key,slot); }
    live->type=type; live->key=key; live->n=(uint8_t)body->n; live->updated=(uint32_t)sst_now_ms();
    memcpy(live->body,body->b,body->n);
}
// udp_tick decides and packs datagrams under mu but sends them after releasing it, so the game
// thread never waits on sendto(). Network thread only (it alone touches udp_sock and the outbox).
typedef struct { uint8_t bytes[SST_UDP_MAX]; size_t n; int slot; Live entry; } UdpOutgoing;
static UdpOutgoing udp_outbox[SST_ENEMIES + 2]; // every live entry plus a probe
static unsigned udp_outbox_n;
static int udp_motion_order[SST_ENEMIES + 1]; // motion sends in order: outbox index, or -1 for a TCP spill
static unsigned udp_motion_slot[SST_ENEMIES + 1], udp_motion_order_n;
// Caller holds mu. Packs now (sequence numbers in send order); slot -1 is a probe.
static bool udp_write(uint8_t type, const uint8_t *body, size_t size, int slot) {
    if (udp_outbox_n >= sizeof udp_outbox / sizeof *udp_outbox) return false;
    UdpOutgoing *o=&udp_outbox[udp_outbox_n];
    o->n=sst_udp_pack(o->bytes,udp_token,++udp_tx_seq,type,body,size);
    o->slot=slot;
    if (slot>=0) o->entry=udp_out[slot];
    udp_outbox_n++;
    return true;
}
static void udp_tick_locked(uint64_t now);
static void udp_tick(uint64_t now) {
    pthread_mutex_lock(&mu);
    udp_outbox_n=0; udp_motion_order_n=0;
    unsigned epoch=udp_live_epoch, cursor0=udp_cursor;
    uint64_t pose_at0=udp_pose_at, spill_at0=udp_motion_spill_at;
    udp_tick_locked(now);
    unsigned staged=udp_outbox_n;
    SstSocket fd=udp_sock;
    pthread_mutex_unlock(&mu);
    if (!staged) return;
    bool ok[sizeof udp_outbox / sizeof *udp_outbox];
    unsigned failed=0;
    for (unsigned i=0;i<staged;i++) {
        ok[i]=sst_socket_send(fd,udp_outbox[i].bytes,udp_outbox[i].n)==(ptrdiff_t)udp_outbox[i].n;
        failed+=!ok[i];
    }
    pthread_mutex_lock(&mu);
    udp_sent+=staged-failed;
    if (failed && epoch==udp_live_epoch) {
        // As if the failed datagrams had never left: the entry stays queued (unless a newer sample for
        // the same actor took its place meanwhile) and the cursor and pose/spill clocks follow real sends.
        bool pose_failed=false, motion_ok=false;
        for (unsigned i=0;i<staged;i++) {
            const UdpOutgoing *o=&udp_outbox[i];
            if (o->slot<0) continue;
            if (ok[i]) { if (o->entry.type==T_MOTION) motion_ok=true; continue; }
            if (o->entry.type==T_POSE) pose_failed=true;
            Live *live=&udp_out[o->slot];
            bool newer=udp_hinted(o->entry.type,o->entry.key)>=0;
            for (unsigned j=0;j<SST_ENEMIES+1 && !newer;j++)
                newer=udp_out[j].type==o->entry.type && udp_out[j].key==o->entry.key;
            if (!live->type && !newer) {
                *live=o->entry; udp_out_n++; udp_remember(live->type,live->key,(unsigned)o->slot);
            }
        }
        bool spilled=false;
        int last=-1;
        for (unsigned k=0;k<udp_motion_order_n;k++) {
            int i=udp_motion_order[k];
            if (i<0) { spilled=true; last=(int)k; } else if (ok[i]) last=(int)k;
        }
        if (pose_failed) udp_pose_at=pose_at0; // the single pose entry left by UDP or not at all
        if (!motion_ok && !spilled) udp_motion_spill_at=spill_at0;
        udp_cursor=last<0 ? cursor0 : (udp_motion_slot[last]+1)%(SST_ENEMIES+1);
    }
    pthread_mutex_unlock(&mu);
}
static void udp_tick_locked(uint64_t now) {
    if (udp_offered && udp_sock!=SST_INVALID_SOCKET) {
        if (udp_active && now-udp_ack_at>=SST_UDP_TIMEOUT) udp_ready(false);
        if (now-udp_probe_at>=SST_UDP_PROBE_MS) {
            if (udp_probe_pending) sst_udp_feedback(&udp_budget,false);
            udp_probe_pending=true; udp_probe_at=now;
            if (!++udp_probe) ++udp_probe;
            udp_probes_sent++;udp_probe_acked[udp_probe%4]=false;
            if (udp_probes_sent==SST_UDP_BLOCKED_PROBES && !udp_probes_acked) {
                // Once per connection: the host's UDP never answered (NAT/firewall). TCP carries movement.
                sst_debug_log(SST_DBG_NET,"movement transport: UDP blocked (%u probes unanswered); using TCP",udp_probes_sent);
                if (getenv("SST_TRACE")) fprintf(stderr,"[sst] UDP blocked: no reply to %u probes; movement uses TCP\n",udp_probes_sent);
            }
            udp_probe_times[udp_probe%4]=now;
            uint8_t b[4]; sst_udp_put32(b,udp_probe); udp_write(0,b,sizeof b,-1);
        }
        // Keep unsent samples through a budget shortage. Rotate after actual sends,
        // independently of empty network polls or the producer's snapshot interval.
        // New samples replace pending data; actors no longer observed expire in 500 ms.
        for (unsigned pass=0;pass<2 && udp_out_n;pass++) {
          unsigned start=pass ? udp_cursor : 0;
          for (unsigned i=0;i<SST_ENEMIES+1;i++) {
            unsigned slot=(i+start)%(SST_ENEMIES+1);
            Live *live=&udp_out[slot];
            if (!live->type) continue;
            if ((int32_t)((uint32_t)now-live->updated)>SST_MOTION_TIMEOUT_MS) {
                live->type=0; udp_out_n--; continue;
            }
            if ((live->type==T_POSE)!=(pass==0)) continue;
            if (udp_active && live->type==T_POSE && udp_budget.rate<=3000 && now-udp_pose_at<100) continue;
            bool sent=false;
            int staged_at=-1;
            if (!udp_active || !udp_scene) {
                Buf b={0}; memcpy(b.b,live->body,live->n); b.n=live->n;
                if (send_len<64*1024) { queue_frame(live->type,&b); sent=true; }
            } else if (live->type==T_MOTION ? sst_udp_spend_reserve(&udp_budget,now,SST_UDP_HEADER+4+live->n,SST_UDP_POSE_RESERVE)
                                            : sst_udp_spend(&udp_budget,now,SST_UDP_HEADER+4+live->n)) {
                uint8_t body[132]; sst_udp_put32(body,udp_scene); memcpy(body+4,live->body,live->n);
                sent=udp_write(live->type,body,live->n+4,(int)slot); // the send itself happens after mu
                if (sent) staged_at=(int)udp_outbox_n-1;
                if (sent && live->type==T_POSE) udp_pose_at=now;
                if (sent && live->type==T_MOTION) udp_motion_spill_at=now; // spill only when UDP carries none
            } else if (live->type==T_POSE && now-udp_pose_at>=100 && send_len<16*1024) {
                // Budget-starved pose: fall back to TCP (at most 10/s) so peers keep a fresh avatar.
                Buf b={0}; memcpy(b.b,live->body,live->n); b.n=live->n;
                sent=queue_frame(live->type,&b);
                if (sent) udp_pose_at=now;
            } else if (live->type==T_MOTION && now-udp_motion_spill_at>=SST_UDP_MOTION_SPILL_MS && send_len<16*1024) {
                // Budget-starved motion: one actor per interval over TCP (udp_cursor rotates), so
                // the host keeps hearing its elected owner and followers still get corrections.
                Buf b={0}; memcpy(b.b,live->body,live->n); b.n=live->n;
                sent=queue_frame(live->type,&b);
                if (sent) udp_motion_spill_at=now;
            }
            if (sent) {
                if (live->type==T_MOTION) {
                    udp_cursor=(slot+1)%(SST_ENEMIES+1);
                    udp_motion_slot[udp_motion_order_n]=slot;
                    udp_motion_order[udp_motion_order_n++]=staged_at;
                }
                live->type=0; udp_out_n--;
            }
          }
        }
    }
}

// Flag values are OR-merged by the hosts too. Keep the latest source attribution.
// The fixed hash tables add 32 KiB for both queues and never allocate per packet.
static bool queue_flag(Flag *flags, int *count, uint16_t *slots, Flag flag) {
    uint32_t key = (uint32_t)flag.kind * 65536 + flag.index;
    unsigned slot = (key * 2654435761u) >> 19;
    while (slots[slot]) {
        Flag *old = &flags[slots[slot] - 1];
        if (old->kind == flag.kind && old->index == flag.index) {
            old->value |= flag.value; old->from = flag.from; return true;
        }
        slot = (slot + 1) & (FLAG_SLOTS - 1);
    }
    if (*count == FLAG_QUEUE) return false;
    flags[*count] = flag; slots[slot] = ++*count; return true;
}

// Caller holds mu. False only when the spill map cannot be allocated.
static bool spill_flag(Flag flag) {
    if (flag.kind >= 16) return false;
    if (!in_spill && !(in_spill = calloc(1, sizeof *in_spill))) return false;
    uint32_t key = (uint32_t)flag.kind * 65536 + flag.index;
    uint64_t bit = 1ull << (key & 63);
    if (!(in_spill->dirty[key / 64] & bit)) { in_spill->dirty[key / 64] |= bit; in_spill_n++; }
    in_spill->value[key] |= flag.value; in_spill->from[key] = flag.from;
    return true;
}
// Caller holds mu. Moves up to max spilled flags into out (key order from a rotating cursor).
static int take_spill(Flag *out, int max) {
    int n = 0;
    for (unsigned scanned = 0; in_spill && in_spill_n && n < max && scanned <= FLAG_KEYS / 64; scanned++) {
        unsigned word = in_spill_cursor % (FLAG_KEYS / 64);
        uint64_t bits = in_spill->dirty[word];
        for (unsigned b = 0; b < 64 && bits && n < max; b++) {
            if (!(bits & (1ull << b))) continue;
            unsigned key = word * 64 + b;
            bits &= ~(1ull << b);
            out[n++] = (Flag){.kind = (uint8_t)(key >> 16), .index = (uint16_t)key,
                              .value = in_spill->value[key], .from = in_spill->from[key]};
            in_spill->dirty[word] &= ~(1ull << (key & 63)); in_spill->value[key] = 0; in_spill_n--;
        }
        if (!in_spill->dirty[word]) in_spill_cursor = word + 1;
    }
    if (in_spill && !in_spill_n) { free(in_spill); in_spill = NULL; in_spill_cursor = 0; }
    return n;
}
static void clear_spill(void) { free(in_spill); in_spill = NULL; in_spill_n = in_spill_cursor = 0; }

// Handshake catch-up bookkeeping. Callers hold mu.
static bool catchup_receiving(void) { return catchup.active && !catchup.marker; }
static void catchup_begin(void) {
    uint32_t serial = catchup.serial + 1 ? catchup.serial + 1 : 1;
    memset(&catchup, 0, sizeof catchup);
    memset(catchup_flag_seen, 0, sizeof catchup_flag_seen); memset(catchup_chest_seen, 0, sizeof catchup_chest_seen);
    if (!++refresh_serial) ++refresh_serial;
    catchup.serial = serial; catchup.active = true;
    catchup_token = refresh_serial; catchup_at = sst_now_ms();
}
static void catchup_flag(unsigned kind, unsigned index) {
    unsigned k = kind * 65536u + index;
    if (!catchup_receiving() || k >= FLAG_KEYS || catchup_flag_seen[k / 64] >> (k % 64) & 1) return;
    catchup_flag_seen[k / 64] |= 1ull << (k % 64);
    catchup.flags++; if (!kind) catchup.story_flags++;
}
static void catchup_chest(unsigned index) {
    if (!catchup_receiving() || index >= SST_CHESTS || catchup_chest_seen[index / 64] >> (index % 64) & 1) return;
    catchup_chest_seen[index / 64] |= 1ull << (index % 64);
    catchup.chests++;
}
// Completion: the marker arrived and the game drained everything queued before it.
static void catchup_settle(uint64_t now) {
    catchup.pending = (unsigned)in_n + in_spill_n + (unsigned)chest_n;
    catchup.drain_age_ms = !flags_polled_at ? UINT64_MAX : now >= flags_polled_at ? now - flags_polled_at : 0;
    if (catchup.active) catchup.elapsed_ms = now >= catchup_at ? now - catchup_at : 0;
    if (!catchup.active || !catchup.marker || catchup.pending) return;
    catchup.active = false; catchup.complete = true;
    sst_netdiag_event("catch-up %u complete: %u flags (%u story), %u chests, %u receipts in %llu ms", catchup.serial,
                      catchup.flags, catchup.story_flags, catchup.chests, catchup.receipts,
                      (unsigned long long)catchup.elapsed_ms);
}
static void catchup_abort(void) {
    if (!catchup.active) return;
    uint64_t now = sst_now_ms();
    catchup.elapsed_ms = now >= catchup_at ? now - catchup_at : 0;
    catchup.active = false; catchup.aborted = true;
}

// Caller holds mu. Drain old flags AND damage before asking for replacement snapshots.
// Retain a pending refresh across the cooldown or a stalled outgoing socket.
static void recover_after_drain(void) {
    uint64_t now = sst_now_ms();
    if (!recovery_needed || in_n || in_spill_n || enemy_n || status != SST_ONLINE ||
        send_len > 64 * 1024 || (recovery_at && now - recovery_at < 1000)) return;
    Buf empty = {0}; queue_frame(T_WORLD_REQUEST, &empty); queue_frame(T_RESYNC, &empty);
    recovery_needed = false; recovery_at = now; queue_recoveries++;
}

static void put_pose(Buf *b, const SstPose *p) {
    put32(b, p->tick);
    for (int i = 0; i < 3; i++) putf(b, p->pos[i]);
    for (int i = 0; i < 3; i++) put16(b, (uint16_t)p->rot[i]);
    put16(b, p->anim_id);
    putf(b, p->anim_frame);
    put16(b, p->action);
    put16(b, p->health);
    put16(b, p->max_health);
    put8(b, p->equip_flags);
    put8(b, 0);
}
static void get_pose(Rd *r, SstPose *p) {
    p->tick = get32(r);
    for (int i = 0; i < 3; i++) p->pos[i] = getf(r);
    for (int i = 0; i < 3; i++) p->rot[i] = (int16_t)get16(r);
    p->anim_id = get16(r);
    p->anim_frame = getf(r);
    p->action = get16(r);
    p->health = get16(r);
    p->max_health = get16(r);
    p->equip_flags = get8(r);
    get8(r);
}
static void put_scene(Buf *b, const SstScene *s) {
    putstr(b, s->stage);
    put8(b, s->room);
    put8(b, s->layer);
    put8(b, s->entrance);
}

// ---- players (caller holds mu)
static SstPlayer *player(uint16_t id, bool create) {
    for (int i = 0; i < SST_MAX_PLAYERS; i++) if (players[i].active && players[i].id == id) return &players[i];
    if (!create) return NULL;
    for (int i = 0; i < SST_MAX_PLAYERS; i++)
        if (!players[i].active) {
            memset(&players[i], 0, sizeof players[i]);
            players[i].active = true; players[i].id = id;
            players[i].presence_generation = ++presence_serial;
            return &players[i];
        }
    return NULL;
}

// Caller holds mu. Lets the render thread skip skeleton capture without taking mu.
static void publish_players(void) {
    unsigned n = 0;
    for (int i = 0; i < SST_MAX_PLAYERS; i++) if (players[i].active) n++;
    sst_rig_set_remote_players(n);
}

// Caller holds mu. A JOIN/scene boundary must not leave an event from the old
// sender incarnation waiting for a later gameplay drain.
// DROP/BREAK were authenticated on arrival and describe the area, not the sender's
// continuing stream: they survive the sender's own departure or scene change.
static bool prop_event_settles(const SstProp *e) {
    return e->phase == SST_PROP_DROP || e->phase == SST_PROP_BREAK || !e->from;
}
static void forget_props(uint16_t from) {
    if (!from) { prop_n = prop_event_n = 0; return; }
    int kept = 0;
    for (int i = 0; i < prop_n; i++) if (in_props[i].from != from) in_props[kept++] = in_props[i];
    prop_n = kept;
    kept = 0;
    for (int i = 0; i < prop_event_n; i++)
        if (in_prop_events[i].from != from || prop_event_settles(&in_prop_events[i]))
            in_prop_events[kept++] = in_prop_events[i];
    prop_event_n = kept;
}
static void forget_pickups(uint16_t from) {
    if (!from) { pickup_n = refusal_n = 0; return; }
    unsigned kept = 0;
    for (unsigned i = 0; i < pickup_n; i++)
        if (in_pickups[i].from != from) in_pickups[kept++] = in_pickups[i];
    pickup_n = kept;
}
static bool pickup_source_current(const SstPickupCommit *commit, uint64_t now, bool arrival) {
    if (status != SST_ONLINE || !have_scene || !sst_pickup_commit_valid(commit)) return false;
    // The host scopes area replays; directed duplicate ACKs can refer to an old
    // area after we leave. All snapshots remain no-award receipts globally.
    if (commit->snapshot) return true;
    if (now < commit->received_ms) return false;
    // A commit authenticated on arrival is a gain already accepted by the host.
    // Keep it until consumed, even if its collector leaves or rejoins meanwhile.
    if (!arrival) return true;
    if (commit->from == my_id) return commit->presence_generation == atomic_load(&generation);
    SstPlayer *source = player(commit->from, false);
    if (!source || !source->active || strcmp(source->team, cfg.team) ||
        source->presence_generation != commit->presence_generation) return false;
    // The host authenticated the collector's pose/area before committing. A peer
    // in another area need not have any local pose, and unordered UDP poses may
    // still show its collection animation. Presence is authenticated only here.
    return true;
}
static bool prop_source_current(const SstProp *prop, uint64_t now) {
    SstPlayer *source = player(prop->from, false);
    int32_t ticks = source ? (int32_t)(source->pose.tick - prop->pose_tick) : 0;
    // A holder's DROP is a release, sent the tick its health reaches 0 inside the death event
    // (engine 0092); its health-0/event POSE can arrive first. Same exemption as the host, and
    // the same for BREAK: the breaker can die or enter an event that tick and never retries.
    bool release = prop->phase == SST_PROP_DROP || prop->phase == SST_PROP_BREAK;
    return status == SST_ONLINE && have_scene && source && source->has_pose &&
        source->presence_generation == prop->presence_generation &&
        !strcmp(source->team, cfg.team) && (release || source->pose.health) &&
        !(source->pose.equip_flags & (release ? 0x80 : 0xc0)) &&
        now >= source->pose_time_ms && now - source->pose_time_ms <= SST_PROP_FRESH_MS &&
        now >= prop->received_ms && now - prop->received_ms <= SST_PROP_FRESH_MS &&
        ticks >= -PROP_POSE_TICKS && ticks <= PROP_POSE_TICKS &&
        sst_world_same_area(&source->scene, &prop->scene) && sst_world_same_area(&my_scene, &prop->scene) &&
        !sst_world_boss_stage(prop->scene.stage);
}
// THROW is a live stream (same gates as CARRY). DROP/BREAK and host-originated
// REVOKE/PLACE/BREAK need only our own current area at drain.
static bool prop_event_current(const SstProp *e, uint64_t now, bool arrival) {
    if (e->phase == SST_PROP_THROW) return prop_source_current(e, now);
    if (status != SST_ONLINE || !have_scene || !sst_world_same_area(&my_scene, &e->scene) ||
        sst_world_boss_stage(e->scene.stage) || now < e->received_ms) return false;
    if (!e->from || !arrival) return true;
    return prop_source_current(e, now);
}

// SCENE preceded by the area-entry barrier PING (see scene_barrier). Caller holds mu, online.
static void queue_scene_entry(const SstScene *s) {
    Buf p = {.n = 0};
    scene_barrier_token = 0xb0000000u | (++scene_barrier_serial & 0x0fffffffu);
    put32(&p, scene_barrier_token);
    scene_barrier = queue_frame(T_PING, &p);
    Buf b = {.n = 0}; put_scene(&b, s); queue_frame(T_SCENE, &b);
}

static void on_frame_locked(uint8_t type, const uint8_t *body, size_t n) {
    Rd r = {body, n, 0, false};
    packet_at = sst_now_ms();
    switch (type) {
    case T_WELCOME: {
        // Validate the complete legacy list before replacing presence/receipt context.
        Rd check={body,n,0,false};uint16_t assigned=get16(&check);unsigned listed=get8(&check);
        char text[SST_STR];uint16_t seen[SST_MAX_PLAYERS]={0};bool invalid=!assigned || listed>SST_MAX_PLAYERS;
        if(listed<=SST_MAX_PLAYERS)for(unsigned i=0;i<listed && !check.bad;i++) {
            uint16_t id=get16(&check);
            if(!id || id==assigned)invalid=true;
            for(unsigned j=0;j<i;j++)if(seen[j]==id)invalid=true;
            seen[i]=id;getstr(&check,text,sizeof text);getstr(&check,text,sizeof text);
            getstr(&check,text,sizeof text);get8(&check);
        }
        if(invalid || check.bad || check.o!=n) {
            snprintf(last_error,sizeof last_error,"Invalid co-op welcome");failure=SST_FAIL_REJECTED;failure_serial++;status=SST_FAILED;
            sst_debug_log(SST_DBG_NET,"invalid co-op welcome rejected");break;
        }
        my_id = get16(&r);
        scene_barrier = false; // re-armed below with the SCENE this handshake re-sends
        memset(players, 0, sizeof players); sst_rig_remote_reset(); // no LEAVE follows for these players
        forget_props(0); prop_rate_at = 0; prop_carries = prop_places = 0;
        forget_pickups(0);
        int count = get8(&r);
        for (int i = 0; i < count && !r.bad; i++) {
            SstPlayer *p = player(get16(&r), true);
            SstPlayer tmp;
            if (!p) p = &tmp;
            getstr(&r, p->name, sizeof p->name);
            getstr(&r, p->team, sizeof p->team);
            getstr(&r, p->scene.stage, sizeof p->scene.stage);
            p->scene.room = get8(&r);
        }
        publish_players();
        atomic_fetch_add(&generation, 1);
        status = SST_ONLINE;
        last_error[0] = 0;
        phase=SST_PHASE_ONLINE;failure=SST_FAIL_NONE;handshakes++;consecutive_failures=0;handshake_at=packet_at;
        sst_debug_log(SST_DBG_NET,"handshake complete: player %u, protocol %d",my_id,SST_PROTO);
        netdiag_note_locked();
        sst_debug_enemies_clear();
        // resend our state after a (re)connect, then flush flags queued while offline and catch up
        Buf b = {.n = 0};
        if (have_scene) queue_scene_entry(&my_scene);
        udp_scene_request();
        for (int i = 0; i < out_n; i++) {
            b.n = 0;
            put8(&b, out_flags[i].kind); put16(&b, out_flags[i].index); put8(&b, out_flags[i].value);
            queue_frame(T_FLAG, &b);
        }
        out_n = 0;
        memset(out_flag_slots, 0, sizeof out_flag_slots);
        // Tagged (protocol37 form, no wire change): WORLD_DONE tells the catch-up progress when
        // the host finished. The token is the catch-up's own, not a tracked refresh.
        catchup_begin();
        b.n = 0; put32(&b, catchup_token);
        queue_frame(T_WORLD_REQUEST, &b);
        b.n = 0;
        queue_frame(T_RESYNC, &b);
        break;
    }
    case T_PONG: {
        uint32_t token = get32(&r);
        if (n == 4 && !r.bad && scene_barrier && token == scene_barrier_token) { scene_barrier = false; break; }
        if (n == 4 && !r.bad && ping_pending && token == ping_token &&
            packet_at >= ping_sent_at && packet_at - ping_sent_at <= 20000) {
            round_trip_ms = (unsigned)(packet_at - ping_sent_at);
            have_rtt = true; ping_pending = false;
            sst_netdiag_rtt(round_trip_ms);
        }
        break;
    }
    case SST_UDP_OFFER:
        if (n==16 && cfg.use_udp && udp_sock!=SST_INVALID_SOCKET) {
            memcpy(udp_token,body,16); udp_offered=true;
        }
        break;
    case SST_UDP_SCENE: {
        uint16_t id=get16(&r); uint32_t cookie=get32(&r), epoch=get32(&r);
        if (r.bad || r.o!=n) break;
        if (id==my_id) { if (cookie==udp_cookie) udp_scene=epoch; }
        else { SstPlayer *p=player(id,false); if (p) p->udp_scene=epoch; }
        break;
    }
    case T_PLAYER_JOIN: {
        SstPlayer joined={.active=true};joined.id=get16(&r);
        getstr(&r,joined.name,sizeof joined.name);getstr(&r,joined.team,sizeof joined.team);
        if(r.bad || r.o!=n || !joined.id || joined.id==my_id)break;
        SstPlayer *p = player(joined.id, true);
        if (p) {
            // Replacing a live socket retains its ID and sends JOIN without LEAVE. Its tick
            // counter may restart; neither the old pose nor its interpolation history survives.
            uint16_t id = p->id;
            forget_props(id);
            joined.presence_generation=++presence_serial;*p=joined;publish_players();
            sst_debug_log(SST_DBG_PLAYER,"player %u joined",id);sst_debug_enemies_clear();
        }
        break;
    }
    case T_PLAYER_LEAVE: {
        uint16_t id=get16(&r);
        if(r.bad || r.o!=n || !id || id==my_id)break;
        SstPlayer *p = player(id, false);
        if (p) { forget_props(p->id); sst_rig_remote_forget(p->id); p->active = false; publish_players();
            sst_debug_log(SST_DBG_PLAYER,"player %u left",p->id);sst_debug_enemies_clear(); }
        break;
    }
    case T_ERROR: {
        char reason[sizeof last_error]={0};getstr(&r,reason,sizeof reason);
        if(r.bad || r.o!=n)break;
        memcpy(last_error,reason,sizeof last_error);
        // Hosts before protocol 46 send a bare "protocol mismatch" that cannot say which side
        // is older; add our own number so players can compare builds.
        if (strstr(reason,"protocol mismatch") && !strstr(reason,"host ") && !strstr(reason,"relay ")) {
            // Host text is cut on a character boundary, and so is the whole message.
            snprintf(last_error,sizeof last_error,"%.*s (this game: protocol %d; host differs). Everyone needs the same SST build.",
                     (int)sst_utf8_prefix(reason,90),reason,SST_PROTO);
            last_error[sst_utf8_prefix(last_error,sizeof last_error-1)]=0;
        }
        failure=SST_FAIL_REJECTED;sst_debug_log(SST_DBG_NET,"host rejected join");
        // A full session clears when a slot frees, including the host reaping a restarted
        // or crashed client's previous socket. Keep auto-reconnect retrying; other rejections
        // (protocol, room, team, host removal or lock, malformed traffic) stay final.
        if (!strncmp(reason, "Session full", 12)) rejected_retry = true;
        else status = SST_FAILED;
        failure_serial++; netdiag_note_locked();
        break;
    }
    case T_SCENE: {
        uint16_t id=get16(&r);SstScene scene={0};
        getstr(&r,scene.stage,sizeof scene.stage);
        scene.room=get8(&r);scene.layer=get8(&r);scene.entrance=get8(&r);
        if(r.bad || r.o!=n || !id || id==my_id)break;
        SstPlayer *p = player(id, false);
        if (p) {
            forget_props(p->id);
            // Consumers may miss an intermediate departure, or receive a
            // same-area reload. Retire accepted targets and playout history too.
            p->presence_generation = ++presence_serial;
            p->scene=scene;
            p->has_pose = false;  // a pose from the old stage must not be drawn in the new one
            p->udp_scene=0;
            // The host and relay forget a peer's enemy-motion incumbency on its SCENE (including a
            // same-area reload); do the same, or this client keeps deferring to it while the host
            // elects the lowest ID and nobody streams until the 1 s incumbency runs out.
            if (motion_incumbent == id) motion_incumbent_at = 0;
        }
        break;
    }
    case T_POSE: {
        SstPlayer *p = player(get16(&r), false);
        SstPose pose;
        get_pose(&r, &pose);
        if (p && !r.bad && r.o==n && sst_udp_pose_valid(body+2,n-2) &&
            (!p->has_pose || (int32_t)(pose.tick - p->pose.tick) > 0)) {
            p->pose = pose;
            p->has_pose = true;
            p->pose_time_ms = sst_now_ms();
        }
        break;
    }
    case T_SKEL: {
        uint16_t id = get16(&r);
        SstPlayer *p = player(id, false);
        if (p && !r.bad && n > 2) sst_rig_remote_receive(id, p->presence_generation, body + 2, n - 2, sst_now_ms());
        break;
    }
    case T_FLAG: {
        uint16_t from = get16(&r);
        Flag f = {.from = from};
        f.kind = get8(&r); f.index = get16(&r); f.value = get8(&r);
        if (!r.bad && r.o == n && !from) catchup_flag(f.kind, f.index); // replay flags come from sender 0
        if (!r.bad && r.o == n && !queue_flag(in_flags, &in_n, in_flag_slots, f) && !spill_flag(f)) {
            recovery_needed = true;
            refresh_active = refresh_done = 0; // a partial replay cannot acknowledge recovery
        }
        break;
    }
    case T_WORLD_DONE: {
        uint32_t token = get32(&r);
        if (!r.bad && n == 4 && token && token == refresh_active) refresh_done = token;
        if (!r.bad && n == 4 && token && token == catchup_token && catchup_receiving()) catchup.marker = true;
        break;
    }
    case T_RESYNC:
        if (n == 2) world_request = true;
        break;
    case T_CHEST: {
        SstChestReward reward = {.from = get16(&r)};
        reward.index = get16(&r); reward.item = get16(&r);
        if (r.bad || r.o != n || !sst_chest_valid(&reward)) break;
        if (!reward.from) catchup_chest(reward.index);
        int i;
        for (i = 0; i < chest_n; i++) if (in_chests[i].index == reward.index) break;
        if (i == chest_n && chest_n < SST_CHESTS) in_chests[chest_n++] = reward;
        break;
    }
    case T_ENEMY: {
        SstEnemyEvent e = {0};
        e.from = get16(&r);
        SstPlayer *source = player(e.from, false);
        e.presence_generation = source ? source->presence_generation : 0;
        getstr(&r, e.scene.stage, sizeof e.scene.stage);
        e.scene.room = get8(&r); e.scene.layer = get8(&r);
        uint64_t lo = get32(&r); e.key = lo | (uint64_t)get32(&r) << 32;
        e.sequence = get32(&r); e.profile = get16(&r);
        e.damage = get16(&r); e.health = get16(&r);
        uint8_t mode = get8(&r); e.snapshot = mode == 1;
        if (!r.bad && r.o == n && mode <= 1) {
            enemy_rx_n++;enemy_rx_at=packet_at;sst_debug_enemy_event(&e);
            if (enemy_n < 512) in_enemies[enemy_n++] = e;
            else recovery_needed = true;
        }
        break;
    }
    case T_MOTION: {
        SstEnemyMotion m = {0}; m.from = get16(&r);
        SstPlayer *source = player(m.from, false);
        m.presence_generation = source ? source->presence_generation : 0;
        getstr(&r, m.scene.stage, sizeof m.scene.stage); m.scene.room = get8(&r); m.scene.layer = get8(&r);
        uint64_t lo = get32(&r); m.key = lo | (uint64_t)get32(&r) << 32;
        m.sequence = get32(&r); m.profile = get16(&r);
        for (int i = 0; i < 3; i++) m.pos[i] = getf(&r);
        for (int i = 0; i < 3; i++) m.rot[i] = (int16_t)get16(&r);
        for (int i = 0; i < 3; i++) m.velocity[i] = getf(&r);
        m.received_ms = sst_now_ms();
        if (r.bad || r.o != n || !sst_motion_valid(&m)) break;
        motion_rx_n++;motion_rx_at=m.received_ms;sst_debug_enemy_motion(&m);
        note_motion_incumbent(m.from, &m.scene, m.received_ms);
        PendingQueue q = PENDING_QUEUE(in_motion, SstEnemyMotion);
        int slot = pending_find(&motion_index, &q, motion_n, m.from, m.key, &m.scene);
        // JOIN can retain the sender ID while restarting its sequence. A fresh
        // incarnation replaces its pending old stream even with a lower sequence.
        if (slot < 512 && (slot == motion_n ||
            (m.presence_generation == in_motion[slot].presence_generation ?
                (int32_t)(m.sequence - in_motion[slot].sequence) > 0 :
                (int32_t)(m.presence_generation - in_motion[slot].presence_generation) > 0))) {
            in_motion[slot] = m; if (slot == motion_n) pending_appended(&motion_index, &q, ++motion_n);
        }
        break;
    }
    case T_ANIM: {
        // Optional: an undecodable body is ignored, never a protocol error.
        SstEnemyAnim a;
        if (n < 2 || !sst_anim_decode(body + 2, n - 2, &a)) break;
        a.from = (uint16_t)(body[0] | (uint16_t)body[1] << 8);
        SstPlayer *source = player(a.from, false);
        a.presence_generation = source ? source->presence_generation : 0;
        a.received_ms = sst_now_ms();
        PendingQueue q = PENDING_QUEUE(in_anim, SstEnemyAnim);
        int slot = pending_find(&anim_index, &q, anim_n, a.from, a.key, &a.scene);
        // Coalesce like MOTION. Only the newest pending sample matters: it carries the newest
        // state/clip and their serials, so a superseded change is never replayed late.
        if (slot < 512 && (slot == anim_n ||
            (a.presence_generation == in_anim[slot].presence_generation ?
                (int32_t)(a.sequence - in_anim[slot].sequence) > 0 :
                (int32_t)(a.presence_generation - in_anim[slot].presence_generation) > 0))) {
            in_anim[slot] = a; if (slot == anim_n) pending_appended(&anim_index, &q, ++anim_n);
        }
        break;
    }
    case T_PROP:
    case T_PROPS_ALL: {
        if (n < 2 || n > SST_PROP_WIRE_MAX + 2) break;
        SstProp prop;
        if (!sst_prop_decode(body + 2, n - 2, &prop) ||
            (type == T_PROP && prop.key.profile != 0x1f0)) break;
        prop.from = (uint16_t)(body[0] | (uint16_t)body[1] << 8);
        SstPlayer *source = player(prop.from, false);
        prop.presence_generation = source ? source->presence_generation : 0;
        prop.received_ms = packet_at;
        if (!prop_source_current(&prop, packet_at)) break;
        int slot = prop_n;
        for (int i = 0; i < prop_n; i++)
            if (in_props[i].from == prop.from && sst_prop_key_equal(&in_props[i].key, &prop.key) &&
                sst_world_same_area(&in_props[i].scene, &prop.scene)) { slot = i; break; }
        if (slot < PROP_QUEUE && (slot == prop_n || (int32_t)(prop.sequence - in_props[slot].sequence) > 0)) {
            // CARRY -> PLACE replaces the same sender/key entry; an older delayed
            // carry cannot overwrite its placement. New acquisition may replace it.
            in_props[slot] = prop;
            if (slot == prop_n) prop_n++;
        }
        break;
    }
    case T_PROP_EVENT: {
        if (n < 2 || n > SST_PROP_EVENT_WIRE_MAX + 2) break;
        SstProp e;
        if (!sst_prop_event_decode(body + 2, n - 2, &e)) break;
        e.from = (uint16_t)(body[0] | (uint16_t)body[1] << 8);
        // Sender0 is the host: only arbitration (REVOKE) and late-arrival snapshots.
        if (e.from ? (e.phase == SST_PROP_REVOKE || e.phase == SST_PROP_PLACE)
                   : (e.phase != SST_PROP_REVOKE && e.phase != SST_PROP_PLACE && e.phase != SST_PROP_BREAK)) break;
        if (e.from == my_id && e.from) break;
        SstPlayer *source = e.from ? player(e.from, false) : NULL;
        e.presence_generation = source ? source->presence_generation : 0;
        e.received_ms = packet_at;
        if (!prop_event_current(&e, packet_at, true)) break;
        int slot = prop_event_n;
        for (int i = 0; i < prop_event_n; i++) {
            const SstProp *q = &in_prop_events[i];
            // A newer sample replaces a pending one of the same stream; host events coalesce per phase.
            if (q->from == e.from && sst_prop_key_equal(&q->key, &e.key) &&
                sst_world_same_area(&q->scene, &e.scene) && (e.from || q->phase == e.phase)) { slot = i; break; }
        }
        if (slot < prop_event_n) {
            const SstProp *q = &in_prop_events[slot];
            // Never let a later THROW sample overwrite a pending terminal DROP/BREAK.
            if (e.from && (int32_t)(e.sequence - q->sequence) <= 0) break;
            if (e.from && prop_event_settles(q) && !prop_event_settles(&e)) break;
            in_prop_events[slot] = e;
        } else if (slot < PROP_EVENT_QUEUE) in_prop_events[prop_event_n++] = e;
        break;
    }
    case T_PICKUP: {
        SstPickupCommit commit; SstPickup refused;
        if (sst_pickup_refusal_decode(body, n, &refused)) {
            bool seen = false;
            for (unsigned i = 0; i < refusal_n && !seen; i++)
                seen = in_refusals[i].sequence == refused.sequence && sst_pickup_key_equal(&in_refusals[i], my_id, &refused, my_id);
            if (!seen && refusal_n < PICKUP_REFUSAL_QUEUE && status == SST_ONLINE) in_refusals[refusal_n++] = refused;
            break;
        }
        if (!sst_pickup_commit_decode(body, n, &commit)) break;
        if (commit.snapshot && catchup_receiving()) catchup.receipts++;
        // Sent before the host processed our latest SCENE (see scene_barrier): for the area we
        // entered it may name a dead incarnation, and its current receipts follow as snapshots.
        if (scene_barrier && have_scene && sst_world_same_area(&commit.pickup.scene, &my_scene)) break;
        SstPlayer *source = player(commit.from, false);
        commit.presence_generation = commit.from == my_id ? atomic_load(&generation) :
            source ? source->presence_generation : 0;
        commit.received_ms = packet_at;
        if (!pickup_source_current(&commit, packet_at, true)) break;
        unsigned slot = pickup_n;
        for (unsigned i = 0; i < pickup_n; i++)
            if (in_pickups[i].epoch == commit.epoch &&
                sst_pickup_key_equal(&in_pickups[i].pickup, in_pickups[i].from,
                                     &commit.pickup, commit.from)) { slot = i; break; }
        if (slot < pickup_n) {
            // An announcement can never replace an undelivered award.
            if (in_pickups[slot].snapshot && !commit.snapshot) in_pickups[slot] = commit;
        } else if (pickup_n < PICKUP_QUEUE) in_pickups[pickup_n++] = commit;
        break;
    }
    default: break;
    }
}
static void on_frame(uint8_t type, const uint8_t *body, size_t n) {
    pthread_mutex_lock(&mu); on_frame_locked(type,body,n); pthread_mutex_unlock(&mu);
}

// ---- socket thread
static SstSocket dial(void) {
    char port[8];
    snprintf(port, sizeof port, "%u", cfg.port);
    struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM}, *res = NULL;
    phase=SST_PHASE_RESOLVE;
    netdiag_note();
    int err = getaddrinfo(cfg.host, port, &hints, &res);
    if (err) { set_error(SST_FAIL_RESOLVE,"%s: %s", cfg.host, gai_strerror(err)); return SST_INVALID_SOCKET; }
    phase=SST_PHASE_TCP_CONNECT;
    pthread_mutex_lock(&mu);unsigned attempt=++attempts;netdiag_note_locked();pthread_mutex_unlock(&mu);
    sst_debug_log(SST_DBG_NET,"TCP connect attempt %u (%u ms limit)",attempt,connect_timeout_ms);
    SstSocket fd = SST_INVALID_SOCKET;
    for (struct addrinfo *a = res; a && running; a = a->ai_next) {
        fd = sst_socket_open(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd == SST_INVALID_SOCKET) {set_error(SST_FAIL_SOCKET,"socket: %s",sst_socket_strerror(errno));continue;}
        // connect with a timeout so stop() stays responsive
        int connected=sst_socket_connect(fd,a->ai_addr,(SstSocklen)a->ai_addrlen);
        if(!connected)break;
        if(errno==EINPROGRESS) {
            uint64_t deadline=sst_now_ms()+connect_timeout_ms;int ready=0;
            while(running && sst_now_ms()<deadline) {
                uint64_t left=deadline-sst_now_ms();
                ready=sst_socket_wait_connect(fd,(int)(left<100?left:100));
                if(ready<0 && errno==EINTR)continue;
                if(ready)break;
            }
            int soerr=0;
            if(!running){sst_socket_close(fd);fd=SST_INVALID_SOCKET;break;}
            if(!ready)set_error(SST_FAIL_CONNECT_TIMEOUT,"connect %s:%u: timed out",cfg.host,cfg.port);
            else if(ready<0 || sst_socket_error(fd,&soerr))set_error(SST_FAIL_SOCKET,"connect: %s",sst_socket_strerror(errno));
            else if(soerr)set_error(connect_failure(soerr),"connect %s:%u: %s",cfg.host,cfg.port,sst_socket_strerror(soerr));
            else break;
        } else {
            int code=errno;set_error(connect_failure(code),"connect %s:%u: %s",cfg.host,cfg.port,sst_socket_strerror(code));
        }
        sst_socket_close(fd);
        fd = SST_INVALID_SOCKET;
    }
    freeaddrinfo(res);
    if (fd != SST_INVALID_SOCKET) { int one = 1; sst_socket_option(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one); }
    return fd;
}

static void udp_read(void) {
    for (int attempt=0;attempt<64;attempt++) {
        uint8_t b[SST_UDP_MAX+1];
        ptrdiff_t n=sst_socket_recv(udp_sock,b,sizeof b);
        if (n<0) { if (sst_socket_datagram_skippable(errno)) continue; break; }
        pthread_mutex_lock(&mu);
        if (!udp_offered || n<SST_UDP_HEADER ||
            !sst_udp_valid(b,(size_t)n,udp_token,b[24] ? udp_rx_seq : udp_ack_seq)) { pthread_mutex_unlock(&mu); continue; }
        const uint8_t *body=b+SST_UDP_HEADER; size_t size=(size_t)n-SST_UDP_HEADER;
        uint8_t type=b[24]; bool deliver=false;
        uint32_t nonce=size==4 ? sst_udp_u32(body) : 0;
        if (!type && size==4 && nonce && (int32_t)(udp_probe-nonce)>=0 && udp_probe-nonce<4 &&
            sst_now_ms()-udp_probe_times[nonce%4]<SST_UDP_TIMEOUT) {
            udp_ack_seq=sst_udp_u32(b+20); udp_ack_at=sst_now_ms();
            if(!udp_probe_acked[nonce%4]){udp_probe_acked[nonce%4]=true;udp_probes_acked++;}
            if (nonce==udp_probe) udp_probe_pending=false;
            sst_udp_feedback(&udp_budget,true);
            // Confirm the acknowledged challenge, including on paths slower than one probe period.
            if (!udp_active) {
                udp_active=true;
                sst_debug_log(SST_DBG_NET,"movement transport: UDP");
                if (getenv("SST_TRACE")) fprintf(stderr,"[sst] Movement transport: UDP\n");
            }
            Buf confirm={0}; put32(&confirm,nonce); queue_frame(SST_UDP_READY,&confirm); udp_received++;
        } else if ((type==T_POSE || type==T_MOTION) && size>=10) {
            uint16_t from=body[0]|(uint16_t)body[1]<<8;
            SstPlayer *p=player(from,false);
            if (!udp_scene || sst_udp_u32(body+6)!=udp_scene) udp_drop_mine++;
            else if (!p) udp_drop_peer++;
            else if (!p->udp_scene || p->udp_scene!=sst_udp_u32(body+2)) udp_drop_epoch++;
            else if (!sst_world_same_area(&my_scene,&p->scene)) udp_drop_area++;
            else { udp_rx_seq=sst_udp_u32(b+20); udp_received++; deliver=true; }
        }
        if (deliver) {
            // Reuse the bounded parsers with their normal source-ID prefix.
            uint8_t payload[SST_UDP_MAX]; payload[0]=body[0]; payload[1]=body[1];
            memcpy(payload+2,body+10,size-10); on_frame_locked(type,payload,size-8);
        }
        pthread_mutex_unlock(&mu);
    }
}

static void run_connection(SstSocket fd) {
    pthread_mutex_lock(&mu);
    sock = fd;
    udp_sock=SST_INVALID_SOCKET;
    udp_offered=udp_active=udp_probe_pending=false; udp_clear_live();
    udp_tx_seq=udp_rx_seq=udp_ack_seq=udp_cookie=udp_scene=udp_probe=0; udp_ack_at=udp_probe_at=0;
    memset(udp_probe_times,0,sizeof udp_probe_times);
    udp_sent=udp_received=udp_fallbacks=0; memset(&udp_budget,0,sizeof udp_budget);
    udp_probes_sent=udp_probes_acked=0;memset(udp_probe_acked,0,sizeof udp_probe_acked);
    enemy_rx_n=motion_rx_n=0;enemy_rx_at=motion_rx_at=0;sst_debug_enemies_clear();
    udp_cursor=0; udp_pose_at=0; udp_motion_spill_at=0;
    if (cfg.use_udp) {
        struct sockaddr_storage address; SstSocklen len=sizeof address;
        if (!getpeername(fd,(void *)&address,&len)) {
            udp_sock=sst_socket_open(address.ss_family,SOCK_DGRAM,0);
            if (udp_sock!=SST_INVALID_SOCKET && sst_socket_connect(udp_sock,(void *)&address,len)<0) {
                sst_socket_close(udp_sock); udp_sock=SST_INVALID_SOCKET;
            }
        }
    }
    ping_pending = have_rtt = false; packet_at = 0; round_trip_ms = 0; scene_barrier = false;
    rejected_retry = false; send_queue_failed = false;
    recovery_needed = false; recovery_at = 0; queue_recoveries = 0;
    forget_props(0); prop_rate_at = 0; prop_carries = prop_places = 0;
    forget_pickups(0);
    send_len = 0;  // nothing from a previous connection is valid here (flags live in out_flags)
    Buf b = {.n = 0};
    put16(&b, SST_PROTO);
    putstr(&b, cfg.name); putstr(&b, cfg.room); putstr(&b, cfg.team);
    for (int i = 0; i < 16; i++) put8(&b, session[i]);
    queue_frame(T_HELLO, &b);
    phase=SST_PHASE_HANDSHAKE;
    sst_debug_log(SST_DBG_NET,"TCP connected; HELLO queued (protocol %d)",SST_PROTO);
    netdiag_note_locked();
    pthread_mutex_unlock(&mu);

    static uint8_t rbuf[MAX_FRAME + 8];
    size_t rlen = 0;
    bool pickup_blocked = false;
    uint64_t last_rx = sst_now_ms(), connected_at=last_rx, last_ping = 0;
    while (running) {
        uint64_t now = sst_now_ms();
        if(status!=SST_ONLINE && now-connected_at>=handshake_timeout_ms) {
            set_error(SST_FAIL_HANDSHAKE_TIMEOUT,"Host accepted TCP but sent no co-op welcome within %u ms",handshake_timeout_ms);
            break;
        }
        udp_tick(now);
        netdiag_poll(now);
        if (now - last_ping > 5000) {
            pthread_mutex_lock(&mu);
            ping_sent_at = now; ping_token = (uint32_t)now; ping_pending = true;
            Buf p = {.n = 0}; put32(&p, ping_token); queue_frame(T_PING, &p);
            pthread_mutex_unlock(&mu);
            last_ping = now;
        }
        if (pickup_blocked) last_rx = now; // local consumer backpressure is not a dead relay
        else if (now - last_rx > 20000) { set_error(SST_FAIL_SILENT,"relay stopped answering"); break; }

        pthread_mutex_lock(&mu);
        bool want_write = send_len > 0, queue_failed = send_queue_failed;
        pthread_mutex_unlock(&mu);
        if (queue_failed) { sst_debug_log(SST_DBG_NET,"ending connection after send queue failure"); break; }
        SstPoll polls[2]={{fd,(pickup_blocked ? 0 : POLLIN) | (want_write ? POLLOUT : 0),0},{udp_sock,POLLIN,0}};
        if (sst_socket_poll(polls, 2, want_write ? 5 : 15) < 0 && errno != EINTR) {
            set_error(SST_FAIL_SOCKET,"poll: %s",sst_socket_strerror(errno));break;
        }
        if (polls[1].revents & (POLLIN|POLLERR)) udp_read();
        SstPoll pf=polls[0];
        if (pf.revents & (POLLERR | POLLHUP) && !(pf.revents & POLLIN)) { set_error(SST_FAIL_CLOSED,"connection lost"); break; }
        if (pf.revents & POLLOUT) {
            // send() runs without mu: other threads only append to sendbuf (and may move it), and only
            // this thread removes bytes, so the copied prefix is still the front of the queue afterwards.
            // send_len keeps counting the unsent bytes for every backpressure check meanwhile.
            static uint8_t chunk[64 * 1024];
            pthread_mutex_lock(&mu);
            size_t take = send_len < sizeof chunk ? send_len : sizeof chunk;
            memcpy(chunk, sendbuf, take);
            pthread_mutex_unlock(&mu);
            ptrdiff_t w = sst_socket_send(fd, chunk, take);
            int err = errno;
            if (w > 0) {
                pthread_mutex_lock(&mu);
                memmove(sendbuf, sendbuf + w, send_len - (size_t)w); send_len -= (size_t)w;
                pthread_mutex_unlock(&mu);
            }
            if (w < 0 && err != EAGAIN && err != EWOULDBLOCK) { set_error(SST_FAIL_CLOSED,"send: %s", sst_socket_strerror(err)); break; }
        }
        if ((pf.revents & POLLIN) && rlen < sizeof rbuf) {
            ptrdiff_t got = sst_socket_recv(fd, rbuf + rlen, sizeof rbuf - rlen);
            if (got == 0) { if (status != SST_FAILED && !rejected_retry) set_error(SST_FAIL_CLOSED,"relay closed the connection"); break; }
            if (got < 0) { if (errno == EAGAIN || errno == EINTR) continue; set_error(SST_FAIL_CLOSED,"recv: %s", sst_socket_strerror(errno)); break; }
            rlen += (size_t)got;
            last_rx = sst_now_ms();
        }
        if (rlen) {
            size_t off = 0; pickup_blocked = false;
            while (rlen - off >= 4) {
                uint32_t len;
                memcpy(&len, rbuf + off, 4);
                if (len < 1 || len > MAX_FRAME) { set_error(SST_FAIL_SOCKET,"bad frame from relay"); goto out; }
                if (rlen - off < 4 + len) break;
                if (rbuf[off + 4] == T_PICKUP) {
                    pthread_mutex_lock(&mu);
                    pickup_blocked = pickup_n == PICKUP_QUEUE;
                    pthread_mutex_unlock(&mu);
                    if (pickup_blocked) break; // bounded TCP backpressure, never drop an award
                }
                on_frame(rbuf[off + 4], rbuf + off + 5, len - 1);
                off += 4 + len;
            }
            memmove(rbuf, rbuf + off, rlen - off);
            rlen -= off;
            if (status == SST_FAILED || rejected_retry) goto out;
        }
    }
out:
    pthread_mutex_lock(&mu);
    sock = SST_INVALID_SOCKET;
    if (udp_sock!=SST_INVALID_SOCKET) sst_socket_close(udp_sock);
    udp_sock=SST_INVALID_SOCKET; udp_active=udp_offered=false; udp_clear_live();
    memset(players, 0, sizeof players); sst_rig_remote_reset(); publish_players(); // no LEAVE follows for these players
    in_n = enemy_n = motion_n = anim_n = chest_n = prop_n = prop_event_n = 0; motion_incumbent_at = 0; motion_eligible_since = 0; world_request = false;
    forget_pickups(0);
    refresh_active = refresh_done = 0;
    catchup_abort(); // a partial catch-up never completes; the next handshake starts a new one
    memset(in_flag_slots, 0, sizeof in_flag_slots); clear_spill(); recovery_needed = false;
    pthread_mutex_unlock(&mu);
    sst_socket_close(fd);
}

static void *net_main(void *arg) {
    (void)arg;
    static const int backoff_s[] = {1, 2, 4, 8, 15, 30};
    int attempt = 0;
    while (running) {
        status = SST_CONNECTING;
        SstSocket fd = dial();
        if (fd != SST_INVALID_SOCKET) {
            uint64_t t0 = sst_now_ms();
            pthread_mutex_lock(&mu); unsigned welcomed = handshakes; pthread_mutex_unlock(&mu);
            run_connection(fd);
            // A completed handshake proves the host is reachable: restart the backoff so
            // repeated short sessions (flaky links, host restarts) retry after one second.
            pthread_mutex_lock(&mu); welcomed = handshakes != welcomed; pthread_mutex_unlock(&mu);
            if (welcomed || sst_now_ms() - t0 > 60000) attempt = 0;
        }
        if(!running)break;
        pthread_mutex_lock(&mu);consecutive_failures++;pthread_mutex_unlock(&mu);
        if (status == SST_FAILED || !cfg.auto_reconnect) { if (status != SST_FAILED) status = SST_OFFLINE; break; }
        status = SST_CONNECTING;
        int wait = backoff_s[attempt < 5 ? attempt : 5];
        attempt++;
        phase=SST_PHASE_BACKOFF;
        pthread_mutex_lock(&mu);retry_at=sst_now_ms()+(uint64_t)wait*1000;netdiag_note_locked();pthread_mutex_unlock(&mu);
        sst_debug_log(SST_DBG_NET,"retrying in %d s",wait);
        for (int i = 0; i < wait * 10 && running; i++) { usleep(100000); sst_netdiag_flush(sst_now_ms(), false); }
    }
    phase=SST_PHASE_IDLE;
    if (!running) status = SST_OFFLINE;
    netdiag_note();
    if (!running) sst_netdiag_event("networking stopped");
    sst_netdiag_flush(sst_now_ms(), true);
    return NULL;
}

static atomic_uint join_serial;
uint32_t sst_net_join_serial(void) { return join_serial; }
void sst_net_start(const SstConfig *c) {
    sst_net_stop();
    join_serial++;
    if (!c || !c->port || !c->host[0] || !memchr(c->host,0,sizeof c->host)) {
        sst_net_set_offline_error(SST_FAIL_ADDRESS,"Invalid host address or port");return;
    }
    if (!sst_socket_init()) { set_error(SST_FAIL_SOCKET,"Could not initialize networking: %s",sst_socket_strerror(errno)); status=SST_FAILED; return; }
    pthread_mutex_lock(&mu); cfg = *c; pthread_mutex_unlock(&mu);
#ifdef _WIN32
    bool random = true;
    for (unsigned i=0;i<4;i++) {
        unsigned value;
        if (rand_s(&value)) { random=false; break; }
        memcpy(session+i*4,&value,4);
    }
    if (!random) {
        uint64_t t=sst_now_ms() ^ (uint64_t)(uintptr_t)&cfg;
        uint64_t other=((uint64_t)GetCurrentProcessId()<<32) ^ GetTickCount64();
        memcpy(session,&t,8); memcpy(session+8,&other,8);
    }
#else
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f || fread(session, 1, sizeof session, f) != sizeof session) {
        uint64_t t = sst_now_ms() ^ (uint64_t)(uintptr_t)&cfg;
        memcpy(session, &t, 8);
    }
    if (f) fclose(f);
#endif
    pthread_mutex_lock(&mu);
    last_error[0] = 0;
    my_id = 0;
    have_scene = false;
    out_n = in_n = 0;
    memset(out_flag_slots, 0, sizeof out_flag_slots); memset(in_flag_slots, 0, sizeof in_flag_slots); clear_spill();
    recovery_needed = false; recovery_at = 0; queue_recoveries = 0;
    enemy_n = motion_n = anim_n = chest_n = prop_n = prop_event_n = 0; motion_incumbent_at = 0; motion_eligible_since = 0; world_request = false;
    forget_pickups(0);
    prop_rate_at = 0; prop_carries = prop_places = 0;
    refresh_active = refresh_done = 0;
    { uint32_t serial = catchup.serial; memset(&catchup, 0, sizeof catchup); catchup.serial = serial; catchup_token = 0; }
    memset(players, 0, sizeof players); sst_rig_remote_reset(); publish_players(); // no LEAVE follows for these players
    failure=SST_FAIL_NONE;attempts=consecutive_failures=handshakes=0;retry_at=handshake_at=0;
    connect_timeout_ms=env_ms("SST_CONNECT_TIMEOUT_MS",5000);
    handshake_timeout_ms=env_ms("SST_HANDSHAKE_TIMEOUT_MS",10000);
    pthread_mutex_unlock(&mu);
    status = SST_CONNECTING;
    phase=SST_PHASE_RESOLVE;
    sst_debug_log(SST_DBG_NET,"joining (protocol %d, UDP %s, reconnect %s)",SST_PROTO,c->use_udp?"on":"off",c->auto_reconnect?"on":"off");
    // The address itself never reaches the file (it may be a home IP); only that one was given.
    sst_netdiag_session();
    sst_netdiag_event("join: protocol %d, host set, port %u, UDP %s, reconnect %s",SST_PROTO,(unsigned)c->port,
                      c->use_udp?"on":"off",c->auto_reconnect?"on":"off");
    netdiag_note();
    running = true;
    int err = pthread_create(&thread, NULL, net_main, NULL);
    if (err) { running = false;phase=SST_PHASE_IDLE;set_error(SST_FAIL_SOCKET,"Could not start networking: %s", strerror(err)); status = SST_FAILED; }
}

void sst_net_stop(void) {
    if (!running) return;
    running = false;
    pthread_join(thread, NULL);
    status = SST_OFFLINE;
    phase=SST_PHASE_IDLE;sst_debug_log(SST_DBG_NET,"networking stopped");
}

void sst_net_set_offline_error(SstNetFailure kind,const char *text) {
    if(status==SST_ONLINE || status==SST_CONNECTING)return;
    sst_net_stop();
    set_error(kind,"%s",text?text:"Invalid host address");
    status=SST_OFFLINE;phase=SST_PHASE_IDLE;
}
const char *sst_net_phase_name(SstNetPhase p) {
    static const char *const names[]={"idle","resolving address","TCP connect","protocol handshake","online","waiting to retry"};
    return (unsigned)p<sizeof names/sizeof *names?names[p]:"?";
}
const char *sst_net_failure_hint(SstNetFailure f) {
    switch(f) {
    case SST_FAIL_NONE:return "";
    case SST_FAIL_ADDRESS:return "Enter a valid host address and port, for example 192.0.2.1:7623.";
    case SST_FAIL_RESOLVE:return "The host name could not be resolved. Check its spelling or use the host's current numeric IPv4 address.";
    case SST_FAIL_CONNECT_TIMEOUT:return "No TCP reply arrived before any co-op handshake. Check the host's public address, its router forward of TCP 7623 (or the chosen port) and Windows Firewall. Behind carrier-grade NAT, use a launcher room code instead; save files cannot cause this.";
    case SST_FAIL_CONNECT_REFUSED:return "The TCP connection was refused. Confirm the host pressed Host game, the port (TCP 7623 by default), its router forward and firewall. If forwarding cannot work, use a launcher room code.";
    case SST_FAIL_CONNECT_UNREACHABLE:return "No network route was available. Check your connection and routing or VPN settings.";
    case SST_FAIL_CONNECT_OTHER:case SST_FAIL_SOCKET:return "A local socket error occurred. Inspect the connection error and developer diagnostics.";
    case SST_FAIL_HANDSHAKE_TIMEOUT:return "TCP connected, but no valid co-op welcome arrived. Check the listening program, host responsiveness and matching builds.";
    case SST_FAIL_REJECTED:return "The host rejected the join. Check its message and match the build/protocol, Room and Team.";
    case SST_FAIL_CLOSED:return "The connection closed. Check whether the host is still hosting and reachable.";
    case SST_FAIL_SILENT:return "No host traffic arrived for 20 seconds. Check the host's responsiveness and network connection.";
    }
    return "";
}
SstNetDiag sst_net_diag(void) {
    SstNetDiag d={0};uint64_t now=sst_now_ms();pthread_mutex_lock(&mu);
    d.status=status;d.phase=phase;d.failure=failure;
    snprintf(d.host,sizeof d.host,"%s",cfg.host);d.port=cfg.port;d.protocol=SST_PROTO;
    d.my_id=status==SST_ONLINE?my_id:0;d.auto_reconnect=cfg.auto_reconnect;d.use_udp=cfg.use_udp;
    sst_utf8_copy(d.last_error,sizeof d.last_error,last_error);
    d.attempts=attempts;d.consecutive_failures=consecutive_failures;d.handshakes=handshakes;
    d.next_retry_in_ms=phase==SST_PHASE_BACKOFF && retry_at>now?retry_at-now:0;
    d.has_handshake=handshakes>0;d.since_handshake_ms=handshakes && now>=handshake_at?now-handshake_at:0;
    d.connect_timeout_ms=connect_timeout_ms;d.handshake_timeout_ms=handshake_timeout_ms;
    d.udp_probes_sent=udp_probes_sent;d.udp_probes_acked=udp_probes_acked;
    d.enemy_events=enemy_rx_n;d.motion_updates=motion_rx_n;
    d.has_enemy_rx=enemy_rx_at!=0;d.has_motion_rx=motion_rx_at!=0;
    d.enemy_rx_age_ms=enemy_rx_at && now>=enemy_rx_at?now-enemy_rx_at:0;
    d.motion_rx_age_ms=motion_rx_at && now>=motion_rx_at?now-motion_rx_at:0;
    d.udp_state=sst_udp_state(cfg.use_udp,status==SST_ONLINE,handshakes && now>=handshake_at?now-handshake_at:0,
                              udp_offered,udp_active,udp_probes_sent,udp_probes_acked);
    d.session_full=failure==SST_FAIL_REJECTED && !strncmp(last_error,"Session full",12);
    catchup_settle(now);d.catchup=catchup;
    pthread_mutex_unlock(&mu);return d;
}
const char *sst_net_diag_hint(const SstNetDiag *d) {
    if (!d) return "";
    if (d->session_full)
        return d->auto_reconnect ? "The session already has 4 players, the most co-op supports. Retrying until a player leaves."
                                 : "The session already has 4 players, the most co-op supports. Join again after a player leaves.";
    // Host controls (sst_host.h): final rejections that no build, Room or Team change fixes.
    if (d->failure == SST_FAIL_REJECTED && !strncmp(d->last_error, "Removed by the host", 19))
        return "The host removed you from the session. Not reconnecting automatically; ask the host before joining again.";
    if (d->failure == SST_FAIL_REJECTED && !strncmp(d->last_error, "Session locked by the host", 26))
        return "The host locked the session to new players. Ask the host to unlock it, then join again.";
    return sst_net_failure_hint(d->failure);
}

SstStatus sst_net_status(char *why, int why_size) {
    if (why && why_size > 0) { pthread_mutex_lock(&mu); sst_utf8_copy(why, (size_t)why_size, last_error); pthread_mutex_unlock(&mu); }
    return status;
}
uint16_t sst_net_my_id(void) {
    pthread_mutex_lock(&mu);
    uint16_t id = status == SST_ONLINE ? my_id : 0;
    pthread_mutex_unlock(&mu);
    return id;
}
uint32_t sst_net_generation(void) { return atomic_load(&generation); }
void sst_net_session_key(char *out, size_t cap) {
    if (!out || !cap) return;
    pthread_mutex_lock(&mu);
    snprintf(out, cap, "%s:%u/%s/%s", cfg.host, (unsigned)cfg.port, cfg.room, cfg.team);
    pthread_mutex_unlock(&mu);
}
SstConnectionStats sst_net_stats(void) {
    pthread_mutex_lock(&mu);
    SstConnectionStats s = {0};
    if (status == SST_ONLINE && sock != SST_INVALID_SOCKET) {
        s.online = true; s.has_rtt = have_rtt; s.rtt_ms = round_trip_ms;
        uint64_t now = sst_now_ms();
        s.last_packet_age_ms = packet_at && now >= packet_at ? now - packet_at : 0;
        s.queued_bytes = send_len;
        s.queue_recoveries = queue_recoveries;
        s.udp_available=udp_offered; s.udp_active=udp_active && udp_scene!=0;
        s.udp_sent=udp_sent; s.udp_received=udp_received; s.udp_fallbacks=udp_fallbacks;
    }
    pthread_mutex_unlock(&mu); return s;
}

void sst_net_send_scene(const SstScene *s) {
    pthread_mutex_lock(&mu);
    forget_props(0); prop_rate_at = 0; prop_carries = prop_places = 0;
    // A (same-area) SCENE ends this client's incumbency, exactly as the host and relay forget it.
    motion_incumbent_at = 0; motion_eligible_since = 0;
    // Pickup commits and directed no-award ACKs survive ordinary area changes.
    my_scene = *s;
    have_scene = true;
    if (sock != SST_INVALID_SOCKET && status == SST_ONLINE) { queue_scene_entry(s); udp_scene_request(); }
    pthread_mutex_unlock(&mu);
}

void sst_net_send_pose(const SstPose *p) {
    pthread_mutex_lock(&mu);
    if (sock != SST_INVALID_SOCKET && status == SST_ONLINE &&
        ((udp_active && udp_scene) || send_len < 64 * 1024)) {
        Buf b = {.n = 0}; put_pose(&b, p); queue_live(T_POSE, &b,0);
        // Also a 10 Hz reliable copy while UDP carries movement: UDP can starve or lose
        // datagrams, and a stale pose hides the avatar and splits enemy owner election.
        static uint64_t tcp_pose_at;
        uint64_t now = sst_now_ms();
        if (udp_active && udp_scene && now - tcp_pose_at >= 100 && send_len < 4 * 1024 && queue_frame(T_POSE, &b))
            tcp_pose_at = now;
    }
    pthread_mutex_unlock(&mu);
}

// Live/droppable streamed skeleton (TCP only; too large for movement datagrams).
// Skipped under backpressure so it can never delay reliable gameplay frames.
void sst_net_send_skeleton(const uint8_t *body, size_t count) {
    if (!body || !count || count > SST_RIG_SEGMENT_MAX) return;
    pthread_mutex_lock(&mu);
    if (sock != SST_INVALID_SOCKET && status == SST_ONLINE && send_len < 4 * 1024)
        queue_bytes(T_SKEL, body, count);
    pthread_mutex_unlock(&mu);
}

void sst_net_send_flag(uint8_t kind, uint16_t index, uint8_t value) {
    pthread_mutex_lock(&mu);
    if (sock != SST_INVALID_SOCKET && status == SST_ONLINE) {
        Buf b = {.n = 0}; put8(&b, kind); put16(&b, index); put8(&b, value); queue_frame(T_FLAG, &b);
    } else {
        queue_flag(out_flags, &out_n, out_flag_slots, (Flag){.kind = kind, .index = index, .value = value});
    }
    pthread_mutex_unlock(&mu);
}

int sst_net_players(SstPlayer *out, int max) {
    int n = 0;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < SST_MAX_PLAYERS && n < max; i++) if (players[i].active) out[n++] = players[i];
    pthread_mutex_unlock(&mu);
    return n;
}

void sst_net_poll_flags(SstFlagFn fn, void *user) {
    static Flag local[FLAG_QUEUE];
    pthread_mutex_lock(&mu);
    int n = in_n;
    memcpy(local, in_flags, n * sizeof *local);
    in_n = 0;
    n += take_spill(local + n, FLAG_QUEUE - n); // a replay's excess, one queue's worth per frame
    memset(in_flag_slots, 0, sizeof in_flag_slots); recover_after_drain();
    flags_polled_at = sst_now_ms(); catchup_settle(flags_polled_at);
    pthread_mutex_unlock(&mu);
    for (int i = 0; i < n; i++) fn(local[i].kind, local[i].index, local[i].value, local[i].from, user);
}

void sst_net_request_world(void) {
    pthread_mutex_lock(&mu);
    if (status == SST_ONLINE) {
        Buf b = {0}; queue_frame(T_WORLD_REQUEST, &b); queue_frame(T_RESYNC, &b);
    }
    pthread_mutex_unlock(&mu);
}
uint32_t sst_net_request_world_tracked(void) {
    pthread_mutex_lock(&mu);
    uint32_t token = 0;
    if (status == SST_ONLINE && !recovery_needed && send_len <= 64 * 1024) {
        if (!++refresh_serial) ++refresh_serial;
        token = refresh_active = refresh_serial; refresh_done = 0;
        if (catchup_receiving()) catchup_token = token; // the host now acknowledges only this token
        Buf b = {0}; put32(&b, token); queue_frame(T_WORLD_REQUEST, &b);
        b.n = 0; queue_frame(T_RESYNC, &b);
    }
    pthread_mutex_unlock(&mu);
    return token;
}
SstWorldRefresh sst_net_world_refresh(uint32_t token) {
    pthread_mutex_lock(&mu);
    SstWorldRefresh state = !token || status != SST_ONLINE || token != refresh_active || recovery_needed ?
        SST_REFRESH_INVALID : refresh_done != token || in_n || in_spill_n || chest_n ? SST_REFRESH_WAITING : SST_REFRESH_READY;
    pthread_mutex_unlock(&mu);
    return state;
}
bool sst_net_take_world_request(void) {
    pthread_mutex_lock(&mu);
    bool v = world_request; world_request = false;
    pthread_mutex_unlock(&mu);
    return v;
}
void sst_net_send_enemy(const SstEnemyEvent *e) {
    pthread_mutex_lock(&mu);
    if (status == SST_ONLINE && sock != SST_INVALID_SOCKET) {
        Buf b = {0}; putstr(&b, e->scene.stage); put8(&b, e->scene.room); put8(&b, e->scene.layer);
        put32(&b, (uint32_t)e->key); put32(&b, (uint32_t)(e->key >> 32));
        put32(&b, e->sequence); put16(&b, e->profile); put16(&b, e->damage);
        put16(&b, e->health); put8(&b, e->snapshot ? 1 : 0);
        queue_frame(T_ENEMY, &b);
    }
    pthread_mutex_unlock(&mu);
}
void sst_net_poll_enemies(SstEnemyFn fn, void *user) {
    SstEnemyEvent events[512];
    pthread_mutex_lock(&mu);
    int n = enemy_n; memcpy(events, in_enemies, n * sizeof *events); enemy_n = 0;
    recover_after_drain();
    pthread_mutex_unlock(&mu);
    for (int i = 0; i < n; i++) fn(&events[i], user);
}
void sst_net_send_motion(const SstEnemyMotion *m) {
    if (!sst_motion_valid(m)) return;
    pthread_mutex_lock(&mu);
    if (status == SST_ONLINE && sock != SST_INVALID_SOCKET &&
        ((udp_active && udp_scene) || send_len < 64 * 1024)) {
        Buf b = {0}; putstr(&b, m->scene.stage); put8(&b, m->scene.room); put8(&b, m->scene.layer);
        put32(&b, (uint32_t)m->key); put32(&b, (uint32_t)(m->key >> 32));
        put32(&b, m->sequence); put16(&b, m->profile);
        for (int i = 0; i < 3; i++) putf(&b, m->pos[i]);
        for (int i = 0; i < 3; i++) put16(&b, (uint16_t)m->rot[i]);
        for (int i = 0; i < 3; i++) putf(&b, m->velocity[i]);
        queue_live(T_MOTION, &b,m->key);
        // Self-incumbency follows the election (the host's motion_owner rule), not merely our own sends.
        // A relayed MOTION from another player is the host's acceptance of that player: while it is live
        // and eligible the host drops ours, so a send of ours (e.g. later in the same tick the election
        // ran) must not overwrite that evidence, or this client keeps electing itself while the host
        // discards its packets. An ineligible incumbent (paused, in an event) does not hold the area.
        uint64_t now_ms = sst_now_ms();
        uint16_t incumbent = live_motion_incumbent(&m->scene, now_ms);
        if (sst_motion_owner_sticky(my_id, true, &m->scene, cfg.team, players, SST_MAX_PLAYERS, now_ms, incumbent) == my_id)
            note_motion_incumbent(my_id, &m->scene, now_ms);
    }
    pthread_mutex_unlock(&mu);
}
void sst_net_poll_motion(SstMotionFn fn, void *user) {
    SstEnemyMotion batch[512];
    pthread_mutex_lock(&mu);
    int n = motion_n; memcpy(batch, in_motion, n * sizeof *batch); motion_n = 0;
    pthread_mutex_unlock(&mu);
    if (fn) for (int i = 0; i < n; i++) fn(&batch[i], user);
}
void sst_net_send_anim(const SstEnemyAnim *a) {
    uint8_t body[SST_ANIM_WIRE_MAX];
    size_t n = sst_anim_encode(a, body, sizeof body);
    if (!n) return;
    pthread_mutex_lock(&mu);
    // TCP only (state changes should arrive in order); dropped under backpressure.
    if (status == SST_ONLINE && sock != SST_INVALID_SOCKET && send_len < 8 * 1024)
        queue_bytes(T_ANIM, body, n);
    pthread_mutex_unlock(&mu);
}
void sst_net_poll_anim(SstAnimFn fn, void *user) {
    SstEnemyAnim batch[512];
    pthread_mutex_lock(&mu);
    int n = anim_n; memcpy(batch, in_anim, n * sizeof *batch); anim_n = 0;
    pthread_mutex_unlock(&mu);
    if (fn) for (int i = 0; i < n; i++) fn(&batch[i], user);
}
void sst_net_send_prop(const SstProp *prop) {
    if (!sst_prop_valid(prop)) return;
    pthread_mutex_lock(&mu);
    uint64_t now = sst_now_ms();
    if (now < prop_rate_at || now - prop_rate_at >= 1000) {
        prop_rate_at = now; prop_carries = prop_places = 0;
    }
    unsigned *count = prop->phase == SST_PROP_PLACE ? &prop_places : &prop_carries;
    unsigned limit = prop->phase == SST_PROP_PLACE ? 16 : 30;
    // Placement has its own rate allowance and an extra bounded queue reserve:
    // a busy carry stream cannot consume the transition's send allowance.
    size_t budget = prop->phase == SST_PROP_PLACE ? 128 * 1024 : 64 * 1024;
    if (status == SST_ONLINE && sock != SST_INVALID_SOCKET && have_scene &&
        sst_world_same_area(&my_scene, &prop->scene) && send_len < budget && *count < limit) {
        Buf body = {0};
        body.n = sst_prop_encode(prop, body.b, sizeof body.b);
        if (body.n) { queue_frame(T_PROPS_ALL, &body); (*count)++; }
    }
    pthread_mutex_unlock(&mu);
}
void sst_net_poll_props(SstPropFn fn, void *user) {
    SstProp batch[PROP_QUEUE];
    int count = 0;
    pthread_mutex_lock(&mu);
    uint64_t now = sst_now_ms();
    for (int i = 0; i < prop_n; i++)
        if (prop_source_current(&in_props[i], now)) batch[count++] = in_props[i];
    prop_n = 0;
    pthread_mutex_unlock(&mu);
    if (fn) for (int i = 0; i < count; i++) fn(&batch[i], user);
}
bool sst_net_send_prop_event(const SstProp *event) {
    if (!sst_prop_event_valid(event) || (event->phase != SST_PROP_THROW &&
        event->phase != SST_PROP_BREAK && event->phase != SST_PROP_DROP)) return false;
    bool queued = false;
    pthread_mutex_lock(&mu);
    uint64_t now = sst_now_ms();
    if (now < prop_rate_at || now - prop_rate_at >= 1000) {
        prop_rate_at = now; prop_carries = prop_places = 0;
    }
    // THROW shares the carry allowance; DROP/BREAK share the placement reserve.
    bool flight = event->phase == SST_PROP_THROW;
    unsigned *count = flight ? &prop_carries : &prop_places;
    unsigned limit = flight ? 30 : 16;
    size_t budget = flight ? 64 * 1024 : 128 * 1024;
    if (status == SST_ONLINE && sock != SST_INVALID_SOCKET && have_scene &&
        sst_world_same_area(&my_scene, &event->scene) && send_len < budget && *count < limit) {
        Buf body = {0};
        body.n = sst_prop_event_encode(event, body.b, sizeof body.b);
        if (body.n) { size_t before = send_len; queue_frame(T_PROP_EVENT, &body); queued = send_len > before; }
        if (queued) (*count)++;
    }
    pthread_mutex_unlock(&mu);
    return queued;
}
void sst_net_poll_prop_events(SstPropFn fn, void *user) {
    SstProp batch[PROP_EVENT_QUEUE];
    int count = 0;
    pthread_mutex_lock(&mu);
    uint64_t now = sst_now_ms();
    for (int i = 0; i < prop_event_n; i++)
        if (prop_event_current(&in_prop_events[i], now, false)) batch[count++] = in_prop_events[i];
    prop_event_n = 0;
    pthread_mutex_unlock(&mu);
    if (fn) for (int i = 0; i < count; i++) fn(&batch[i], user);
}
bool sst_net_send_pickup(const SstPickup *pickup) {
    if (!sst_pickup_valid(pickup)) return false;
    bool queued = false;
    pthread_mutex_lock(&mu);
    if (status == SST_ONLINE && sock != SST_INVALID_SOCKET && have_scene &&
        sst_world_same_area(&my_scene, &pickup->scene) && send_len < 128 * 1024) {
        Buf body = {0};
        body.n = sst_pickup_encode(pickup, body.b, sizeof body.b);
        if (body.n) { size_t before = send_len; queue_frame(T_PICKUP, &body); queued = send_len > before; }
    }
    pthread_mutex_unlock(&mu);
    return queued;
}
void sst_net_poll_pickups(SstPickupFn fn, void *user) {
    SstPickupCommit batch[PICKUP_QUEUE]; unsigned count = 0;
    pthread_mutex_lock(&mu);
    uint64_t now = sst_now_ms();
    for (unsigned i = 0; i < pickup_n; i++)
        if (pickup_source_current(&in_pickups[i], now, false)) batch[count++] = in_pickups[i];
    pickup_n = 0;
    pthread_mutex_unlock(&mu);
    if (fn) for (unsigned i = 0; i < count; i++) fn(&batch[i], user);
}
void sst_net_poll_pickup_refusals(SstPickupRefusalFn fn, void *user) {
    SstPickup batch[PICKUP_REFUSAL_QUEUE]; unsigned count;
    pthread_mutex_lock(&mu);
    count = refusal_n; memcpy(batch, in_refusals, count * sizeof *batch); refusal_n = 0;
    pthread_mutex_unlock(&mu);
    if (fn) for (unsigned i = 0; i < count; i++) fn(&batch[i], user);
}
void sst_net_send_chest(const SstChestReward *r) {
    if (!sst_chest_valid(r)) return;
    pthread_mutex_lock(&mu);
    if (status == SST_ONLINE && sock != SST_INVALID_SOCKET) {
        Buf b = {0}; put16(&b, r->index); put16(&b, r->item); queue_frame(T_CHEST, &b);
    }
    pthread_mutex_unlock(&mu);
}
void sst_net_poll_chests(SstChestFn fn, void *user) {
    SstChestReward batch[SST_CHESTS];
    pthread_mutex_lock(&mu);
    int n = chest_n; memcpy(batch, in_chests, n * sizeof *batch); chest_n = 0; catchup_settle(sst_now_ms());
    pthread_mutex_unlock(&mu);
    if (fn) for (int i = 0; i < n; i++) fn(&batch[i], user);
}
uint16_t sst_net_motion_owner(const SstScene *scene, bool eligible) {
    // Judge ourselves exactly as peers judge us from our pose flags (sst_motion_eligible): motion
    // enabled and no event/boss bit. Otherwise a player in an event elects itself while everyone
    // else skips it, and two clients both drive the same enemies.
    eligible = eligible && sst_motion_enabled() && !(sst_world_pose_flags() & 0xc0);
    pthread_mutex_lock(&mu);
    uint64_t now_ms = sst_now_ms();
    uint16_t incumbent = live_motion_incumbent(scene, now_ms);
    bool listening = sst_motion_join_listening(&motion_eligible_since, &motion_eligible_scene, my_id, eligible,
                                               scene, now_ms, incumbent);
    uint16_t owner = status == SST_ONLINE ?
        sst_motion_join_owner(my_id, eligible, listening, scene, cfg.team, players, SST_MAX_PLAYERS, now_ms, incumbent) : 0;
    static uint64_t traced;
    if (getenv("SST_TRACE") && now_ms - traced >= 2000) {
        traced = now_ms;
        fprintf(stderr, "[sst-motion-elect] me=%u eligible=%d owner=%u team='%s' area=%s/%u/%u udp_active=%d send_len=%zu my_epoch=%u rx=%u drop mine=%u peer=%u epoch=%u area=%u\n",
                my_id, eligible, owner, cfg.team, scene ? scene->stage : "-", scene ? scene->room : 0, scene ? scene->layer : 0,
                udp_active, send_len, udp_scene, udp_received, udp_drop_mine, udp_drop_peer, udp_drop_epoch, udp_drop_area);
        for (int i = 0; i < SST_MAX_PLAYERS; i++) {
            const SstPlayer *q = &players[i];
            if (!q->active || !q->id || q->id == my_id) continue;
            fprintf(stderr, "[sst-motion-elect]  peer=%u team='%s' area=%s/%u/%u epoch=%u has_pose=%d flags=0x%02x health=%u age=%lld\n",
                    q->id, q->team, q->scene.stage, q->scene.room, q->scene.layer, q->udp_scene, q->has_pose, q->pose.equip_flags,
                    q->pose.health, q->has_pose ? (long long)(now_ms - q->pose_time_ms) : -1LL);
        }
    }
    pthread_mutex_unlock(&mu);
    return owner;
}
bool sst_net_can_catchup(const SstPlayer *peer) {
    pthread_mutex_lock(&mu);
    bool ok = status == SST_ONLINE && sst_world_catchup_allowed(peer, cfg.team, sst_now_ms());
    pthread_mutex_unlock(&mu); return ok;
}
bool sst_net_can_request_catchup(const SstPlayer *peer) {
    pthread_mutex_lock(&mu);
    bool ok = status == SST_ONLINE && sst_world_catchup_request_allowed(peer, cfg.team);
    pthread_mutex_unlock(&mu); return ok;
}
