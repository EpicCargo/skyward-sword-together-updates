#include "sst_host.h"
#include "sst_net.h"
#include "sst_socket.h"
#include "sst_enemy_motion.h"
#include "sst_enemy_anim.h"
#include "sst_udp.h"
#include "sst_props.h"
#include "sst_pickup.h"
#include "sst_debug.h"
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { HELLO = 1, WELCOME, JOIN, LEAVE, HOST_ERROR, PING, PONG, SCENE = 0x10, POSE, SKEL,
       FLAG = 0x20, WORLD_REQUEST, RESYNC, CHEST, WORLD_DONE, ENEMY = 0x30, MOTION = 0x31, PROP = 0x32,
       PICKUP = 0x33, PROPS_ALL = 0x34, ANIM = SST_ANIM_TYPE, PROP_EVENT = 0x36 };
#define CONNECTIONS 8 // includes pending handshakes and a reconnect replacing an old socket
#define FRAME_MAX 512
#define TX_MAX (128 * 1024)
#define HISTORY 32

typedef struct {
    SstSocket fd;
    uint16_t id;
    char name[SST_STR], team[SST_STR];
    uint8_t session[16];
    SstScene scene;
    uint8_t pose[36];
    bool has_pose;
    uint8_t rx[FRAME_MAX + 4], tx[TX_MAX];
    size_t rx_n, tx_n;
    uint64_t last_rx, last_pose, last_request;
    // WORLD_REQUEST replay cursors (see catchup()): the next chest index / flag key and how many
    // are still owed. A request in the middle of a pass extends it to one full turn from the cursor.
    unsigned chest_at, chest_left, flag_at, flag_left;
    bool world_snapshot; // the replay's teammate poses and area pickup receipts are still owed
    uint32_t world_cookie; // acknowledge only after the complete incremental flag replay
    unsigned done_left; // flag keys still owed before world_cookie's WORLD_DONE
    // Live FLAG forwards deferred while this queue was at least half full (or earlier ones still
    // owed): catchup() re-sends every cached key in [defer_lo, defer_hi] as sender 0, merged.
    bool flag_defer;
    uint32_t defer_lo, defer_hi;
    bool closing;
    uint8_t udp_token[16];
    bool udp_offered, udp_ready, udp_scene_ready;
    struct sockaddr_in tcp_address, udp_address;
    uint32_t udp_rx_seq, udp_probe_seq, udp_tx_seq, udp_scene, udp_cookie, udp_probe;
    uint64_t udp_at, udp_probe_at;
    SstUdpBudget udp_budget;
    uint64_t prop_rate_at;
    unsigned prop_carries, prop_places;
    bool pickup_seen;
    SstPickup pickup_last;
    uint64_t motion_accepted_at; // last relayed enemy MOTION: makes this peer the sticky incumbent
    uint64_t motion_spill_at, motion_spill_key, motion_spill_probe; // budget-starved MOTION sent to this peer over TCP
    bool motion_spill_probing;
    uint64_t pose_spill_at[CONNECTIONS]; // per sender slot: last budget-starved POSE sent over TCP
    uint64_t joined_at, kick_at; // WELCOME time of this connection; when the host removed it
    bool kicked;
} Peer;
typedef struct {
    uint8_t session[16];
    uint16_t id;
} Identity;
// Who a host control applies to. The session id is new on every manual Join, so a session the
// host has never seen is also matched by name + team from HELLO (no account exists; see hello()).
typedef struct {
    uint8_t session[16];
    char name[SST_STR], team[SST_STR];
} Player;
#define REMOVED 16
typedef struct {
    SstSocket listener, udp;
    uint32_t scene_serial;
    uint16_t next_id;
    char room[SST_STR];
    Peer peer[CONNECTIONS];
    Identity history[HISTORY];
    unsigned next_history;
    // One co-op team per hosted game. Keep the full u16 flag-index range without truncation.
    uint8_t flags[16 * 65536];
    uint16_t chests[SST_CHESTS];
    SstPickupHost pickups;
    SstPropArbiter props; // optional object arbitration; never persisted or flag-cached
    // Host controls (worker-owned copies of the requests in `control`).
    bool locked;
    Player admitted[CONNECTIONS]; // players joined when the lock was set, minus removed ones
    unsigned admitted_n;
    struct { Player who; uint64_t at; } removed[REMOVED]; // refused for SST_HOST_KICK_HOLD_MS
    unsigned next_removed;
} Host;
static Host *host;
static pthread_t worker;
static atomic_bool running;
static uint16_t bound_port;
static char bound_address[INET_ADDRSTRLEN];
_Static_assert(SST_HOST_TEXT == SST_STR, "host roster strings match the wire limit");
// UI-thread requests and the worker's published roster. The worker never holds this while
// touching sockets; the UI never touches Host.
static pthread_mutex_t control = PTHREAD_MUTEX_INITIALIZER;
static struct {
    bool locked;
    struct { uint16_t id; char reason[SST_STR]; } kick[CONNECTIONS];
    unsigned kicks;
    SstHostPlayer roster[CONNECTIONS];
    size_t roster_n;
} ctl; // guarded by control
#ifdef SST_HOST_TEST_HOOKS
// Test-only seam: jump the ID counter to exercise wraparound without 65535 joins.
static atomic_uint test_next_id;
void sst_host_test_set_next_id(uint16_t id) { atomic_store(&test_next_id, id); }
#endif

typedef struct {
    uint8_t b[FRAME_MAX];
    size_t n;
} Packet;
static void u8(Packet *p, unsigned v) {
    p->b[p->n++] = (uint8_t)v;
}
static void u16(Packet *p, unsigned v) {
    u8(p, v);
    u8(p, v >> 8);
}
static void str(Packet *p, const char *s) {
    size_t n = sst_utf8_prefix(s, SST_STR - 1); // names and reasons keep whole characters
    u8(p, n);
    memcpy(p->b + p->n, s, n);
    p->n += n;
}
static unsigned rd16(const uint8_t *b) {
    return b[0] | (unsigned)b[1] << 8;
}
static uint32_t rd32(const uint8_t *b) {
    return rd16(b) | (uint32_t)rd16(b + 2) << 16;
}
static bool rdstr(const uint8_t *b, size_t n, size_t *off, char out[SST_STR]) {
    if (*off >= n)
        return false;
    unsigned k = b[(*off)++];
    if (k >= SST_STR || k > n - *off || memchr(b + *off, 0, k))
        return false;
    memcpy(out, b + *off, k);
    out[k] = 0;
    *off += k;
    return true;
}
static void queue(Peer *p, unsigned type, const uint8_t *b, size_t n) {
    if (p->fd == SST_INVALID_SOCKET || p->closing)
        return;
    if (p->tx_n + 5 + n > sizeof p->tx) {
        p->closing = true;
        return;
    }
    uint8_t *w = p->tx + p->tx_n;
    uint32_t len = n + 1;
    for (int i = 0; i < 4; i++)
        w[i] = (uint8_t)(len >> (8 * i));
    w[4] = type;
    memcpy(w + 5, b, n);
    p->tx_n += 5 + n;
}
static void packet(Peer *p, unsigned type, const Packet *b) {
    queue(p, type, b->b, b->n);
}
static void fail(Peer *p, const char *why) {
    sst_debug_log(SST_DBG_HOST,"host refused/closed player %u",p->id);
    Packet b = {0};
    str(&b, why);
    packet(p, HOST_ERROR, &b);
    p->closing = true;
}
static void udp_context(Peer *to, const Peer *source) {
    uint8_t b[10] = {source->id, source->id>>8};
    sst_udp_put32(b+2,source->udp_cookie); sst_udp_put32(b+6,source->udp_scene);
    queue(to,SST_UDP_SCENE,b,sizeof b);
}
static bool udp_live(Peer *p, uint64_t now) {
    return p->udp_ready && p->udp_scene_ready && p->udp_address.sin_port &&
        now-p->udp_at<SST_UDP_TIMEOUT;
}
static bool udp_send(Host *h, Peer *to, unsigned type, const uint8_t *body, size_t n) {
    uint8_t out[SST_UDP_MAX];
    size_t len=sst_udp_pack(out,to->udp_token,++to->udp_tx_seq,type,body,n);
    if (!len) return false;
    return sst_socket_sendto(h->udp,out,len,(void *)&to->udp_address,sizeof to->udp_address)==(ptrdiff_t)len;
}
static bool forward_reliable; // set while forwarding a frame that arrived over TCP
// How many UDP senders share `to`'s downlink bucket: the other players in its area whose
// movement can arrive over UDP (at least 1). See sst_udp_spend_share.
static unsigned udp_share(const Host *h, const Peer *to) {
    unsigned k = 0;
    for (int i = 0; i < CONNECTIONS; i++) {
        const Peer *o = &h->peer[i];
        if (o != to && o->id && o->fd != SST_INVALID_SOCKET && o->udp_scene_ready && sst_world_same_area(&o->scene, &to->scene)) k++;
    }
    return k ? k : 1;
}
// A starved UDP budget spills at most one MOTION per SST_UDP_MOTION_SPILL_MS to TCP. An owner
// sends all actors in one burst, so take the next higher actor key each time. Wrap to a lower key
// only once that key comes round again with nothing higher in between (a full burst passed), so
// the rotation does not depend on how far apart the owner's bursts are.
static bool motion_spill(Peer *to, const uint8_t *body, size_t n, uint64_t now) {
    size_t off = 1 + (size_t)body[0] + 2;
    if (!n || off + 8 > n || now < to->motion_spill_at || now - to->motion_spill_at < SST_UDP_MOTION_SPILL_MS) return false;
    uint64_t key = rd32(body + off) | (uint64_t)rd32(body + off + 4) << 32;
    if (key <= to->motion_spill_key) {
        if (!to->motion_spill_probing) { to->motion_spill_probing = true; to->motion_spill_probe = key; return false; }
        if (key != to->motion_spill_probe) return false;
    }
    to->motion_spill_at = now; to->motion_spill_key = key; to->motion_spill_probing = false;
    return true;
}
// A starved UDP budget spills at most one POSE per sender per SST_UDP_POSE_SPILL_MS to TCP.
static bool pose_spill(Peer *to, size_t from, uint64_t now) {
    if (from >= CONNECTIONS) return false;
    uint64_t *at = &to->pose_spill_at[from];
    if (*at && now >= *at && now - *at < SST_UDP_POSE_SPILL_MS) return false;
    *at = now;
    return true;
}
static void forward(Host *h, Peer *from, unsigned type, const uint8_t *body, size_t n) {
    Packet b = {0};
    u16(&b, from->id);
    memcpy(b.b + b.n, body, n);
    b.n += n;
    for (int i = 0; i < CONNECTIONS; i++) {
        Peer *to = &h->peer[i];
        if (to == from || !to->id || to->fd == SST_INVALID_SOCKET)
            continue;
        if (type == MOTION && to->tx_n >= TX_MAX / 2 && !udp_live(to,sst_now_ms())) continue;
        if (type == FLAG && (to->flag_defer || to->tx_n >= TX_MAX / 2)) { // paced like the replay
            uint32_t k = (uint32_t)body[0] * 65536 + rd16(body + 1);
            if (!to->flag_defer) { to->flag_defer = true; to->defer_lo = to->defer_hi = k; }
            else { if (k < to->defer_lo) to->defer_lo = k; if (k > to->defer_hi) to->defer_hi = k; }
            continue;
        }
        if (type == SKEL && to->tx_n >= 6 * 1024) continue; // replaceable: never let skeletons build a standing queue
        if (type == ANIM && to->tx_n >= 8 * 1024) continue;  // refreshed by the owner; droppable
        if (type == ANIM && strcmp(to->team, from->team)) continue;
        if ((type == POSE || type == SKEL || type == ANIM || type == ENEMY || type == MOTION || type == PROP || type == PROPS_ALL ||
             type == PROP_EVENT) && (strcmp(to->scene.stage, from->scene.stage) ||
                             to->scene.room != from->scene.room || to->scene.layer != from->scene.layer))
            continue;
        if ((type == PROP || type == PROPS_ALL || type == PROP_EVENT) && strcmp(to->team, from->team)) continue;
        if ((type==POSE || type==MOTION) && !(type==POSE && forward_reliable) && from->udp_scene_ready && udp_live(to,sst_now_ms())) {
            uint8_t live[128];
            live[0]=from->id; live[1]=from->id>>8;
            sst_udp_put32(live+2,from->udp_scene); sst_udp_put32(live+6,to->udp_scene);
            memcpy(live+10,body,n);
            if (sst_udp_spend_share(&to->udp_budget,sst_now_ms(),SST_UDP_HEADER+10+n,type==MOTION ? SST_UDP_POSE_RESERVE : 0,
                                    udp_share(h,to))) {
                if (udp_send(h,to,type,live,10+n) && type==MOTION) to->motion_spill_at=sst_now_ms(); // UDP still carries some
            }
            else if (type==POSE && to->tx_n < TX_MAX / 4 && pose_spill(to, (size_t)(from - h->peer), sst_now_ms()))
                packet(to, type, &b); // a starved UDP budget must not freeze avatars or owner election
            else if (type==MOTION && to->tx_n < TX_MAX / 4 && motion_spill(to, body, n, sst_now_ms()))
                packet(to, type, &b); // nor silence the elected owner: a bounded, rotating trickle
        } else packet(to, type, &b);
    }
}
static Packet scene_packet(const Peer *p) {
    Packet b = {0};
    u16(&b, p->id);
    str(&b, p->scene.stage);
    u8(&b, p->scene.room);
    u8(&b, p->scene.layer);
    u8(&b, p->scene.entrance);
    return b;
}
static bool motion_eligible(const Peer *p, uint64_t now) {
    return p->fd != SST_INVALID_SOCKET && p->id && !p->closing && p->has_pose &&
        sst_motion_eligible(p->pose[34],rd16(p->pose+30),p->last_pose,now);
}
static bool motion_owner(Host *h, Peer *p) {
    uint64_t now = sst_now_ms();
    if (!motion_eligible(p, now)) return false;
    SstMotionCandidate candidates[CONNECTIONS];int count=0;
    uint16_t incumbent=0; uint64_t incumbent_at=0;
    for (int i = 0; i < CONNECTIONS; i++) {
        Peer *o = &h->peer[i];
        if(!motion_eligible(o,now))continue;
        candidates[count++]=(SstMotionCandidate){.id=o->id,.team=o->team,.scene=&o->scene,
            .pose_ms=o->last_pose,.pose_flags=o->pose[34],.health=rd16(o->pose+30)};
        if (o->motion_accepted_at && o->motion_accepted_at <= now &&
            now - o->motion_accepted_at <= SST_MOTION_INCUMBENT_MS && o->motion_accepted_at > incumbent_at &&
            !strcmp(o->team,p->team) && sst_world_same_area(&o->scene,&p->scene)) {
            incumbent=o->id; incumbent_at=o->motion_accepted_at;
        }
    }
    return sst_motion_pick_owner_sticky(candidates,count,p->team,&p->scene,now,incumbent)==p->id;
}
static bool prop_eligible(const Peer *p, const SstProp *prop, uint64_t now) {
    int32_t ticks = (int32_t)(rd32(p->pose) - prop->pose_tick);
    // DROP only releases (the arbiter refuses it for an object someone else holds). Engine 0092
    // sends it the tick health reaches 0, inside the death event, so the health-0/event POSE can
    // arrive first; refusing it left the object held until freshness expiry or SCENE. BREAK ends
    // the object the same way (a breaker that dies or enters an event that tick): refused once, it
    // was never retried and peers kept a ghost. Boss, area, freshness and tick checks stay.
    bool release = prop->phase == SST_PROP_DROP || prop->phase == SST_PROP_BREAK;
    return p->has_pose && p->id && p->fd != SST_INVALID_SOCKET && !p->closing &&
        now >= p->last_pose && now - p->last_pose <= SST_PROP_FRESH_MS &&
        sst_udp_pose_valid(p->pose, sizeof p->pose) && (release || rd16(p->pose + 30) > 0) &&
        !(p->pose[34] & (release ? 0x80 : 0xc0)) &&
        ticks >= -45 && ticks <= 45 && sst_world_same_area(&p->scene, &prop->scene) &&
        !sst_world_boss_stage(prop->scene.stage);
}
static bool prop_rate(Peer *p, SstPropPhase phase, uint64_t now) {
    if (now < p->prop_rate_at || now - p->prop_rate_at >= 1000) {
        p->prop_rate_at = now; p->prop_carries = p->prop_places = 0;
    }
    unsigned *count = phase == SST_PROP_PLACE ? &p->prop_places : &p->prop_carries;
    unsigned limit = phase == SST_PROP_PLACE ? 16 : 30;
    if (*count >= limit) return false;
    (*count)++;
    return true;
}
static Peer *peer_by_id(Host *h, uint16_t id) {
    for (unsigned i = 0; i < CONNECTIONS; i++)
        if (id && h->peer[i].id == id && h->peer[i].fd != SST_INVALID_SOCKET && !h->peer[i].closing) return &h->peer[i];
    return NULL;
}
// Host-originated object events use sender ID0; clients accept only REVOKE/PLACE/BREAK from it.
static void prop_host_event(const SstProp *event, void *user) {
    Peer *to = user; uint8_t body[2 + SST_PROP_EVENT_WIRE_MAX] = {0};
    size_t n = sst_prop_event_encode(event, body + 2, sizeof body - 2);
    if (n) queue(to, PROP_EVENT, body, n + 2);
}
static void prop_prune(Host *h) {
    SstPropSeat seats[CONNECTIONS]; size_t count = 0;
    for (unsigned i = 0; i < CONNECTIONS; i++) {
        Peer *p = &h->peer[i];
        if (p->id && p->fd != SST_INVALID_SOCKET && !p->closing && p->scene.stage[0]) {
            memset(&seats[count], 0, sizeof seats[count]);
            snprintf(seats[count].team, sizeof seats[count].team, "%s", p->team);
            seats[count++].scene = p->scene;
        }
    }
    sst_prop_arbiter_prune(&h->props, seats, count);
}
// Arbitrate an eligible, rate-allowed object event, then relay or revoke.
static void prop_relay(Host *h, Peer *p, unsigned type, const SstProp *prop, const uint8_t *b, size_t n, uint64_t now) {
    SstPropVerdict v = sst_prop_arbitrate(&h->props, p->team, p->id, prop, now);
    if (v.revoke) {
        Peer *loser = peer_by_id(h, v.revoke_to);
        if (loser) prop_host_event(&v.revoke_event, loser);
    }
    if (v.forward) forward(h, p, type, b, n); // reliable live event only; never enters flags/chest/world caches
}
static void pickup_prune(Host *h) {
    SstScene occupied[CONNECTIONS]; size_t count = 0;
    for (unsigned i = 0; i < CONNECTIONS; i++) {
        Peer *p = &h->peer[i];
        // A peer's malformed SCENE stage occupies no pickup area; passing it would make the
        // prune a no-op for everyone until that peer left, and full areas refuse every claim.
        if (p->id && p->fd != SST_INVALID_SOCKET && !p->closing && sst_pickup_scene_valid(&p->scene))
            occupied[count++] = p->scene;
    }
    sst_pickup_host_prune(&h->pickups, occupied, count);
}
static void pickup_snapshot(const SstPickupCommit *commit, void *user) {
    Peer *to = user; uint8_t body[SST_PICKUP_WIRE_MAX];
    size_t size = sst_pickup_commit_encode(commit, body, sizeof body);
    if (size) queue(to, PICKUP, body, size);
}
static bool pickup_eligible(const Peer *p, const SstPickup *pickup, uint64_t now) {
    return p->has_pose && p->id && p->fd != SST_INVALID_SOCKET && !p->closing &&
        now >= p->last_pose && now - p->last_pose <= 5000 &&
        sst_udp_pose_valid(p->pose, sizeof p->pose) && rd16(p->pose + 30) > 0 &&
        !(p->pose[34] & 0xc0) && sst_world_same_area(&p->scene, &pickup->scene) &&
        !sst_world_boss_stage(pickup->scene.stage);
}
static void pickup_request(Host *h, Peer *p, const uint8_t *body, size_t size) {
    SstPickup pickup; SstPickupCommit commit;
    if (!sst_pickup_decode(body, size, &pickup)) { fail(p, "Invalid pickup request"); return; }
    if (!pickup.sequence || !pickup_eligible(p, &pickup, sst_now_ms())) return;
    if (p->pickup_seen) {
        uint32_t delta = pickup.sequence - p->pickup_last.sequence;
        if (!delta) {
            if (!sst_pickup_key_equal(&pickup, p->id, &p->pickup_last, p->id) ||
                pickup.item != p->pickup_last.item) return;
        } else if (delta >= 0x80000000u) return;
    }
    p->pickup_seen = true; p->pickup_last = pickup;
    SstPickupClaim result = sst_pickup_host_claim(&h->pickups, p->id, &pickup, &commit);
    if (result == SST_PICKUP_CLAIM_FULL || result == SST_PICKUP_CLAIM_INVALID) {
        // Never recorded: a full area/receipt table, no area slot, or a conflicting reward. Tell the
        // claimer so it stops resending (its native collection is already kept); no one else hears.
        uint8_t refusal[SST_PICKUP_WIRE_MAX];
        size_t n = sst_pickup_refusal_encode(&pickup, refusal, sizeof refusal);
        if (n) queue(p, PICKUP, refusal, n);
        return;
    }
    if (result == SST_PICKUP_CLAIM_DUPLICATE) {
        // The original gain is never replayed, including retries from its collector.
        pickup_snapshot(&commit, p);
        return;
    }
    uint8_t encoded[SST_PICKUP_WIRE_MAX];
    size_t n = sst_pickup_commit_encode(&commit, encoded, sizeof encoded);
    if (!n) return;
    for (unsigned i = 0; i < CONNECTIONS; i++) {
        Peer *to = &h->peer[i];
        // A live team gain is awarded across areas, including its collector ACK.
        if (to->id && to->fd != SST_INVALID_SOCKET && !strcmp(to->team, p->team))
            queue(to, PICKUP, encoded, n);
    }
}
static void drop(Host *h, Peer *p) {
    if (p->fd == SST_INVALID_SOCKET)
        return;
    uint16_t id = p->id;
    if (p->id) {
        sst_debug_log(SST_DBG_HOST,"player %u disconnected",p->id);
        Packet b = {0};
        u16(&b, p->id);
        for (int i = 0; i < CONNECTIONS; i++)
            if (&h->peer[i] != p && h->peer[i].id)
                packet(&h->peer[i], LEAVE, &b);
    }
    sst_socket_close(p->fd);
    memset(p, 0, sizeof *p);
    p->fd = SST_INVALID_SOCKET;
    pickup_prune(h);
    if (id) sst_prop_arbiter_release(&h->props, id);
    prop_prune(h);
}
static void player_of(Player *w, const Peer *p) {
    memset(w, 0, sizeof *w);
    memcpy(w->session, p->session, 16);
    snprintf(w->name, sizeof w->name, "%s", p->name);
    snprintf(w->team, sizeof w->team, "%s", p->team);
}
static bool same_name(const Player *w, const char *name, const char *team) {
    return name[0] && !strcmp(w->name, name) && !strcmp(w->team, team);
}
// The name is only evidence for a session the host has never seen (a manual Join). Every client
// without a name joins as "Player", so a session known as a connected player or a rejoin record is
// that player, whatever name it shares with a removed or admitted one.
static bool session_known(const Host *h, const Peer *self, const uint8_t *session) {
    for (int i = 0; i < CONNECTIONS; i++) {
        const Peer *o = &h->peer[i];
        if (o != self && o->id && o->fd != SST_INVALID_SOCKET && !memcmp(o->session, session, 16)) return true;
    }
    for (int i = 0; i < HISTORY; i++)
        if (h->history[i].id && !memcmp(h->history[i].session, session, 16)) return true;
    return false;
}
// The connected player of this session, if any (not the joining socket itself).
static Peer *session_peer(Host *h, const Peer *self, const uint8_t *session) {
    for (int i = 0; i < CONNECTIONS; i++) {
        Peer *o = &h->peer[i];
        if (o != self && o->id && o->fd != SST_INVALID_SOCKET && !o->closing && !memcmp(o->session, session, 16)) return o;
    }
    return NULL;
}
// When that player was last heard from (TCP, or a UDP pose or probe). Within SST_HOST_REJOIN_SILENT_MS
// a new session under the same name is somebody else, not that player joining over a dead link.
static uint64_t peer_heard(const Peer *o) { return o->udp_at > o->last_rx ? o->udp_at : o->last_rx; }
static void hello(Host *h, Peer *p, const uint8_t *b, size_t n) {
    char room[SST_STR];
    size_t off = 2;
    if (n < 2 || rd16(b) != SST_PROTO) {
        // Fixed prefix kept for older clients/tests; numbers say which side is behind.
        // str() caps reasons at SST_STR-1 (63) bytes; the longest form fits.
        char why[128];
        if (n < 2) snprintf(why, sizeof why, "Update the mod: protocol mismatch (no protocol sent, host %d)", SST_PROTO);
        else snprintf(why, sizeof why, "Update the mod: protocol mismatch (you %u, host %d)", (unsigned)rd16(b), SST_PROTO);
        fail(p, why);
        return;
    }
    if (!rdstr(b, n, &off, p->name) || !rdstr(b, n, &off, room) || !rdstr(b, n, &off, p->team) ||
        n - off != 16) {
        fail(p, "Invalid join request");
        return;
    }
    // The UI labels an empty Room as public. Accept either spelling of that
    // default without changing wire strings or case-sensitive custom rooms.
    if (strcmp(room[0] ? room : "public", h->room[0] ? h->room : "public")) {
        fail(p, "Room does not match the host");
        return;
    }
    // Host controls come before the same-session replacement below, which drops the old socket.
    uint64_t now = sst_now_ms();
    bool fresh = !session_known(h, p, b + off);
    for (int i = 0; i < REMOVED; i++)
        if (h->removed[i].at && now - h->removed[i].at < SST_HOST_KICK_HOLD_MS &&
            (!memcmp(h->removed[i].who.session, b + off, 16) || (fresh && same_name(&h->removed[i].who, p->name, p->team)))) {
            fail(p, SST_HOST_KICK_TEXT);
            return;
        }
    Player *takes = NULL; // admitted entry this new session replaces, once the join is accepted
    Peer *replaced = NULL; // that entry's silent connection, closed once the join is accepted
    if (h->locked) {
        bool admitted = false;
        for (unsigned i = 0; i < h->admitted_n && !admitted; i++) admitted = !memcmp(h->admitted[i].session, b + off, 16);
        // A manual Join again: a new session takes the place of an admitted player of its name who
        // is not here (each admitted player once), and the entry follows the new session.
        // First an entry whose player is not connected; else one whose connection is still open but
        // silent (a link that died without a close, the usual reason to press Join again), the
        // longest silent. Names are shared (unnamed clients are all "Player"), so a quiet connected
        // one is the last resort. Its connection is closed and its ID goes to the new session only
        // once the join is accepted (below).
        unsigned pick = h->admitted_n; uint64_t heard = UINT64_MAX;
        for (unsigned i = 0; fresh && !admitted && i < h->admitted_n; i++) {
            if (!same_name(&h->admitted[i], p->name, p->team)) continue;
            Peer *o = session_peer(h, p, h->admitted[i].session);
            if (!o) { pick = i; replaced = NULL; break; }
            uint64_t at = peer_heard(o);
            if (at <= now && now - at >= SST_HOST_REJOIN_SILENT_MS && at < heard) { pick = i; replaced = o; heard = at; }
        }
        if (pick < h->admitted_n) { takes = &h->admitted[pick]; admitted = true; }
        if (!admitted) { fail(p, SST_HOST_LOCKED_TEXT); return; }
    }
    memcpy(p->session, b + off, 16);
    int count = 0;
    for (int i = 0; i < CONNECTIONS; i++) {
        Peer *o = &h->peer[i];
        if (o == p || o == replaced || o->fd == SST_INVALID_SOCKET || !o->id)
            continue;
        if (!memcmp(o->session, p->session, 16)) {
            p->id = o->id;
            o->id = 0;
            drop(h, o);
            continue;
        }
        count++;
        if (strcmp(o->team, p->team)) {
            fail(p, "Team must match the host");
            return;
        }
    }
    if (count >= SST_COOP_PLAYERS) {
        fail(p, "Session full (4 players)");
        return;
    }
    // Only an accepted join moves the entry: a refused one (team, session full) leaves the admitted
    // player's own session able to reconnect.
    if (takes) memcpy(takes->session, p->session, 16);
    if (replaced) {
        sst_debug_log(SST_DBG_HOST, "player %u rejoined over a silent link", replaced->id);
        for (int k = 0; k < HISTORY; k++)
            if (h->history[k].id == replaced->id) memcpy(h->history[k].session, p->session, 16);
        p->id = replaced->id;
        replaced->id = 0;
        drop(h, replaced);
    }
    if (!p->id)
        for (int i = 0; i < HISTORY; i++)
            if (h->history[i].id && !memcmp(h->history[i].session, p->session, 16)) {
                p->id = h->history[i].id;
                break;
            }
    if (!p->id) {
        // The u16 counter wraps in long sessions. Never reuse an ID held by a connected
        // player or reserved for a recent session's rejoin (at most 40 of 65535 IDs).
        bool taken;
        do {
            p->id = h->next_id++;
            if (!h->next_id)
                h->next_id = 1;
            taken = false;
            for (int i = 0; i < CONNECTIONS && !taken; i++)
                taken = &h->peer[i] != p && h->peer[i].id == p->id;
            for (int i = 0; i < HISTORY && !taken; i++)
                taken = h->history[i].id == p->id;
        } while (taken);
        Identity *identity = &h->history[h->next_history++ % HISTORY];
        memcpy(identity->session, p->session, 16);
        identity->id = p->id;
    }
    Packet w = {0};
    p->joined_at = now;
    sst_debug_log(SST_DBG_HOST,"welcomed player %u (%d already joined)",p->id,count);
    u16(&w, p->id);
    u8(&w, count);
    // WELCOME's legacy list fits in FRAME_MAX for three peers only if names are short.
    // Send an empty list, then JOIN + complete SCENE messages, which also preserve layer/entrance.
    w.b[2] = 0;
    packet(p, WELCOME, &w);
    if (h->udp!=SST_INVALID_SOCKET && sst_socket_random(p->udp_token,16)) {
        p->udp_offered=true;
        queue(p,SST_UDP_OFFER,p->udp_token,16);
    }
    Packet joined = {0};
    u16(&joined, p->id);
    str(&joined, p->name);
    str(&joined, p->team);
    for (int i = 0; i < CONNECTIONS; i++) {
        Peer *o = &h->peer[i];
        if (o == p || o->fd == SST_INVALID_SOCKET || !o->id)
            continue;
        Packet j = {0};
        u16(&j, o->id);
        str(&j, o->name);
        str(&j, o->team);
        packet(p, JOIN, &j);
        Packet s = scene_packet(o);
        packet(p, SCENE, &s);
        if (o->udp_scene_ready) udp_context(p,o);
        if (o->has_pose && sst_now_ms() - o->last_pose < 1000) {
            Packet pose = {0};
            u16(&pose, o->id);
            memcpy(pose.b + pose.n, o->pose, 36);
            pose.n += 36;
            packet(p, POSE, &pose);
        }
        packet(o, JOIN, &joined);
    }
}
static void catchup(Host *h, Peer *p);
static void receive_frame(Host *h, Peer *p, unsigned type, const uint8_t *b, size_t n) {
    if (!p->id) {
        if (type == HELLO)
            hello(h, p, b, n);
        else
            fail(p, "Expected join request");
        return;
    }
    switch (type) {
    case SST_UDP_READY:
        if (n==4 && p->udp_offered) {
            uint32_t probe=rd32(b);
            p->udp_ready=probe && (int32_t)(p->udp_probe-probe)>=0 && p->udp_probe-probe<4 &&
                sst_now_ms()-p->udp_at<SST_UDP_TIMEOUT;
            sst_udp_feedback_share(&p->udp_budget,p->udp_ready,udp_share(h,p));
        }
        break;
    case SST_UDP_SCENE:
        if (n==4 && p->udp_offered) {
            p->udp_cookie=rd32(b); p->udp_scene_ready=true;
            for (int i=0;i<CONNECTIONS;i++) if (h->peer[i].id) udp_context(&h->peer[i],p);
        }
        break;
    case PING:
        if (n == 4)
            queue(p, PONG, b, n);
        else
            fail(p, "Invalid ping");
        break;
    case SCENE: {
        SstScene scene = {0};
        size_t off = 0;
        if (!rdstr(b, n, &off, scene.stage) || n - off != 3) {
            fail(p, "Invalid scene");
            break;
        }
        scene.room = b[off];
        scene.layer = b[off + 1];
        scene.entrance = b[off + 2];
        p->scene = scene;
        p->has_pose = false; p->motion_accepted_at = 0;
        p->prop_rate_at = 0; p->prop_carries = p->prop_places = 0;
        p->udp_scene=++h->scene_serial;
        p->udp_scene_ready=false;
        forward(h, p, type, b, n);
        pickup_prune(h);
        if (sst_pickup_host_begin(&h->pickups, &scene))
            sst_pickup_host_snapshots(&h->pickups, &scene, pickup_snapshot, p);
        // A holder's objects stay behind in the area it left (or reloaded); arrivals learn
        // settled placements/tombstones that other occupants still see.
        sst_prop_arbiter_release(&h->props, p->id);
        prop_prune(h);
        if (!sst_world_boss_stage(scene.stage))
            sst_prop_arbiter_snapshots(&h->props, p->team, &scene, prop_host_event, p);
        break;
    }
    case POSE:
        if (n != 36) {
            fail(p, "Invalid pose");
            break;
        }
        memcpy(p->pose, b, n);
        p->has_pose = true;
        p->last_pose = sst_now_ms();
        forward(h, p, type, b, n);
        break;
    case SKEL: // optional streamed skeleton segment; opaque to the host, area scoped like POSE
        if (n >= 7 && n <= 510 && p->has_pose) forward(h, p, type, b, n);
        break;
    case FLAG:
        if (n != 4 || b[0] >= 16) {
            fail(p, "Invalid shared flag");
            break;
        }
        {
            unsigned index = rd16(b + 1);
            if (b[0] == 0 && (sst_chest_quest_reserved(index) || sst_chest_trial_reserved(index))) break;
            // Receipt/pouch transactions only, as in server/relay.js: the extra wallet 199 and the pouch
            // and wallet counters 490/508 too (protocol.md "Ordered shop capacity purchases").
            if (b[0] == 1 && (index == 180 || index == 199 || index == 490 || index == 508 || sst_chest_pouch_expansion(index) ||
                              sst_chest_pouch_quantity(index) || sst_chest_wallet(index))) break;
            if (b[0] == 2 && index < SST_SCENE_CHESTS &&
                (sst_chest_key_piece(SST_TBOX_CHESTS + index) || sst_chest_heart_pickup(SST_TBOX_CHESTS + index) ||
                 sst_chest_crystal_pickup(SST_TBOX_CHESTS + index) ||
                 sst_chest_saved_reward(SST_TBOX_CHESTS + index))) break;
            unsigned k = (unsigned)b[0] * 65536 + rd16(b + 1);
            uint8_t v = h->flags[k] | b[3];
            if (v != h->flags[k]) {
                h->flags[k] = v;
                uint8_t merged[] = {b[0], b[1], b[2], v};
                forward(h, p, type, merged, 4);
            }
        }
        break;
    case WORLD_REQUEST:
        if ((n != 0 && n != 4) || (n == 4 && !rd32(b))) { fail(p, "Invalid world request"); break; }
        // The whole replay (chests, poses, receipts, flags, WORLD_DONE) is paced by catchup() against
        // the send queue, so a request that arrives mid-replay cannot overflow it and drop the peer.
        // Everything queued after a request is the complete cache, each chest and flag once: the
        // game drops what it cannot apply yet (loading) and asks again 250 ms after progress
        // resumes, so the part of a pass already sent is not covered. A pass in progress is
        // extended to one full turn from its cursor (wrapping), not restarted, and a later untagged
        // request does not hold back an earlier token: done_left counts that token's own turn.
        // Each request re-owes one chest turn (at most ~59 KB) before the flags move on, so a reader
        // slower than that per refresh (the 1 s recovery refresh) holds its flags and marker back.
        if (!p->chest_left) p->chest_at = 0;
        p->chest_left = SST_CHESTS;
        if (!p->flag_left) p->flag_at = 0;
        p->flag_left = sizeof h->flags;
        p->flag_defer = false; // a full flag turn sends every held-back key, merged
        if (n == 4) { p->world_cookie = rd32(b); p->done_left = sizeof h->flags; }
        p->world_snapshot = true;
        catchup(h, p);
        break;
    case CHEST: {
        if (n != 4) { fail(p, "Invalid chest reward"); break; }
        SstChestReward reward = {.index = rd16(b), .item = rd16(b + 2)};
        if (!sst_chest_valid(&reward)) { fail(p, "Unsupported chest reward"); break; }
        // A location has one cached claim. Known identities admit only their exact item; for an
        // uncatalogued container the item is advisory (receivers grant their own native item), so
        // a bad first claim cannot poison it. A claim never retires or suppresses scene switches.
        if (!h->chests[reward.index]) {
            h->chests[reward.index] = reward.item;
            unsigned quest = sst_chest_quest_flag(reward.index);
            if (quest) h->flags[quest] = 0;
            forward(h, p, CHEST, b, n);
        }
        break;
    }
    case RESYNC:
        if (n) { fail(p, "Invalid resync request"); break; }
        if (sst_now_ms() - p->last_request >= 1000) {
            p->last_request = sst_now_ms();
            forward(h, p, RESYNC, b, n);
        }
        break;
    case ENEMY: {
        char stage[SST_STR]; size_t off = 0;
        if (!rdstr(b, n, &off, stage) || n - off != 21 || b[n - 1] > 1) {
            fail(p, "Invalid enemy event"); break;
        }
        if (!strcmp(stage, p->scene.stage) && b[off] == p->scene.room && b[off + 1] == p->scene.layer)
            forward(h, p, ENEMY, b, n);
        break;
    }
    case MOTION: {
        SstEnemyMotion m = {0}; size_t off = 0;
        if (!rdstr(b, n, &off, m.scene.stage) || n - off != 46) { fail(p, "Invalid enemy movement"); break; }
        m.scene.room = b[off++]; m.scene.layer = b[off++];
        m.key = rd32(b + off) | (uint64_t)rd32(b + off + 4) << 32; off += 8;
        m.sequence = rd32(b + off); off += 4; m.profile = rd16(b + off); off += 2;
        memcpy(m.pos, b + off, 12); off += 12;
        memcpy(m.rot, b + off, 6); off += 6; memcpy(m.velocity, b + off, 12);
        if (sst_motion_valid(&m) && sst_world_same_area(&m.scene, &p->scene) && motion_owner(h, p)) {
            p->motion_accepted_at = sst_now_ms();
            forward(h, p, MOTION, b, n);
        }
        break;
    }
    case ANIM: { // optional enemy animation state; malformed bodies are ignored, never fatal
        SstEnemyAnim a;
        if (sst_anim_decode(b, n, &a) && sst_world_same_area(&a.scene, &p->scene) && motion_owner(h, p))
            forward(h, p, ANIM, b, n);
        break;
    }
    case PICKUP:
        pickup_request(h, p, b, n);
        break;
    case PROP:
    case PROPS_ALL: {
        SstProp prop;
        if (n > SST_PROP_WIRE_MAX || !sst_prop_decode(b, n, &prop) ||
            (type == PROP && prop.key.profile != 0x1f0)) {
            fail(p, "Invalid prop event"); break;
        }
        uint64_t now = sst_now_ms();
        if (prop_eligible(p, &prop, now) && prop_rate(p, prop.phase, now))
            prop_relay(h, p, type, &prop, b, n, now);
        break;
    }
    case PROP_EVENT: {
        SstProp prop;
        // Optional extension: an unparseable 0x36 is ignored like any unknown type (the
        // protocol_compat contract), so future/foreign bodies never disconnect a peer.
        if (n > SST_PROP_EVENT_WIRE_MAX || !sst_prop_event_decode(b, n, &prop)) break;
        // PLACE/REVOKE on0x36 are host-originated only; a peer cannot forge them.
        if (prop.phase != SST_PROP_THROW && prop.phase != SST_PROP_BREAK && prop.phase != SST_PROP_DROP) break;
        uint64_t now = sst_now_ms();
        if (prop_eligible(p, &prop, now) &&
            prop_rate(p, prop.phase == SST_PROP_THROW ? SST_PROP_CARRY : SST_PROP_PLACE, now))
            prop_relay(h, p, PROP_EVENT, &prop, b, n, now);
        break;
    }
    default:
        break;
    }
}
// Bounded work per poll prevents an unauthenticated UDP flood from starving TCP recovery.
static void receive_udp(Host *h) {
    for (int attempt=0;attempt<64;attempt++) {
        uint8_t b[SST_UDP_MAX+1]; struct sockaddr_in address={0}; SstSocklen len=sizeof address;
        ptrdiff_t n=sst_socket_recvfrom(h->udp,b,sizeof b,(void *)&address,&len);
        if (n<0) { if (sst_socket_datagram_skippable(errno)) continue; break; }
        if (n<SST_UDP_HEADER || n>SST_UDP_MAX || len!=sizeof address || !address.sin_port) continue; // port 0: never a reply target
        Peer *p=NULL;
        for (int i=0;i<CONNECTIONS;i++) {
            Peer *candidate=&h->peer[i];
            if (candidate->id && !candidate->closing && candidate->udp_offered &&
                address.sin_addr.s_addr==candidate->tcp_address.sin_addr.s_addr &&
                sst_udp_valid(b,(size_t)n,candidate->udp_token,
                              b[24] ? candidate->udp_rx_seq : candidate->udp_probe_seq)) { p=candidate; break; }
        }
        if (!p) continue;
        uint8_t type=b[24]; size_t size=(size_t)n-SST_UDP_HEADER; const uint8_t *body=b+SST_UDP_HEADER;
        uint64_t now=sst_now_ms();
        if (!type) {
            if (size!=4 || !rd32(body) || now-p->udp_probe_at<100) continue;
            p->udp_probe_seq=rd32(b+20); p->udp_probe_at=now; p->udp_at=now;
            p->udp_address=address; p->udp_probe=rd32(body);
            udp_send(h,p,0,body,size);
        } else if ((type==POSE || type==MOTION) && p->udp_scene_ready && size>=4 &&
                   rd32(body)==p->udp_scene && address.sin_port==p->udp_address.sin_port) {
            // Check sizes before calling the reliable parser: malformed datagrams are discarded,
            // never converted to TCP errors or disconnects.
            size_t payload=size-4;
            if (type==POSE && (!sst_udp_pose_valid(body+4,payload) ||
                (p->has_pose && (int32_t)(rd32(body+4)-rd32(p->pose))<=0))) continue;
            if (type==MOTION && (payload<1 || body[4]>=SST_STR || payload!=(size_t)body[4]+47 ||
                                memchr(body+5,0,body[4]))) continue;
            p->udp_rx_seq=rd32(b+20); p->udp_at=now;
            receive_frame(h,p,type,body+4,payload);
        }
    }
}
// Flow-controlled WORLD_REQUEST replay, in the relay's order: cached CHEST by index, fresh teammate
// poses, this area's pickup receipts, then the FLAG cache by key and WORLD_DONE (a pass extended
// mid-way continues from its cursor and wraps round to it). Each step runs only
// while the send queue is below half (and at most one step's bounded burst is added past it), so a
// maximal world state streams at the reader's pace instead of overflowing TX_MAX.
#define CATCHUP_SNAPSHOT_MAX ((CONNECTIONS + SST_PICKUPS_PER_AREA) * (5 + SST_PICKUP_WIRE_MAX))
_Static_assert(TX_MAX / 2 + CATCHUP_SNAPSHOT_MAX + FRAME_MAX < TX_MAX, "catch-up burst fits the send queue");
static void catchup(Host *h, Peer *p) {
    while (p->chest_left && p->tx_n < TX_MAX / 2) {
        unsigned i = p->chest_at; p->chest_at = (i + 1) % SST_CHESTS; p->chest_left--;
        if (!h->chests[i]) continue;
        Packet reward = {0}; u16(&reward, 0); u16(&reward, i); u16(&reward, h->chests[i]);
        packet(p, CHEST, &reward);
    }
    if (p->chest_left) return;
    if (p->world_snapshot) {
        if (p->tx_n >= TX_MAX / 2) return;
        p->world_snapshot = false;
        // Recovery needs a fresh safety sample from teammates in OTHER areas too. Ordinary
        // streaming remains area scoped; this is a requested, one-off presence snapshot.
        for (int i = 0; i < CONNECTIONS; i++) {
            Peer *o = &h->peer[i];
            if (o == p || !o->id || o->fd == SST_INVALID_SOCKET || !o->has_pose || sst_now_ms() - o->last_pose >= 1000) continue;
            Packet pose = {0}; u16(&pose, o->id);
            memcpy(pose.b + pose.n, o->pose, 36); pose.n += 36;
            packet(p, POSE, &pose);
        }
        sst_pickup_host_snapshots(&h->pickups, &p->scene, pickup_snapshot, p);
    }
    while (p->flag_left && p->tx_n < TX_MAX / 2) {
        unsigned k = p->flag_at; p->flag_at = (k + 1) % sizeof h->flags; p->flag_left--;
        uint8_t v = h->flags[k];
        if (v) {
            uint8_t b[] = {0, 0, k >> 16, k, k >> 8, v};
            queue(p, FLAG, b, sizeof b);
        }
        if (p->world_cookie && !--p->done_left) {
            uint8_t b[4]; sst_udp_put32(b, p->world_cookie);
            queue(p, WORLD_DONE, b, sizeof b); p->world_cookie = 0;
        }
    }
    // Deferred live FLAG forwards (see forward()): once no flag turn is running, every cached key
    // in the deferred range, merged, at the same pace.
    while (p->flag_defer && !p->flag_left && p->tx_n < TX_MAX / 2) {
        uint32_t k = p->defer_lo++;
        if (k >= p->defer_hi) p->flag_defer = false;
        if (!h->flags[k]) continue;
        uint8_t b[] = {0, 0, k >> 16, k, k >> 8, h->flags[k]};
        queue(p, FLAG, b, sizeof b);
    }
}
// Applies UI requests at the top of each poll: lock state first, then removals.
static void apply_controls(Host *h) {
    struct { uint16_t id; char reason[SST_STR]; } kick[CONNECTIONS];
    pthread_mutex_lock(&control);
    bool locked = ctl.locked; unsigned kicks = ctl.kicks;
    memcpy(kick, ctl.kick, sizeof kick); ctl.kicks = 0;
    pthread_mutex_unlock(&control);
    if (locked != h->locked) {
        h->locked = locked; h->admitted_n = 0;
        for (int i = 0; locked && i < CONNECTIONS; i++) {
            Peer *p = &h->peer[i];
            if (p->id && p->fd != SST_INVALID_SOCKET && !p->closing) player_of(&h->admitted[h->admitted_n++], p);
        }
        sst_debug_log(SST_DBG_HOST,"host %s new joins (%u admitted)",locked?"locked":"unlocked",h->admitted_n);
    }
    uint64_t now = sst_now_ms();
    for (unsigned k = 0; k < kicks; k++) {
        Peer *p = peer_by_id(h, kick[k].id);
        if (!p) continue;
        char why[2 * SST_STR];
        if (kick[k].reason[0]) snprintf(why, sizeof why, "%s: %s", SST_HOST_KICK_TEXT, kick[k].reason);
        else snprintf(why, sizeof why, "%s", SST_HOST_KICK_TEXT);
        sst_debug_log(SST_DBG_HOST,"host removed player %u",p->id);
        fail(p, why); // str() keeps the prefix whole: the reason is cut first
        p->kicked = true; p->kick_at = now;
        player_of(&h->removed[h->next_removed].who, p);
        h->removed[h->next_removed].at = now ? now : 1;
        h->next_removed = (h->next_removed + 1) % REMOVED;
        // Only this player's entry (it follows a manual rejoin's session): same-named players stay admitted.
        for (unsigned i = 0; i < h->admitted_n; i++)
            if (!memcmp(h->admitted[i].session, p->session, 16)) { h->admitted[i] = h->admitted[--h->admitted_n]; break; }
    }
}
static void publish_roster(Host *h) {
    SstHostPlayer roster[CONNECTIONS]; size_t n = 0;
    for (int i = 0; i < CONNECTIONS; i++) {
        const Peer *p = &h->peer[i];
        if (!p->id || p->fd == SST_INVALID_SOCKET || p->closing) continue;
        SstHostPlayer *r = &roster[n++];
        memset(r, 0, sizeof *r);
        r->id = p->id; r->room = p->scene.room; r->layer = p->scene.layer;
        r->connected_ms = p->joined_at; // converted to an age by sst_host_players
        snprintf(r->name, sizeof r->name, "%s", p->name);
        snprintf(r->team, sizeof r->team, "%s", p->team);
        snprintf(r->stage, sizeof r->stage, "%s", p->scene.stage);
    }
    pthread_mutex_lock(&control);
    memcpy(ctl.roster, roster, n * sizeof *roster); ctl.roster_n = n;
    pthread_mutex_unlock(&control);
}
static void *serve(void *arg) {
    Host *h = arg;
    while (atomic_load(&running)) {
#ifdef SST_HOST_TEST_HOOKS
        uint32_t jump = atomic_exchange(&test_next_id, 0);
        if (jump) h->next_id = (uint16_t)jump;
#endif
        apply_controls(h);
        SstPoll f[CONNECTIONS + 2] = {{h->listener, POLLIN, 0}};
        f[CONNECTIONS+1]=(SstPoll){h->udp,POLLIN,0};
        for (int i = 0; i < CONNECTIONS; i++) {
            Peer *p = &h->peer[i];
            if (p->fd != SST_INVALID_SOCKET && !p->closing)
                catchup(h, p);
            f[i + 1] = (SstPoll){p->fd, POLLIN | (p->tx_n ? POLLOUT : 0), 0};
        }
        if (sst_socket_poll(f, CONNECTIONS + 2, 10) < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (f[CONNECTIONS+1].revents & POLLIN) receive_udp(h);
        for (int i = 0; i < CONNECTIONS; i++) {
            Peer *p = &h->peer[i];
            short ev = f[i + 1].revents;
            if (p->fd == SST_INVALID_SOCKET)
                continue;
            if (ev & POLLOUT) {
                ptrdiff_t n = sst_socket_send(p->fd, p->tx, p->tx_n);
                if (n > 0) {
                    p->tx_n -= n;
                    memmove(p->tx, p->tx + n, p->tx_n);
                } else if (n < 0 && errno != EAGAIN && errno != EINTR) {
                    drop(h, p);
                    continue;
                }
            }
            if ((ev & POLLIN) && !p->closing) {
                ptrdiff_t n = sst_socket_recv(p->fd, p->rx + p->rx_n, sizeof p->rx - p->rx_n);
                if (n <= 0) {
                    if (!n || (errno != EAGAIN && errno != EINTR))
                        drop(h, p);
                    continue;
                }
                p->rx_n += n;
                p->last_rx = sst_now_ms();
                while (p->rx_n >= 4 && !p->closing) {
                    uint32_t len = rd32(p->rx);
                    if (!len || len > FRAME_MAX) {
                        fail(p, "Invalid packet size");
                        break;
                    }
                    if (p->rx_n < len + 4)
                        break;
                    // Only a pose that arrived over TCP stays on TCP (the reliable 10 Hz copy); a UDP
                    // pose (receive_udp -> receive_frame) is forwarded over UDP where available.
                    forward_reliable = true;
                    receive_frame(h, p, p->rx[4], p->rx + 5, len - 1);
                    forward_reliable = false;
                    p->rx_n -= 4 + len;
                    memmove(p->rx, p->rx + 4 + len, p->rx_n);
                }
            }
            // A removed peer that does not drain its queue is dropped after 2 s, not 30 s; if its
            // ERROR never left, its session is refused with the same final text on rejoin.
            if (p->fd != SST_INVALID_SOCKET && ((ev & (POLLERR | POLLHUP | POLLNVAL)) || (p->closing && !p->tx_n) ||
                               (p->kicked && sst_now_ms() - p->kick_at > 2000) ||
                               sst_now_ms() - p->last_rx > (p->id ? 30000 : 5000)))
                drop(h, p);
        }
        if (f[0].revents & POLLIN) {
            SstSocket fd = sst_socket_accept(h->listener);
            if (fd == SST_INVALID_SOCKET)
                continue;
            int one = 1;
            sst_socket_option(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
            int i;
            for (i = 0; i < CONNECTIONS; i++)
                if (h->peer[i].fd == SST_INVALID_SOCKET)
                    break;
            if (i == CONNECTIONS)
                sst_socket_close(fd);
            else {
                Peer *p = &h->peer[i];
                memset(p, 0, sizeof *p);
                p->fd = fd;
                p->last_rx = sst_now_ms();
                SstSocklen len=sizeof p->tcp_address;
                if (getpeername(fd,(void *)&p->tcp_address,&len)) p->tcp_address.sin_addr.s_addr=0;
            }
        }
        publish_roster(h);
    }
    for (int i = 0; i < CONNECTIONS; i++)
        if (h->peer[i].fd != SST_INVALID_SOCKET)
            sst_socket_close(h->peer[i].fd);
    return NULL;
}

bool sst_host_start(uint16_t port, const char *room, char *why, size_t cap) {
    int code;
    sst_host_stop();
    struct in_addr bind_address={.s_addr=htonl(INADDR_ANY)};
    const char *bind=getenv("SST_HOST_BIND");
    if(bind && *bind && inet_pton(AF_INET,bind,&bind_address)!=1) {
        if(why && cap)snprintf(why,cap,"Invalid SST_HOST_BIND IPv4 address");
        sst_debug_log(SST_DBG_HOST,"invalid explicit host bind address");return false;
    }
    if (!sst_socket_init()) {
        if (cap) { snprintf(why,cap,"Could not initialize networking: %s",sst_socket_strerror(errno)); why[sst_utf8_prefix(why,cap-1)]=0; }
        return false;
    }
    Host *h = calloc(1, sizeof *h);
    if (!h) {
        if (cap)
            snprintf(why, cap, "Not enough memory");
        return false;
    }
    h->udp=SST_INVALID_SOCKET;
    h->listener = sst_socket_open(AF_INET, SOCK_STREAM, 0);
    if (h->listener == SST_INVALID_SOCKET)
        goto error;
    int one = 1;
#ifdef _WIN32
    if (sst_socket_option(h->listener,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,&one,sizeof one)) goto error;
#else
    if (sst_socket_option(h->listener,SOL_SOCKET,SO_REUSEADDR,&one,sizeof one)) goto error;
#endif
    struct sockaddr_in addr = {
        .sin_family = AF_INET, .sin_addr = bind_address, .sin_port = htons(port)};
    if (sst_socket_bind(h->listener, (void *)&addr, sizeof addr) < 0 || sst_socket_listen(h->listener, CONNECTIONS) < 0)
        goto error;
    SstSocklen len = sizeof addr;
    if (sst_socket_name(h->listener, (void *)&addr, &len) < 0)
        goto error;
    h->udp=sst_socket_open(AF_INET,SOCK_DGRAM,0);
#ifdef _WIN32
    if (h->udp!=SST_INVALID_SOCKET)
        sst_socket_option(h->udp,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,&one,sizeof one);
#endif
    // UDP is optional: another application/firewall may leave only TCP usable.
    int udp_code=h->udp==SST_INVALID_SOCKET ? errno : 0;
    if (h->udp!=SST_INVALID_SOCKET && sst_socket_bind(h->udp,(void *)&addr,sizeof addr)<0) {
        udp_code=errno; sst_socket_close(h->udp); h->udp=SST_INVALID_SOCKET;
    }
    for (int i = 0; i < CONNECTIONS; i++)
        h->peer[i].fd = SST_INVALID_SOCKET;
    sst_utf8_copy(h->room, sizeof h->room, room ? room : ""); // same cut as the client's Room
    h->next_id = 1;
    pthread_mutex_lock(&control);
    memset(&ctl, 0, sizeof ctl); // a new session starts unlocked with no pending removals
    pthread_mutex_unlock(&control);
    atomic_store(&running, true);
    int err = pthread_create(&worker, NULL, serve, h);
    if (err) {
        errno = err;
        atomic_store(&running, false);
        goto error;
    }
    host = h;
    bound_port = ntohs(addr.sin_port);
    if(!inet_ntop(AF_INET,&addr.sin_addr,bound_address,sizeof bound_address))bound_address[0]=0;
    sst_debug_log(SST_DBG_HOST,"hosting on TCP port %u; UDP %s",bound_port,h->udp!=SST_INVALID_SOCKET?"available":"unavailable");
    // Success; why carries a warning only when UDP movement cannot work on this host.
    if (cap && h->udp==SST_INVALID_SOCKET)
        snprintf(why,cap,"Hosting on TCP port %u, but UDP port %u is unavailable (%s). Co-op works; movement uses TCP.",
                 bound_port,bound_port,sst_socket_strerror(udp_code));
    else if (cap)
        why[0] = 0;
    if (cap) why[sst_utf8_prefix(why, cap - 1)] = 0; // OS text may be localized UTF-8
    return true;
error:
    code=errno;
    sst_debug_log(SST_DBG_HOST,"host listener setup failed");
    if (cap)
        snprintf(why, cap, "Could not host on port %u: %s%s.", port, sst_socket_strerror(code),
                 code==EADDRINUSE ? ". Another program (a second game or the Node relay) already uses that port" :
                 code==EACCES ? ". The port is reserved or needs other permissions; try another port" : "");
    if (cap) why[sst_utf8_prefix(why, cap - 1)] = 0;
    if (h->listener != SST_INVALID_SOCKET)
        sst_socket_close(h->listener);
    if (h->udp!=SST_INVALID_SOCKET) sst_socket_close(h->udp);
    free(h);
    return false;
}
void sst_host_stop(void) {
    if (!host)
        return;
    atomic_store(&running, false);
    pthread_join(worker, NULL);
    sst_socket_close(host->listener);
    if (host->udp!=SST_INVALID_SOCKET) sst_socket_close(host->udp);
    free(host);
    host = NULL;
    pthread_mutex_lock(&control);
    memset(&ctl, 0, sizeof ctl);
    pthread_mutex_unlock(&control);
    bound_port = 0;
    bound_address[0]=0;sst_debug_log(SST_DBG_HOST,"hosting stopped");
}
uint16_t sst_host_port(void) {
    return bound_port;
}
const char *sst_host_address(void) {return bound_address;}

size_t sst_host_players(SstHostPlayer *out, size_t max) {
    uint64_t now = sst_now_ms(); size_t n = 0;
    pthread_mutex_lock(&control);
    for (; out && n < max && n < ctl.roster_n; n++) {
        out[n] = ctl.roster[n];
        out[n].connected_ms = now >= ctl.roster[n].connected_ms ? now - ctl.roster[n].connected_ms : 0;
    }
    pthread_mutex_unlock(&control);
    return n;
}
bool sst_host_kick(uint16_t id, const char *reason) {
    bool ok = false;
    pthread_mutex_lock(&control);
    for (size_t i = 0; id && i < ctl.roster_n && !ok; i++) ok = ctl.roster[i].id == id;
    if (ok && ctl.kicks < CONNECTIONS) {
        ctl.kick[ctl.kicks].id = id;
        snprintf(ctl.kick[ctl.kicks].reason, sizeof ctl.kick[0].reason, "%s", reason ? reason : "");
        ctl.kicks++;
        // Hide the player at once; the worker republishes within one poll.
        for (size_t i = 0; i < ctl.roster_n; i++)
            if (ctl.roster[i].id == id) { ctl.roster[i] = ctl.roster[--ctl.roster_n]; break; }
    } else ok = false;
    pthread_mutex_unlock(&control);
    return ok;
}
void sst_host_lock(bool locked) {
    pthread_mutex_lock(&control); ctl.locked = locked; pthread_mutex_unlock(&control);
}
bool sst_host_locked(void) {
    pthread_mutex_lock(&control); bool locked = ctl.locked; pthread_mutex_unlock(&control);
    return locked;
}
