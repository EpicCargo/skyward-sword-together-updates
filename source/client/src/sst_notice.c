// See sst_notice.h. Pure C11: no sockets, threads, game memory or UI.
#include "sst_notice.h"

#include <stdio.h>
#include <string.h>

static bool link_kind(SstNoticeKind k) {
    return k == SST_NOTICE_LINK_LOST || k == SST_NOTICE_RECONNECTING || k == SST_NOTICE_RECONNECTED;
}

static void drop_at(SstNoticeState *s, int i) {
    memmove(&s->notices[i], &s->notices[i + 1], (size_t)(s->count - i - 1) * sizeof *s->notices);
    s->count--;
}

// Newest wins: one link notice at a time, one notice per peer.
static SstNotice *push(SstNoticeState *s, SstNoticeKind kind, uint16_t peer, uint64_t now) {
    for (int i = s->count - 1; i >= 0; i--) {
        SstNoticeKind k = s->notices[i].kind;
        if (link_kind(kind) ? link_kind(k) : (!link_kind(k) && s->notices[i].peer == peer)) drop_at(s, i);
    }
    if (s->count == SST_NOTICE_MAX) drop_at(s, 0);
    SstNotice *n = &s->notices[s->count++];
    memset(n, 0, sizeof *n);
    n->kind = kind; n->peer = peer; n->born_ms = now;
    return n;
}

// The network reason without a trailing period, so it can be embedded in a sentence.
static void reason(const char *why, char *out, size_t cap) {
    snprintf(out, cap, "%.150s", why);
    size_t len = strlen(out);
    while (len && (out[len - 1] == '.' || out[len - 1] == ' ')) out[--len] = 0;
}

static const char *peer_name(const SstNoticePeer *p) { return p->name[0] ? p->name : "A player"; }

static const SstNoticePeer *find(const SstNoticePeer *list, int n, uint16_t id) {
    for (int i = 0; i < n; i++) if (list[i].id == id) return &list[i];
    return NULL;
}

static void clear_leaving(SstNoticeState *s) { memset(s->leaving, 0, sizeof s->leaving); }

static void baseline(SstNoticeState *s, const SstNoticeSample *in) {
    int n = in->status == SST_ONLINE ? in->peer_count : 0;
    if (n < 0) n = 0;
    if (n > SST_MAX_PLAYERS) n = SST_MAX_PLAYERS;
    s->peer_count = n;
    for (int i = 0; i < n; i++) {
        s->peers[i] = in->peers[i];
        s->peers[i].name[SST_STR - 1] = 0;
    }
}

void sst_notice_init(SstNoticeState *s) { memset(s, 0, sizeof *s); }

static void diff_roster(SstNoticeState *s, const SstNoticeSample *in, uint64_t now) {
    int n = in->peer_count < 0 ? 0 : in->peer_count > SST_MAX_PLAYERS ? SST_MAX_PLAYERS : in->peer_count;
    for (int i = 0; i < n; i++) {
        const SstNoticePeer *p = &in->peers[i];
        if (!p->id || find(s->peers, s->peer_count, p->id)) continue;
        bool returning = false;
        for (int j = 0; j < SST_MAX_PLAYERS; j++)
            if (s->leaving[j].used && s->leaving[j].peer.id == p->id) { s->leaving[j].used = false; returning = true; }
        if (returning) continue; // brief roster gap: no "left" and no "joined"
        if (!s->in_game) continue; // title/loading: stale by the time gameplay starts
        SstNoticePeer named = *p; named.name[SST_STR - 1] = 0;
        snprintf(push(s, SST_NOTICE_PEER_JOINED, p->id, now)->text, SST_NOTICE_TEXT, "%s joined the session.",
                 peer_name(&named));
    }
    for (int i = 0; i < s->peer_count; i++) {
        if (find(in->peers, n, s->peers[i].id)) continue;
        for (int j = 0; j < SST_MAX_PLAYERS; j++) if (!s->leaving[j].used) {
            s->leaving[j].used = true; s->leaving[j].peer = s->peers[i]; s->leaving[j].at_ms = now;
            break;
        }
    }
    baseline(s, in);
    for (int j = 0; j < SST_MAX_PLAYERS; j++) {
        if (!s->leaving[j].used || now - s->leaving[j].at_ms < SST_NOTICE_LEAVE_SETTLE_MS) continue;
        s->leaving[j].used = false;
        if (!s->in_game) continue;
        snprintf(push(s, SST_NOTICE_PEER_LEFT, s->leaving[j].peer.id, now)->text, SST_NOTICE_TEXT,
                 "%s left the session.", peer_name(&s->leaving[j].peer));
    }
}

void sst_notice_observe(SstNoticeState *s, const SstNoticeSample *in, uint64_t now) {
    for (int i = s->count - 1; i >= 0; i--) {
        const SstNotice *n = &s->notices[i];
        if (n->shown_ms ? now - n->shown_ms >= SST_NOTICE_SHOW_MS : now - n->born_ms >= SST_NOTICE_UNSHOWN_MS)
            drop_at(s, i);
    }
    s->drawable = in->drawable;
    s->in_game = in->in_game;
    if (!s->started) {
        // Whatever is already true at startup is not news.
        s->started = true; s->status = in->status; s->generation = in->generation;
        if (in->roster_valid) baseline(s, in);
    } else if (in->status == SST_ONLINE) {
        if (in->roster_valid) {
            if (s->status != SST_ONLINE || in->generation != s->generation) {
                // A handshake completed: its WELCOME roster is the new baseline, not news.
                if (s->lost) snprintf(push(s, SST_NOTICE_RECONNECTED, 0, now)->text, SST_NOTICE_TEXT,
                                      "Co-op link restored.");
                s->lost = false;
                clear_leaving(s);
                baseline(s, in);
                s->status = SST_ONLINE; s->generation = in->generation;
            } else if (in->failure != SST_FAIL_NONE) {
                clear_leaving(s); // tearing down: the roster is being cleared, nobody left
            } else {
                diff_roster(s, in, now);
            }
        }
    } else {
        char why[160];
        reason(in->why, why, sizeof why);
        clear_leaving(s);
        if (s->status == SST_ONLINE && why[0]) {
            s->lost = true;
            if (in->status == SST_CONNECTING)
                snprintf(push(s, SST_NOTICE_RECONNECTING, 0, now)->text, SST_NOTICE_TEXT,
                         "Co-op link lost: %s. Reconnecting...", why);
            else
                snprintf(push(s, SST_NOTICE_LINK_LOST, 0, now)->text, SST_NOTICE_TEXT, "Co-op link lost: %s.", why);
        } else if (s->lost && s->status == SST_CONNECTING && in->status != SST_CONNECTING) {
            // sst_net's retry loop only ever leaves CONNECTING for ONLINE or for FAILED (a final
            // rejection). OFFLINE from CONNECTING means sst_net_stop ran (Disconnect, a new Join,
            // the session lease ending): it keeps the last retry's error text, so the reason is
            // stale and must not be shown as why retrying stopped.
            if (in->status == SST_FAILED)
                snprintf(push(s, SST_NOTICE_LINK_LOST, 0, now)->text, SST_NOTICE_TEXT, "Co-op reconnect stopped%s%s.",
                         why[0] ? ": " : "", why);
            else
                for (int i = s->count - 1; i >= 0; i--) if (link_kind(s->notices[i].kind)) drop_at(s, i);
            s->lost = false;
        }
        // An intentional Disconnect while online sets no reason: silent, nothing to "restore" later.
        s->status = in->status; s->generation = in->generation;
        s->peer_count = 0;
    }
    if (s->drawable)
        for (int i = 0; i < s->count; i++) if (!s->notices[i].shown_ms) s->notices[i].shown_ms = now ? now : 1;
}

int sst_notice_visible(const SstNoticeState *s, uint64_t now, SstNotice *out, int max) {
    if (!s->drawable) return 0;
    int n = 0;
    for (int i = 0; i < s->count && n < max; i++) {
        const SstNotice *v = &s->notices[i];
        if (v->shown_ms && now - v->shown_ms < SST_NOTICE_SHOW_MS) out[n++] = *v;
    }
    return n;
}

float sst_notice_alpha(const SstNotice *n, uint64_t now) {
    if (!n->shown_ms || now - n->shown_ms >= SST_NOTICE_SHOW_MS) return 0.0f;
    uint64_t left = SST_NOTICE_SHOW_MS - (now - n->shown_ms);
    return left >= SST_NOTICE_FADE_MS ? 1.0f : (float)left / (float)SST_NOTICE_FADE_MS;
}

bool sst_notice_pending(const SstNoticeState *s) {
    if (s->count) return true;
    for (int j = 0; j < SST_MAX_PLAYERS; j++) if (s->leaving[j].used) return true;
    return false;
}
