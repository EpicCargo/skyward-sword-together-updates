// See sst_notice.h. Pure C11: no sockets, threads, game memory or UI.
#include "sst_notice.h"
#include "sst_udp.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static bool link_kind(SstNoticeKind k) {
    return k == SST_NOTICE_LINK_LOST || k == SST_NOTICE_RECONNECTING || k == SST_NOTICE_RECONNECTED ||
        k == SST_NOTICE_JOIN_FAILED;
}

static bool catchup_kind(SstNoticeKind k) { return k == SST_NOTICE_CATCHING_UP || k == SST_NOTICE_CAUGHT_UP; }
// Notices replace others of their category: link news, catch-up progress, save binding, or news
// about one peer.
static bool save_kind(SstNoticeKind k) { return k == SST_NOTICE_SAVE_PAUSED || k == SST_NOTICE_SAVE_RESUMED; }
static int category(SstNoticeKind k) { return link_kind(k) ? 1 : catchup_kind(k) ? 2 : save_kind(k) ? 3 : 0; }

// One short next step per first-join failure class; the full hint stays in the Multiplayer tab.
static const char *join_hint(SstNetFailure f) {
    switch (f) {
    case SST_FAIL_RESOLVE: return "Check the host address. ";
    case SST_FAIL_CONNECT_TIMEOUT: return "Check the address and the host's TCP port forward. ";
    case SST_FAIL_CONNECT_REFUSED: return "Is the host hosting on that port? ";
    case SST_FAIL_CONNECT_UNREACHABLE: return "Check your network or VPN. ";
    case SST_FAIL_HANDSHAKE_TIMEOUT: return "Is that an SST host or relay? ";
    default: return "";
    }
}

static void drop_at(SstNoticeState *s, int i) {
    memmove(&s->notices[i], &s->notices[i + 1], (size_t)(s->count - i - 1) * sizeof *s->notices);
    s->count--;
}

bool sst_notice_is_problem(SstNoticeKind k) {
    return k == SST_NOTICE_LINK_LOST || k == SST_NOTICE_RECONNECTING || k == SST_NOTICE_JOIN_FAILED ||
        k == SST_NOTICE_UDP_BLOCKED;
}

// Control bytes (a newline in a name or a host's reason) would break the one-box toast layout.
static void plain(char *t) {
    for (; *t; t++) if ((unsigned char)*t < 0x20 || *t == 0x7f) *t = ' ';
}

// Newest wins: one link notice at a time, one catch-up notice, one notice per peer. When the queue
// is full the oldest notice of the same or lower priority makes room; if every queued notice is a
// problem and the new one is only news, the news is dropped (NULL).
static SstNotice *push(SstNoticeState *s, SstNoticeKind kind, uint16_t peer, uint64_t now) {
    for (int i = s->count - 1; i >= 0; i--) {
        SstNoticeKind k = s->notices[i].kind;
        if (category(k) == category(kind) && (category(kind) || s->notices[i].peer == peer)) drop_at(s, i);
    }
    if (s->count == SST_NOTICE_MAX) {
        int victim = -1; // the oldest news, else (for a new problem) the oldest problem
        for (int i = 0; i < s->count && victim < 0; i++) if (!sst_notice_is_problem(s->notices[i].kind)) victim = i;
        if (victim < 0 && sst_notice_is_problem(kind)) victim = 0;
        if (victim < 0) return NULL;
        drop_at(s, victim);
    }
    SstNotice *n = &s->notices[s->count++];
    memset(n, 0, sizeof *n);
    n->kind = kind; n->peer = peer; n->born_ms = now;
    return n;
}

// push + text. The text is cut on a UTF-8 boundary and kept to one line.
static SstNotice *say(SstNoticeState *s, SstNoticeKind kind, uint16_t peer, uint64_t now, const char *fmt, ...) {
    SstNotice *n = push(s, kind, peer, now);
    if (!n) return NULL;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(n->text, sizeof n->text, fmt, ap);
    va_end(ap);
    n->text[sst_utf8_prefix(n->text, sizeof n->text - 1)] = 0;
    plain(n->text);
    return n;
}

// The network reason without a trailing period, so it can be embedded in a sentence. At most max
// bytes, never splitting a UTF-8 character (OS error texts can be localized).
static void reason(const char *why, char *out, size_t cap, size_t max) {
    if (max > cap - 1) max = cap - 1;
    size_t len = sst_utf8_prefix(why, max);
    memcpy(out, why, len);
    out[len] = 0;
    plain(out);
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
        s->peers[i].name[sst_utf8_prefix(s->peers[i].name, SST_STR - 1)] = 0;
        plain(s->peers[i].name);
    }
}

void sst_notice_init(SstNoticeState *s) { memset(s, 0, sizeof *s); }

static void drop_kind(SstNoticeState *s, SstNoticeKind kind) {
    for (int i = s->count - 1; i >= 0; i--) if (s->notices[i].kind == kind) drop_at(s, i);
}

// "Catching up with your team..." once gameplay has waited SST_NOTICE_CATCHUP_SLOW_MS for a
// handshake catch-up, kept up while it runs, then "Caught up (...)". A catch-up that ends without
// completing (link lost, reconnect) silently withdraws its notice; the reconnect's own catch-up
// (a new serial) starts over, so stale counts are never reported.
static void follow_catchup(SstNoticeState *s, const SstNoticeSample *in, uint64_t now) {
    const SstNetCatchup *c = &in->catchup;
    if (c->serial != s->catchup_serial) {
        drop_kind(s, SST_NOTICE_CATCHING_UP);
        s->catchup_serial = c->serial;
        s->catchup_wait_ms = s->catchup_last_ms = 0;
        s->catchup_announced = false;
        s->catchup_closed = !c->serial;
    }
    s->catchup_moving = false;
    if (s->catchup_closed) return;
    bool live = in->status == SST_ONLINE && in->failure == SST_FAIL_NONE;
    if (c->active && live) {
        // Once the host has finished, the rest is the game draining its queues. While the game
        // holds that (an event, a pause, a file hold) gameplay is not waiting on the catch-up:
        // the wait clock stops and an announced notice is no longer held up.
        s->catchup_moving = in->in_game && (!c->marker || c->drain_age_ms < SST_NOTICE_CATCHUP_STALL_MS);
        if (!s->catchup_moving) { s->catchup_last_ms = 0; return; } // title/loading/held time does not count
        if (s->catchup_last_ms && now > s->catchup_last_ms) s->catchup_wait_ms += now - s->catchup_last_ms;
        s->catchup_last_ms = now;
        if (!s->catchup_announced && s->catchup_wait_ms >= SST_NOTICE_CATCHUP_SLOW_MS) {
            s->catchup_announced = true;
            say(s, SST_NOTICE_CATCHING_UP, 0, now, "Catching up with your team...");
        }
        return;
    }
    s->catchup_closed = true;
    drop_kind(s, SST_NOTICE_CATCHING_UP);
    // Completed after an announcement, and still in gameplay: report what arrived.
    if (c->complete && s->catchup_announced && in->in_game)
        say(s, SST_NOTICE_CAUGHT_UP, 0, now, "Caught up (%u story flag%s, %u chest%s).",
                 c->story_flags, c->story_flags == 1 ? "" : "s", c->chests, c->chests == 1 ? "" : "s");
}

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
        // The built-in host sends an empty WELCOME list, then one JOIN per present player; a
        // sample between them must not announce the existing players as new arrivals.
        if (now < s->roster_settle_ms) continue;
        SstNoticePeer named = *p; named.name[sst_utf8_prefix(named.name, SST_STR - 1)] = 0;
        plain(named.name);
        // Back soon after a "left": one notice for the round trip. If the "left" was never seen
        // (menu open, cutscene), the round trip is not news at all.
        bool back = false;
        for (int j = 0; j < SST_MAX_PLAYERS; j++)
            if (s->left[j].id == p->id) {
                back = now - s->left[j].at_ms < SST_NOTICE_REJOIN_MS;
                s->left[j].id = 0;
            }
        if (back) {
            bool unseen = false;
            for (int k = s->count - 1; k >= 0; k--)
                if (s->notices[k].kind == SST_NOTICE_PEER_LEFT && s->notices[k].peer == p->id) {
                    unseen = !s->notices[k].shown_ms;
                    drop_at(s, k);
                }
            if (!unseen) say(s, SST_NOTICE_PEER_JOINED, p->id, now, "%s is back.", peer_name(&named));
            continue;
        }
        say(s, SST_NOTICE_PEER_JOINED, p->id, now, "%s joined the session.", peer_name(&named));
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
        uint16_t id = s->leaving[j].peer.id;
        if (!say(s, SST_NOTICE_PEER_LEFT, id, now, "%s left the session.", peer_name(&s->leaving[j].peer))) continue;
        int slot = 0; // remember it for "is back": a free slot, else the oldest
        for (int k = 0; k < SST_MAX_PLAYERS; k++) {
            if (s->left[k].id == id || !s->left[k].id) { slot = k; break; }
            if (s->left[k].at_ms < s->left[slot].at_ms) slot = k;
        }
        s->left[slot].id = id; s->left[slot].at_ms = now;
    }
}

void sst_notice_observe(SstNoticeState *s, const SstNoticeSample *in, uint64_t now) {
    for (int i = s->count - 1; i >= 0; i--) {
        const SstNotice *n = &s->notices[i];
        // Progress stays fully visible while its catch-up moves; it is removed once replaced or ended.
        if (n->kind == SST_NOTICE_CATCHING_UP && s->catchup_moving && n->shown_ms &&
            now - n->shown_ms > SST_NOTICE_SHOW_MS / 2)
            s->notices[i].shown_ms = now - SST_NOTICE_SHOW_MS / 2;
        // A link that is still down in gameplay is not stale: a long cutscene must not swallow it.
        bool ongoing = (n->kind == SST_NOTICE_LINK_LOST || n->kind == SST_NOTICE_RECONNECTING) && in->in_game &&
            in->status != SST_ONLINE && s->lost;
        if (n->shown_ms ? now - n->shown_ms >= SST_NOTICE_SHOW_MS : !ongoing && now - n->born_ms >= SST_NOTICE_UNSHOWN_MS) {
            // Ongoing problems are not stale like roster news: re-announce once gameplay can show them.
            if (!n->shown_ms && n->kind == SST_NOTICE_JOIN_FAILED) s->join_failure = SST_FAIL_NONE;
            if (!n->shown_ms && n->kind == SST_NOTICE_UDP_BLOCKED) s->udp_noticed = false;
            if (!n->shown_ms && n->kind == SST_NOTICE_SAVE_PAUSED) s->save_paused = false;
            drop_at(s, i);
        }
    }
    s->drawable = in->drawable && !in->held;
    s->in_game = in->in_game;
    if (!s->started) {
        // Whatever is already true at startup is not news. An online sample with a torn roster
        // is no baseline: wait for a consistent one, or its peers would all be "joined" next.
        if (in->status != SST_ONLINE || in->roster_valid) {
            s->started = true; s->status = in->status; s->generation = in->generation;
            if (in->roster_valid) baseline(s, in);
        }
    } else if (in->status == SST_ONLINE) {
        if (in->roster_valid) {
            if (s->status != SST_ONLINE || in->generation != s->generation) {
                // A handshake completed: its WELCOME roster is the new baseline, not news.
                if (s->lost && now - s->lost_at_ms < SST_NOTICE_LINK_GRACE_MS) {
                    // Back within the grace: the loss was never shown. One short notice for the
                    // blip, and none for further blips soon after (a flapping link is not spam).
                    for (int i = s->count - 1; i >= 0; i--) if (link_kind(s->notices[i].kind)) drop_at(s, i);
                    if (!s->blip_ms || now - s->blip_ms >= SST_NOTICE_FLAP_QUIET_MS) {
                        s->blip_ms = now ? now : 1;
                        say(s, SST_NOTICE_RECONNECTED, 0, now, "Co-op link dropped briefly and is back.");
                    }
                } else if (s->lost) {
                    say(s, SST_NOTICE_RECONNECTED, 0, now, "Co-op link restored.");
                } else if (s->join_failure != SST_FAIL_NONE) {
                    say(s, SST_NOTICE_RECONNECTED, 0, now, "Co-op connected.");
                }
                s->lost = false;
                s->join_failure = SST_FAIL_NONE;
                clear_leaving(s);
                memset(s->left, 0, sizeof s->left);
                baseline(s, in);
                s->roster_settle_ms = now + SST_NOTICE_ROSTER_SETTLE_MS;
                s->status = SST_ONLINE; s->generation = in->generation;
            } else if (in->failure != SST_FAIL_NONE) {
                clear_leaving(s); // tearing down: the roster is being cleared, nobody left
            } else {
                diff_roster(s, in, now);
            }
        }
        if (in->failure == SST_FAIL_NONE && in->udp_state == SST_UDP_STATE_BLOCKED && !s->udp_noticed) {
            s->udp_noticed = true;
            say(s, SST_NOTICE_UDP_BLOCKED, 0, now,
                "Co-op movement uses TCP: the host never answered UDP. Host: allow and forward UDP on the game port.");
        }
    } else {
        char why[160], short_why[160];
        reason(in->why, why, sizeof why, 150);
        reason(in->why, short_why, sizeof short_why, 110);
        clear_leaving(s);
        // Stopped, or a fresh sst_net_start (it clears the failure): the next problem is news again.
        // A new session (Disconnect, or a Join after a final failure) may reach another host: say
        // UDP is blocked again. Auto-reconnect retries keep the flag, so a flapping link is quiet.
        if (in->status == SST_OFFLINE || in->status == SST_FAILED) s->udp_noticed = false;
        if (in->status == SST_OFFLINE || in->failure == SST_FAIL_NONE) s->join_failure = SST_FAIL_NONE;
        else if (s->status != SST_ONLINE && !s->lost && why[0] && in->failure != SST_FAIL_NONE &&
                 in->failure != s->join_failure) {
            // A join that has never reached ONLINE: once per failure class, not on every backoff retry.
            s->join_failure = in->failure;
            if (in->status == SST_CONNECTING)
                say(s, SST_NOTICE_JOIN_FAILED, 0, now, "Co-op join failed: %s. %sRetrying...", short_why,
                    join_hint(in->failure));
            else
                say(s, SST_NOTICE_JOIN_FAILED, 0, now, "Co-op join %s: %s.",
                    in->failure == SST_FAIL_REJECTED ? "rejected" : "failed", why);
        }
        if (s->status == SST_ONLINE && why[0]) {
            s->lost = true;
            s->lost_at_ms = now;
            SstNotice *n = in->status == SST_CONNECTING
                ? say(s, SST_NOTICE_RECONNECTING, 0, now, "Co-op link lost: %s. Reconnecting...", why)
                : say(s, SST_NOTICE_LINK_LOST, 0, now, "Co-op link lost: %s.", why);
            if (n) n->hold_until_ms = now + SST_NOTICE_LINK_GRACE_MS; // a quick restore replaces it unseen
        } else if (s->lost && s->status == SST_CONNECTING && in->status != SST_CONNECTING) {
            // sst_net's retry loop only ever leaves CONNECTING for ONLINE or for FAILED (a final
            // rejection). OFFLINE from CONNECTING means sst_net_stop ran (Disconnect, a new Join,
            // the session lease ending): it keeps the last retry's error text, so the reason is
            // stale and must not be shown as why retrying stopped.
            if (in->status == SST_FAILED)
                say(s, SST_NOTICE_LINK_LOST, 0, now, "Co-op reconnect stopped%s%s.", why[0] ? ": " : "", why);
            else
                for (int i = s->count - 1; i >= 0; i--) if (link_kind(s->notices[i].kind)) drop_at(s, i);
            s->lost = false;
            s->join_failure = in->failure; // already explained by "reconnect stopped": no second join notice
        }
        // An intentional Disconnect while online sets no reason: silent, nothing to "restore" later.
        s->status = in->status; s->generation = in->generation;
        s->peer_count = 0;
    }
    if (s->started) follow_catchup(s, in, now);
    // Save binding (opt-in): say why progress stopped and how to resume; the Multiplayer tab keeps
    // the same line up for as long as the pause lasts. A pause that started and ended unseen is silent.
    // Only while connected: offline nothing is shared anyway, and a pause still on after a link
    // drop is said again when the link returns.
    bool save_paused = in->save_paused && in->status == SST_ONLINE;
    if (save_paused && !s->save_paused) {
        s->save_paused = true;
        snprintf(push(s, SST_NOTICE_SAVE_PAUSED, 0, now)->text, SST_NOTICE_TEXT,
                 "Co-op progress paused: this is not the save file you joined with. "
                 "Load that file again, or disconnect and join again to share with this one.");
    } else if (!save_paused && s->save_paused) {
        s->save_paused = false;
        bool unseen = false;
        for (int i = s->count - 1; i >= 0; i--)
            if (s->notices[i].kind == SST_NOTICE_SAVE_PAUSED && !s->notices[i].shown_ms) { unseen = true; drop_at(s, i); }
        if (!unseen && in->status == SST_ONLINE) snprintf(push(s, SST_NOTICE_SAVE_RESUMED, 0, now)->text, SST_NOTICE_TEXT,
                              "Co-op progress sharing resumed.");
    }
    if (s->drawable)
        for (int i = 0; i < s->count; i++)
            if (!s->notices[i].shown_ms && now >= s->notices[i].hold_until_ms) s->notices[i].shown_ms = now ? now : 1;
}

int sst_notice_visible(const SstNoticeState *s, uint64_t now, SstNotice *out, int max) {
    if (!s->drawable) return 0;
    int n = 0;
    for (int pass = 0; pass < 2; pass++) // problems first, so news never sits on top of an error
        for (int i = 0; i < s->count && n < max; i++) {
            const SstNotice *v = &s->notices[i];
            if (sst_notice_is_problem(v->kind) != !pass) continue;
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
