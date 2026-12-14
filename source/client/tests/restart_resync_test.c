// Host restart mid-session: story, item and scene flags converge for everyone, nothing is lost,
// and no reward is granted twice. Deterministic and socket-free: the real host (sst_host.c,
// included like host_catchup_test) is driven frame by frame, and each player is the real
// SstWorld/SstChests state plus a small model of the game bridge (engine patch 0001/0105):
//   - local progress: a set native bit passes sst_world_learn and is sent (offline: queued, like
//     sst_net's out_flags, flushed first on WELCOME);
//   - (re)connect: WORLD_REQUEST + RESYNC, then the bridge sees a new net generation and
//     announces every known flag (sst_world_announce) and proven chest (sst_chest_announce);
//   - a forwarded RESYNC from a teammate also announces;
//   - FLAG -> sst_world_receive; a tick applies pending bits the save lacks;
//   - CHEST -> sst_chest_receive; the native grant runs once, guarded by the personal receipt.
// A host restart loses the host's whole cache (it is never persisted). A game restart during an
// outage loses the client's memory; the save, the scene history file and the outage carry file
// (engine 0132: held flags and offline scene switches) remain. Link LIB minus sst_host.c.
#include "../src/sst_host.c"
#include "../src/sst_scene_history.h"
#include <assert.h>

enum { PLAYERS = 4, OFFLINE_MAX = 4096 };
typedef struct {
    const char *name;
    Peer *peer; // NULL while offline
    SstWorld world;
    SstChests chests;
    uint8_t native[SST_WORLD_KINDS][SST_WORLD_BYTES]; // this player's save bits
    uint8_t receipt[SST_CHESTS];                      // personal reward receipts (native)
    uint8_t granted[SST_CHESTS];                      // native grants performed
    struct { uint8_t kind; uint16_t bit; } offline[OFFLINE_MAX];
    unsigned offline_n;
    unsigned applied;
    // Game-restart model (engine bridge): flags are held (loading, event, temporary inventory)
    // while `hold`; scene switches rise into the real offline catch-up while the link is down;
    // the scene history file keeps admitted scene switches across a restart.
    bool hold;
    int table; // loaded scene table + 1; received scene bits apply only there (0: any, a shortcut)
    SstSceneCatchup catchup;
    uint16_t scene_base[26][8];
    SstSceneHistory history;
    // Outage carry file (engine patch 0132): written on offline ticks, restored by a new process.
    char carry_path[96], session_key[32];
    SstOutageCarry carry;  // restored by this process, pending flags not handed over yet
    bool carry_restore;
} RPlayer;

static Host *h;
static RPlayer P[PLAYERS];
static uint16_t next_id = 1;
static uint32_t next_cookie = 1;

static bool bit(const uint8_t *m, unsigned b) { return m[b / 8] & (1u << (b % 8)); }
static void set(uint8_t *m, unsigned b) { m[b / 8] |= 1u << (b % 8); }

static void host_up(void) {
    free(h);
    h = calloc(1, sizeof *h); assert(h);
    h->udp = SST_INVALID_SOCKET;
    for (unsigned i = 0; i < CONNECTIONS; i++) { h->peer[i].fd = SST_INVALID_SOCKET; }
}
// The host process exits (quit and re-host): every connection ends, its caches are gone.
static void host_restart(void) {
    for (unsigned i = 0; i < PLAYERS; i++) P[i].peer = NULL;
    host_up();
}
static void reset(void) {
    for (unsigned i = 0; i < PLAYERS; i++) {
        const char *name = P[i].name;
        memset(&P[i], 0, sizeof P[i]);
        P[i].name = name;
        snprintf(P[i].carry_path, sizeof P[i].carry_path, "/tmp/sst-outage-test-%ld-%u.bin", (long)getpid(), i);
        assert(sst_outage_remove(P[i].carry_path));
    }
    next_id = 1;
    host_up();
}

static void send_flag(RPlayer *p, unsigned kind, unsigned b) {
    if (!p->peer) { // sst_net_send_flag while offline: coalesced queue, flushed on WELCOME
        for (unsigned i = 0; i < p->offline_n; i++) if (p->offline[i].kind == kind && p->offline[i].bit == b) return;
        assert(p->offline_n < OFFLINE_MAX);
        p->offline[p->offline_n].kind = (uint8_t)kind; p->offline[p->offline_n++].bit = (uint16_t)b;
        return;
    }
    uint8_t body[4] = {(uint8_t)kind, (uint8_t)b, (uint8_t)(b >> 8), 1};
    receive_frame(h, p->peer, FLAG, body, sizeof body);
}
static void send_chest(const SstChestReward *r, void *user) {
    RPlayer *p = user;
    if (!p->peer) return; // sst_net_send_chest drops offline claims; the announce on connect covers them
    uint8_t body[4] = {(uint8_t)r->index, (uint8_t)(r->index >> 8), (uint8_t)r->item, (uint8_t)(r->item >> 8)};
    receive_frame(h, p->peer, CHEST, body, sizeof body);
}
// sst_world_announce, with this player's send path.
static void announce(RPlayer *p) {
    for (unsigned k = 0; k < SST_WORLD_KINDS; k++)
        for (unsigned b = 0; b < SST_WORLD_BITS; b++)
            if (bit(p->world.known[k], b)) send_flag(p, k, b);
    sst_chest_announce(&p->chests, send_chest, p);
}

static void scene_table(const RPlayer *p, uint16_t now[26][8]) {
    for (unsigned t = 0; t < 26; t++) for (unsigned w = 0; w < 8; w++) {
        unsigned byte = (t * 128 + w * 16) / 8;
        now[t][w] = (uint16_t)(p->native[SST_WORLD_SCENE][byte] | p->native[SST_WORLD_SCENE][byte + 1] << 8);
    }
}
// One scene sample. Online: tables() moves the baseline (rises were learned by the caller).
// Offline: the bridge's offline_scenes() queues rises in the real SstSceneCatchup.
static void scene_sample(RPlayer *p) {
    uint16_t now[26][8]; scene_table(p, now);
    if (p->peer) memcpy(p->scene_base, now, sizeof now);
    else sst_scene_catchup_observe(&p->catchup, p->scene_base, true, (const uint16_t (*)[8])now, false);
}
// The player sets a native bit (story/item/scene progress) during gameplay. A scene switch is
// learned, sent and recorded in the scene history only online; offline it rises into catch-up.
static void progress(RPlayer *p, unsigned kind, unsigned b) {
    set(p->native[kind], b);
    if (kind == SST_WORLD_SCENE && !p->peer) { scene_sample(p); return; }
    if (sst_world_learn(&p->world, kind, b)) {
        send_flag(p, kind, b);
        if (kind == SST_WORLD_SCENE) sst_scene_history_record(&p->history, &p->world, b);
    }
    if (kind == SST_WORLD_SCENE) scene_sample(p);
}
// A scene switch that rises in a saved table other than the loaded one: learned and sent, but
// the bridge records history only for the loaded table (its live metadata is the proof).
static void progress_other_table(RPlayer *p, unsigned b) {
    assert(p->peer);
    set(p->native[SST_WORLD_SCENE], b);
    if (sst_world_learn(&p->world, SST_WORLD_SCENE, b)) send_flag(p, SST_WORLD_SCENE, b);
    scene_sample(p);
}
static void catchup_send(unsigned b, void *user) { send_flag(user, SST_WORLD_SCENE, b); }
// The player opens a reward container: their own native grant and receipt, then the claim.
static void open_reward(RPlayer *p, unsigned index, uint16_t item) {
    SstChestReward r = {.index = (uint16_t)index, .item = item};
    assert(sst_chest_valid(&r));
    assert(!p->receipt[index]);
    p->receipt[index] = 1; p->granted[index]++;
    if (sst_chest_learn(&p->chests, &r)) send_chest(&r, p);
}

static void connect_player(RPlayer *p) {
    assert(!p->peer);
    Peer *slot = NULL;
    for (unsigned i = 0; i < CONNECTIONS && !slot; i++) if (h->peer[i].fd == SST_INVALID_SOCKET) slot = &h->peer[i];
    assert(slot);
    memset(slot, 0, sizeof *slot);
    slot->fd = 1; slot->id = next_id++; slot->last_rx = sst_now_ms();
    snprintf(slot->name, sizeof slot->name, "%s", p->name);
    snprintf(slot->team, sizeof slot->team, "team");
    snprintf(slot->scene.stage, sizeof slot->scene.stage, "F001r");
    p->peer = slot;
    // sst_net WELCOME: flags queued while offline, then a tagged WORLD_REQUEST and a RESYNC.
    for (unsigned i = 0; i < p->offline_n; i++) send_flag(p, p->offline[i].kind, p->offline[i].bit);
    p->offline_n = 0;
    uint8_t cookie[4]; sst_udp_put32(cookie, next_cookie++);
    receive_frame(h, p->peer, WORLD_REQUEST, cookie, sizeof cookie);
    receive_frame(h, p->peer, RESYNC, cookie, 0); // an empty body (the socket path never passes NULL)
    // The bridge's next tick: logical_flags learns every set story/item bit of the save; the
    // scene history recovers admitted, still-owned switches (saved tables are never bulk
    // announced); a new net generation announces everything known; tables() arms catch-up and
    // flushes offline rises that are still owned.
    for (unsigned k = SST_WORLD_STORY; k <= SST_WORLD_ITEM; k++)
        for (unsigned b = 0; b < SST_WORLD_BITS; b++)
            if (bit(p->native[k], b)) sst_world_learn(&p->world, k, b);
    sst_scene_history_recover(&p->history, p->native[SST_WORLD_SCENE], &p->world);
    // First online pass of a restarted process: carried pending flags of the same session re-enter
    // through sst_world_receive; the file is removed (the host and teammates take over again).
    snprintf(p->session_key, sizeof p->session_key, "room/team");
    if (p->carry_restore) {
        sst_outage_restore_pending(&p->carry, p->session_key, &p->world);
        p->carry_restore = false;
    }
    assert(sst_outage_remove(p->carry_path));
    announce(p);
    uint16_t now[26][8]; scene_table(p, now);
    sst_scene_catchup_arm(&p->catchup);
    sst_scene_catchup_flush(&p->catchup, &p->world, (const uint16_t (*)[8])now, catchup_send, p);
    memcpy(p->scene_base, now, sizeof now);
}
// A guest that loses its link while the host keeps running.
static void disconnect_player(RPlayer *p) {
    assert(p->peer);
    memset(p->peer, 0, sizeof *p->peer);
    p->peer->fd = SST_INVALID_SOCKET;
    p->peer = NULL;
}

static bool deliver(RPlayer *p) {
    Peer *q = p->peer;
    if (!q) return false;
    catchup(h, q);
    if (!q->tx_n) return false;
    assert(!q->closing);
    // Take the queue first: reacting (announce) may queue more frames for this same peer.
    size_t n = q->tx_n; uint8_t *tx = malloc(n); assert(tx);
    memcpy(tx, q->tx, n); q->tx_n = 0;
    bool resync = false;
    for (size_t off = 0; off < n;) {
        uint32_t len = rd32(tx + off);
        assert(len >= 1 && off + 4 + len <= n);
        unsigned type = tx[off + 4]; const uint8_t *b = tx + off + 5; size_t bn = len - 1;
        if (type == FLAG) {
            assert(bn == 6);
            sst_world_receive(&p->world, b[2], rd16(b + 3), b[5]);
        } else if (type == CHEST) {
            assert(bn == 6);
            SstChestReward r = {.from = (uint16_t)rd16(b), .index = (uint16_t)rd16(b + 2), .item = (uint16_t)rd16(b + 4)};
            sst_chest_receive(&p->chests, &r);
        } else if (type == RESYNC) {
            resync = true;
        }
        off += 4 + len;
    }
    free(tx);
    if (resync) announce(p);
    return true;
}
// The bridge's apply pass (an ordinary gameplay tick): pending flags the save lacks are set once;
// proven rewards without a personal receipt are granted once and record that receipt.
static void tick(RPlayer *p) {
    for (unsigned k = 0; k < SST_WORLD_KINDS && !p->hold; k++)
        for (unsigned b = 0; b < SST_WORLD_BITS; b++) {
            if (!sst_world_pending(&p->world, k, b)) continue;
            if (k == SST_WORLD_SCENE && p->table && (int)(b / 128) != p->table - 1) continue;
            if (!bit(p->native[k], b)) { set(p->native[k], b); p->applied++; }
            sst_world_applied(&p->world, k, b);
            if (k == SST_WORLD_SCENE) sst_scene_history_record(&p->history, &p->world, b);
        }
    if (!p->hold) scene_sample(p);
    for (unsigned i = 0; i < SST_CHESTS; i++)
        if (p->chests.item[i] && !p->receipt[i]) { p->receipt[i] = 1; p->granted[i]++; }
}
static void settle(void) {
    for (unsigned round = 0; round < 64; round++) {
        bool busy = false;
        for (unsigned i = 0; i < PLAYERS; i++) busy |= deliver(&P[i]);
        for (unsigned i = 0; i < PLAYERS; i++) if (P[i].peer) tick(&P[i]);
        if (!busy) return;
    }
    assert(!"traffic never settled");
}

// Every online player holds every shared bit any player holds; host cache matches the union.
static void expect_converged(const char *what) {
    for (unsigned k = 0; k < SST_WORLD_KINDS; k++)
        for (unsigned b = 0; b < SST_WORLD_BITS; b++) {
            if (!sst_world_flag_allowed(k, b)) continue;
            bool any = false;
            for (unsigned i = 0; i < PLAYERS; i++) any |= bit(P[i].native[k], b) && bit(P[i].world.known[k], b);
            for (unsigned i = 0; i < PLAYERS; i++) {
                if (!P[i].peer || !any) continue;
                if (!bit(P[i].native[k], b)) {
                    fprintf(stderr, "  %s: %s lacks kind %u bit %u\n", what, P[i].name, k, b);
                    assert(!"progress lost");
                }
            }
            if (any) assert(h->flags[k * 65536 + b]);
        }
}
static void expect_never_shared(unsigned kind, unsigned b, int owner) {
    assert(!h->flags[kind * 65536 + b]);
    for (unsigned i = 0; i < PLAYERS; i++) {
        assert(!sst_world_pending(&P[i].world, kind, b));
        if ((int)i != owner) assert(!bit(P[i].native[kind], b));
    }
}
static void expect_rewards(unsigned index) {
    for (unsigned i = 0; i < PLAYERS; i++) {
        if (!P[i].peer) continue;
        if (P[i].granted[index] != 1) {
            fprintf(stderr, "  %s granted reward %u %u times\n", P[i].name, index, P[i].granted[index]);
            assert(!"reward lost or granted twice");
        }
    }
}

// Shared story, item and scene IDs (asserted below against the real policy).
enum { HOST, G1, G2, G3 };
static const unsigned story[] = {3, 8, 16, 17, 18, 19, 20, 21, 23, 25};
static const unsigned item[] = {9, 10, 56, 68, 95};
static const unsigned scene[] = {1, 5, 130, 260, 900};
static void check_ids(void) {
    for (unsigned i = 0; i < sizeof story / sizeof *story; i++) assert(sst_world_flag_allowed(SST_WORLD_STORY, story[i]));
    for (unsigned i = 0; i < sizeof item / sizeof *item; i++) assert(sst_world_flag_allowed(SST_WORLD_ITEM, item[i]));
    for (unsigned i = 0; i < sizeof scene / sizeof *scene; i++) assert(sst_world_flag_allowed(SST_WORLD_SCENE, scene[i]));
}
static void start_session(unsigned players) {
    reset();
    for (unsigned i = 0; i < players; i++) connect_player(&P[i]);
    settle();
    // Some progress everybody already shares before the restart.
    progress(&P[HOST], SST_WORLD_STORY, story[0]);
    progress(&P[G1], SST_WORLD_ITEM, item[0]);
    settle();
    expect_converged("before restart");
}

// 1. Guests keep playing while the host is gone; they reconnect before the host player does.
static void guests_progress_while_host_gone(void) {
    start_session(3);
    host_restart();
    progress(&P[G1], SST_WORLD_STORY, story[1]);
    progress(&P[G1], SST_WORLD_SCENE, scene[0]);
    progress(&P[G2], SST_WORLD_ITEM, item[1]);
    progress(&P[G2], SST_WORLD_STORY, story[2]);
    connect_player(&P[G1]); settle();
    connect_player(&P[G2]); settle();
    connect_player(&P[HOST]); settle();
    expect_converged("guests progressed while host gone");
    assert(bit(P[HOST].native[SST_WORLD_STORY], story[1]) && bit(P[HOST].native[SST_WORLD_ITEM], item[1]));
    // Pre-restart progress is held by the restarted host again (nobody had to redo it).
    assert(h->flags[story[0]] && h->flags[65536 + item[0]]);
    fprintf(stderr, "  guests progressed while host gone: converged, pre-restart cache rebuilt\n");
}

// 2. The host player keeps playing offline before re-hosting; guests reconnect first.
static void host_progress_offline(void) {
    start_session(3);
    host_restart();
    progress(&P[HOST], SST_WORLD_STORY, story[3]);
    progress(&P[HOST], SST_WORLD_SCENE, scene[1]);
    progress(&P[HOST], SST_WORLD_ITEM, item[2]);
    connect_player(&P[G2]); connect_player(&P[G1]); settle();
    connect_player(&P[HOST]); settle();
    expect_converged("host progressed offline");
    assert(bit(P[G1].native[SST_WORLD_SCENE], scene[1]) && bit(P[G2].native[SST_WORLD_ITEM], item[2]));
    // And the other way round: the host player first, a guest that progressed offline last.
    host_restart();
    progress(&P[G2], SST_WORLD_SCENE, scene[2]);
    progress(&P[HOST], SST_WORLD_STORY, story[4]);
    connect_player(&P[HOST]); settle();
    connect_player(&P[G1]); settle();
    connect_player(&P[G2]); settle();
    expect_converged("host first, guest last");
    fprintf(stderr, "  host progressed offline: converged in both reconnect orders\n");
}

// 3. Two guests diverge: one lost its link before the restart, both progress differently, then
// they and a fourth player who missed everything join a host with an empty cache.
static void diverging_guests(void) {
    start_session(3);
    disconnect_player(&P[G2]);
    progress(&P[G1], SST_WORLD_STORY, story[5]); // reaches the host before it exits, not G2
    progress(&P[G2], SST_WORLD_STORY, story[6]); // G2 is offline: queued
    settle();
    host_restart();
    progress(&P[G1], SST_WORLD_SCENE, scene[3]);
    progress(&P[G2], SST_WORLD_SCENE, scene[4]);
    progress(&P[G2], SST_WORLD_ITEM, item[3]);
    connect_player(&P[G2]); settle(); // alone on the new host: nothing to learn yet
    assert(!bit(P[G2].native[SST_WORLD_STORY], story[5]));
    connect_player(&P[G3]); settle();
    connect_player(&P[G1]); settle();
    expect_converged("diverging guests");
    assert(bit(P[G3].native[SST_WORLD_STORY], story[0]) && bit(P[G3].native[SST_WORLD_STORY], story[6]));
    connect_player(&P[HOST]); settle();
    expect_converged("diverging guests plus host");
    fprintf(stderr, "  diverging guests: union reached every player, including a late fourth\n");
}

// 4. 'local' and 'reserved-reward' story IDs never travel, before or after a restart, and a
// reserved ID's reward still arrives exactly once through its own transaction.
static void policy_local_and_reserved(void) {
    static const unsigned local[] = {292, 294, 296, 368, 399};
    static const unsigned reserved[] = {35, 326, 360, 553, 561, 636};
    for (unsigned i = 0; i < sizeof local / sizeof *local; i++) assert(!sst_world_flag_allowed(SST_WORLD_STORY, local[i]));
    for (unsigned i = 0; i < sizeof reserved / sizeof *reserved; i++) assert(!sst_world_flag_allowed(SST_WORLD_STORY, reserved[i]));
    start_session(3);
    progress(&P[G1], SST_WORLD_STORY, local[0]);
    progress(&P[HOST], SST_WORLD_STORY, reserved[0]);
    settle();
    host_restart();
    progress(&P[G2], SST_WORLD_STORY, local[1]);
    progress(&P[G1], SST_WORLD_STORY, reserved[1]);
    connect_player(&P[G1]); connect_player(&P[G2]); connect_player(&P[HOST]); settle();
    expect_never_shared(SST_WORLD_STORY, local[0], G1);
    expect_never_shared(SST_WORLD_STORY, local[1], G2);
    expect_never_shared(SST_WORLD_STORY, reserved[0], HOST);
    expect_never_shared(SST_WORLD_STORY, reserved[1], G1);
    // A raw FLAG for a reserved ID (an older or misbehaving client) is dropped by the host; a
    // raw 'local' ID is not the host's to judge, but no receiver admits it.
    uint8_t raw_reserved[4] = {0, reserved[2] & 0xff, reserved[2] >> 8, 1};
    receive_frame(h, P[G2].peer, FLAG, raw_reserved, sizeof raw_reserved);
    uint8_t raw_local[4] = {0, local[2] & 0xff, local[2] >> 8, 1};
    receive_frame(h, P[G2].peer, FLAG, raw_local, sizeof raw_local);
    settle();
    assert(!h->flags[reserved[2]]);
    for (unsigned i = 0; i < PLAYERS; i++) {
        assert(!bit(P[i].native[SST_WORLD_STORY], reserved[2]) && !bit(P[i].native[SST_WORLD_STORY], local[2]));
        assert(!bit(P[i].world.known[SST_WORLD_STORY], local[2]));
    }
    // Cawlin's letter pack: the reserved completion stays personal, the reward travels once.
    unsigned quest = SST_CONTAINER_CHESTS + reserved[3];
    assert(sst_chest_quest_flag(quest) == reserved[3]);
    set(P[G1].native[SST_WORLD_STORY], reserved[3]);
    open_reward(&P[G1], quest, 35);
    settle();
    host_restart();
    connect_player(&P[HOST]); connect_player(&P[G2]); connect_player(&P[G1]); settle();
    connect_player(&P[G3]); settle();
    expect_rewards(quest);
    expect_never_shared(SST_WORLD_STORY, reserved[3], G1);
    fprintf(stderr, "  local/reserved-reward: never cached or applied across restarts; the quest pack arrives once\n");
}

// 5. Rewards across two restarts: a chest opened before, one opened while the host was gone,
// and a player who missed both. Every announce after each restart replays the claims; every
// player is granted each reward exactly once.
static void rewards_not_regranted(void) {
    static const struct { unsigned index; uint16_t item; } chest[] = {{2, 10}, {15, 94}}; // catalogued pairs (server/reward-catalogue.json)
    for (unsigned i = 0; i < 2; i++) {
        SstChestReward r = {.index = (uint16_t)chest[i].index, .item = chest[i].item};
        assert(sst_chest_valid(&r) && sst_chest_known_item(chest[i].index) == chest[i].item);
    }
    start_session(3);
    open_reward(&P[G1], chest[0].index, chest[0].item);
    settle();
    expect_rewards(chest[0].index);
    host_restart();
    open_reward(&P[G2], chest[1].index, chest[1].item); // offline: its claim waits for the announce
    connect_player(&P[G1]); connect_player(&P[HOST]); settle();
    connect_player(&P[G2]); settle();
    expect_rewards(chest[0].index); expect_rewards(chest[1].index);
    host_restart();
    connect_player(&P[G2]); connect_player(&P[G1]); connect_player(&P[HOST]); settle();
    connect_player(&P[G3]); settle();
    expect_rewards(chest[0].index); expect_rewards(chest[1].index);
    assert(h->chests[chest[0].index] == chest[0].item && h->chests[chest[1].index] == chest[1].item);
    fprintf(stderr, "  rewards: two restarts, each player granted each reward once\n");
}

// Every online player owns this bit in their save (not only "someone knows it").
static void expect_everyone(const char *what, unsigned kind, unsigned b) {
    for (unsigned i = 0; i < PLAYERS; i++) {
        if (!P[i].peer || bit(P[i].native[kind], b)) continue;
        fprintf(stderr, "  %s: %s lacks kind %u bit %u\n", what, P[i].name, kind, b);
        assert(!"progress lost across a game restart");
    }
}
// The game process exits during an outage and starts again: everything in memory is gone (known,
// pending, chest cache, the offline flag queue, the scene catch-up queue and its arming). The save
// (native bits, receipts) and the scene history file stay. The bridge then runs offline.
static void game_restart(RPlayer *p) {
    assert(!p->peer);
    // The dying process's last offline tick left the carry file equal to what it would lose.
    static SstOutageCarry out;
    sst_outage_capture(&out, &p->catchup, &p->world, p->session_key);
    if (p->carry_restore) sst_outage_merge_pending(&out, &p->carry);
    assert(sst_outage_empty(&out) ? sst_outage_remove(p->carry_path) : sst_outage_save(&out, p->carry_path));
    memset(&p->world, 0, sizeof p->world); memset(&p->chests, 0, sizeof p->chests);
    p->offline_n = 0; p->hold = false; p->table = 0;
    sst_scene_catchup_reset(&p->catchup);
    scene_table(p, p->scene_base); // first ready sample primes on the loaded save
    // The new process's first ready gameplay frame: queue carried rises and restore the arming.
    SstHistoryResult r = sst_outage_load(&p->carry, p->carry_path);
    assert(r == SST_HISTORY_OK || r == SST_HISTORY_MISSING);
    p->carry_restore = r == SST_HISTORY_OK;
    if (p->carry_restore) sst_outage_restore_scenes(&p->carry, &p->catchup);
}

// 6. A guest holds received flags (loading, event), loses its link, and its game restarts before
// they were applied. The host kept running: WORLD_REQUEST replays its cache on reconnect.
static void restart_with_held_flags_host_alive(void) {
    start_session(3);
    P[G2].hold = true;
    progress(&P[G1], SST_WORLD_STORY, story[7]);
    progress(&P[G1], SST_WORLD_ITEM, item[4]);
    progress(&P[G1], SST_WORLD_SCENE, scene[2]);
    settle();
    assert(sst_world_pending(&P[G2].world, SST_WORLD_STORY, story[7]) && !bit(P[G2].native[SST_WORLD_STORY], story[7]));
    disconnect_player(&P[G2]);
    game_restart(&P[G2]);
    connect_player(&P[G2]); settle();
    expect_everyone("held flags, host alive", SST_WORLD_STORY, story[7]);
    expect_everyone("held flags, host alive", SST_WORLD_ITEM, item[4]);
    expect_everyone("held flags, host alive", SST_WORLD_SCENE, scene[2]);
    expect_converged("held flags, host alive");
    fprintf(stderr, "  held flags, game restarted, host alive: replayed by WORLD_REQUEST\n");
}

// 7. Every teammate restarted too (host process included): nobody's memory survives. Story and
// item bits come back from the setter's save; scene switches only from a scene history file.
static void restart_with_held_flags_everyone_restarted(void) {
    start_session(3);
    P[G2].hold = true;
    P[G1].table = 1 + scene[3] / 128; // G1 is elsewhere: the host's switch waits for its table
    progress(&P[G1], SST_WORLD_STORY, story[8]);
    progress(&P[G1], SST_WORLD_ITEM, item[3]);
    progress(&P[G1], SST_WORLD_SCENE, scene[3]);        // loaded table: recorded in G1's history
    progress_other_table(&P[HOST], scene[4]);            // other table: in the host's save only
    settle();
    for (unsigned i = G1; i <= G2; i++)
        assert(sst_world_pending(&P[i].world, SST_WORLD_SCENE, scene[4]) && !bit(P[i].native[SST_WORLD_SCENE], scene[4]));
    host_restart();
    for (unsigned i = 0; i < 3; i++) game_restart(&P[i]);
    connect_player(&P[G2]); settle();
    connect_player(&P[HOST]); connect_player(&P[G1]); settle();
    expect_everyone("everyone restarted", SST_WORLD_STORY, story[8]);
    expect_everyone("everyone restarted", SST_WORLD_ITEM, item[3]);
    expect_everyone("everyone restarted", SST_WORLD_SCENE, scene[3]);
    expect_everyone("everyone restarted", SST_WORLD_SCENE, scene[4]);
    expect_converged("everyone restarted");
    fprintf(stderr, "  held flags, every game and the host restarted: converged\n");
}

// 8. Scene switches set offline (after this save was online) and saved, then the game restarts
// before the link is back; one more switch after the restart, still offline. No teammate ever had
// them, so only the setter can announce them.
static void offline_scenes_then_restart(void) {
    static const unsigned extra[] = {2, 6, 131};
    for (unsigned i = 0; i < 3; i++) assert(sst_world_flag_allowed(SST_WORLD_SCENE, extra[i]));
    start_session(3);
    disconnect_player(&P[G1]);
    progress(&P[G1], SST_WORLD_SCENE, extra[0]);
    progress(&P[G1], SST_WORLD_SCENE, extra[1]);
    assert(sst_scene_catchup_pending(&P[G1].catchup));
    game_restart(&P[G1]);
    progress(&P[G1], SST_WORLD_SCENE, extra[2]);
    connect_player(&P[G1]); settle();
    for (unsigned i = 0; i < 3; i++) expect_everyone("offline scenes then restart", SST_WORLD_SCENE, extra[i]);
    expect_converged("offline scenes then restart");
    fprintf(stderr, "  offline scene switches, game restarted before reconnect: announced\n");
}

// 9. Carry edges: two restarts before the link returns keep held flags and offline switches; a
// switch reloaded away without saving is dropped; the carry of another session is not handed over;
// a damaged file is refused (nothing restored, the game still starts); an outage that ends in the
// same process removes the file.
static void outage_carry_edges(void) {
    assert(sst_world_flag_allowed(SST_WORLD_SCENE, 7) && sst_world_flag_allowed(SST_WORLD_SCENE, 9));
    start_session(3);
    P[G2].hold = true;
    progress(&P[G1], SST_WORLD_STORY, story[9]);
    settle();
    disconnect_player(&P[G2]);
    progress(&P[G2], SST_WORLD_SCENE, 7);
    progress(&P[G2], SST_WORLD_SCENE, 9);
    game_restart(&P[G2]);
    P[G2].native[SST_WORLD_SCENE][9 / 8] &= (uint8_t)~(1u << (9 % 8)); // reloaded without saving
    game_restart(&P[G2]);
    assert(sst_world_pending(&P[G2].world, SST_WORLD_STORY, story[9]) == false); // still carried only
    assert(P[G2].carry_restore && bit(P[G2].carry.pending[SST_WORLD_STORY], story[9]));
    host_restart(); // nobody else can replay story[9] to G2 now, except G1's own save
    for (unsigned i = 0; i < 2; i++) game_restart(&P[i]);
    P[G1].native[SST_WORLD_STORY][story[9] / 8] &= (uint8_t)~(1u << (story[9] % 8)); // G1 never saved it
    connect_player(&P[G2]); settle();
    assert(bit(P[G2].native[SST_WORLD_STORY], story[9]) && bit(P[G2].native[SST_WORLD_SCENE], 7));
    assert(!bit(P[G2].native[SST_WORLD_SCENE], 9) && !h->flags[2 * 65536 + 9]);
    connect_player(&P[G1]); connect_player(&P[HOST]); settle();
    expect_everyone("carry edges", SST_WORLD_STORY, story[9]);
    expect_everyone("carry edges", SST_WORLD_SCENE, 7);
    expect_converged("carry edges");
    // Another session's carry: rises were cleared by the bridge's new-session reset; pending stays out.
    static SstWorld w; static SstSceneCatchup c; static SstOutageCarry o, back;
    memset(&w, 0, sizeof w); sst_scene_catchup_reset(&c);
    sst_world_receive(&w, SST_WORLD_STORY, story[0], 1);
    sst_outage_capture(&o, &c, &w, "room/team");
    assert(!sst_outage_empty(&o) && sst_outage_save(&o, P[G3].carry_path));
    assert(sst_outage_load(&back, P[G3].carry_path) == SST_HISTORY_OK && !memcmp(&o, &back, sizeof o));
    memset(&w, 0, sizeof w);
    assert(!sst_outage_restore_pending(&back, "other/team", &w) && !sst_world_pending(&w, SST_WORLD_STORY, story[0]));
    assert(sst_outage_restore_pending(&back, "room/team", &w) == 1 && sst_world_pending(&w, SST_WORLD_STORY, story[0]));
    // A local ID written into the file by hand is refused on restore, like on the wire.
    back.pending[SST_WORLD_STORY][293 / 8] |= 1u << (293 % 8);
    memset(&w, 0, sizeof w);
    assert(sst_outage_restore_pending(&back, "room/team", &w) == 1 && !sst_world_pending(&w, SST_WORLD_STORY, 293));
    FILE *f = fopen(P[G3].carry_path, "r+b"); assert(f);
    fseek(f, 40, SEEK_SET); fputc(0x5a, f); fclose(f);
    assert(sst_outage_load(&back, P[G3].carry_path) == SST_HISTORY_INVALID);
    assert(sst_outage_remove(P[G3].carry_path) && sst_outage_remove(P[G3].carry_path));
    assert(sst_outage_load(&back, P[G3].carry_path) == SST_HISTORY_MISSING);
    // Unarmed, nothing queued or pending: no file is kept.
    memset(&w, 0, sizeof w); sst_scene_catchup_reset(&c);
    sst_outage_capture(&o, &c, &w, "room/team"); assert(sst_outage_empty(&o));
    sst_scene_catchup_arm(&c); sst_outage_capture(&o, &c, &w, "room/team"); assert(!sst_outage_empty(&o));
    fprintf(stderr, "  outage carry: two restarts, reload drop, other session, damaged file\n");
}

int main(void) {
    const char *names[PLAYERS] = {"host", "guest1", "guest2", "guest3"};
    for (unsigned i = 0; i < PLAYERS; i++) P[i].name = names[i];
    check_ids();
    guests_progress_while_host_gone();
    host_progress_offline();
    diverging_guests();
    policy_local_and_reserved();
    rewards_not_regranted();
    restart_with_held_flags_host_alive();
    restart_with_held_flags_everyone_restarted();
    offline_scenes_then_restart();
    outage_carry_edges();
    for (unsigned i = 0; i < PLAYERS; i++) sst_outage_remove(P[i].carry_path);
    free(h);
    puts("restart resync PASS: after a host restart, guest/host offline progress and diverging guests converge; "
         "local and reserved-reward IDs never travel; rewards are granted once; a game restarted during an "
         "outage keeps its held flags and offline scene switches");
    return 0;
}
