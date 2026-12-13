#include "sst_enemy_anim.h"
#include <math.h>
#include <stdatomic.h>
#include <string.h>

static atomic_bool enabled = true;
void sst_anim_configure(bool v) { atomic_store(&enabled, v); }
bool sst_anim_enabled(void) { return atomic_load(&enabled); }

static bool stage_ok(const char *stage) {
    size_t n = strnlen(stage, SST_STR);
    if (!n || n > 7 || (stage[0] != 'D' && stage[0] != 'F') || sst_world_boss_stage(stage)) return false;
    for (size_t i = 0; i < n; i++) {
        char c = stage[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    return true;
}
static bool frame_fields_ok(uint32_t clip, float frame, float length) {
    if (!isfinite(frame) || !isfinite(length)) return false;
    if (!clip) return frame == 0 && length == 0;
    return length > 0 && length <= SST_ANIM_MAX_FRAME && frame >= 0 && frame <= length;
}
bool sst_anim_valid(const SstEnemyAnim *a) {
    if (!a || !stage_ok(a->scene.stage) || !sst_world_enemy_profile(a->profile) ||
        (uint16_t)(a->key >> 16) != a->profile || (uint16_t)a->key == 0xffff || a->mode > 4 ||
        !frame_fields_ok(a->clip, a->frame, a->length) || !isfinite(a->speed) ||
        fabsf(a->speed) > SST_ANIM_MAX_SPEED || (!a->clip && a->speed != 0) || !isfinite(a->rate) ||
        (a->rate != 0 && (!a->clip || a->rate < SST_ANIM_RATE_MIN || a->rate > SST_ANIM_RATE_MAX))) return false;
    return true;
}
bool sst_anim_native_valid(const SstAnimNative *n) {
    return n && n->mode <= 4 && frame_fields_ok(n->clip, n->frame, n->length);
}

// ---- Wire codec (little endian) ------------------------------------------------------------
static void w8(uint8_t **p, uint8_t v) { *(*p)++ = v; }
static void w16(uint8_t **p, uint16_t v) { w8(p, (uint8_t)v); w8(p, (uint8_t)(v >> 8)); }
static void w32(uint8_t **p, uint32_t v) { w16(p, (uint16_t)v); w16(p, (uint16_t)(v >> 16)); }
static void wf(uint8_t **p, float f) { uint32_t v; memcpy(&v, &f, 4); w32(p, v); }
static uint16_t r16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t r32(const uint8_t *p) { return (uint32_t)r16(p) | (uint32_t)r16(p + 2) << 16; }
static float rf(const uint8_t *p) { uint32_t v = r32(p); float f; memcpy(&f, &v, 4); return f; }

size_t sst_anim_encode(const SstEnemyAnim *a, uint8_t *out, size_t cap) {
    if (!sst_anim_valid(a) || !out) return 0;
    size_t n = strnlen(a->scene.stage, SST_STR), need = 1 + n + 2 + SST_ANIM_WIRE_SUFFIX;
    if (cap < need) return 0;
    uint8_t *p = out;
    w8(&p, (uint8_t)n); memcpy(p, a->scene.stage, n); p += n;
    w8(&p, a->scene.room); w8(&p, a->scene.layer);
    w32(&p, (uint32_t)a->key); w32(&p, (uint32_t)(a->key >> 32));
    w32(&p, a->sequence); w16(&p, a->profile);
    w32(&p, a->state); w8(&p, a->state_serial);
    w32(&p, a->clip); w8(&p, a->clip_serial); w8(&p, a->mode);
    wf(&p, a->frame); wf(&p, a->length); wf(&p, a->speed); wf(&p, a->rate);
    return (size_t)(p - out);
}
bool sst_anim_decode(const uint8_t *b, size_t n, SstEnemyAnim *out) {
    if (!b || !out || n < 1) return false;
    size_t len = b[0];
    if (!len || len > 7 || n != 1 + len + 2 + SST_ANIM_WIRE_SUFFIX || memchr(b + 1, 0, len)) return false;
    SstEnemyAnim a = {0};
    memcpy(a.scene.stage, b + 1, len);
    const uint8_t *p = b + 1 + len;
    a.scene.room = p[0]; a.scene.layer = p[1]; p += 2;
    a.key = r32(p) | (uint64_t)r32(p + 4) << 32; p += 8;
    a.sequence = r32(p); p += 4; a.profile = r16(p); p += 2;
    a.state = r32(p); p += 4; a.state_serial = *p++;
    a.clip = r32(p); p += 4; a.clip_serial = *p++; a.mode = *p++;
    a.frame = rf(p); a.length = rf(p + 4); a.speed = rf(p + 8); a.rate = rf(p + 12);
    if (!sst_anim_valid(&a)) return false;
    *out = a;
    return true;
}

// ---- Frame arithmetic ----------------------------------------------------------------------
static bool looping(uint8_t mode) { return !(mode & 1); }
float sst_anim_frame_error(float target, float native, float length, bool loop) {
    float d = target - native;
    if (loop && length > 0) d = remainderf(d, length);
    return d;
}
static float wrap_or_clamp(float f, float length, uint8_t mode) {
    if (!(length > 0)) return 0;
    if (looping(mode)) {
        f = fmodf(f, length);
        if (f < 0) f += length;
        return f >= length ? 0 : f;
    }
    float hi = length >= 1 ? length - 1 : 0; // native one-shots stop at end-1 (or start when reversed)
    return f < 0 ? 0 : f > hi ? hi : f;
}
float sst_anim_predict(const SstEnemyAnim *a, uint64_t age_ms) {
    if (!a || !a->clip) return 0;
    if (age_ms > SST_ANIM_EXTRAP_MS) age_ms = SST_ANIM_EXTRAP_MS;
    float f = a->frame + a->speed * (float)age_ms / 1000.0f;
    // A one-shot sample may legitimately sit exactly on its end; keep it there.
    if (!looping(a->mode) && age_ms == 0) return a->frame;
    return wrap_or_clamp(f, a->length, a->mode);
}

// ---- Lookup hints ---------------------------------------------------------------------------
// A used entry's key is unique in actors[]: source() and sst_anim_observe() create an entry only
// when no used entry has the key, and nothing else creates or re-keys entries (begin/reset wipe
// them all). So the entry a verified hint points at is the one the first-match scans below would
// find; a miss (absent, stale or evicted hint) scans as before. Same scheme as sst_enemy_motion.c.
#define HINT_PROBES 4u
static unsigned hint_bucket(uint64_t key) { return (unsigned)((key * 0x9e3779b97f4a7c15ull) >> 54) & (SST_ANIM_HINTS - 1); }
#define ANIM_HINTS(prefix, State)                                                                   \
    static int prefix##_hinted(const State *s, uint64_t key) {                                      \
        unsigned b = hint_bucket(key);                                                              \
        for (unsigned p = 0; p < HINT_PROBES; p++) {                                                \
            unsigned h = s->hint[(b + p) & (SST_ANIM_HINTS - 1)];                                   \
            if (h && h <= SST_ENEMIES && s->actors[h - 1].used && s->actors[h - 1].key == key) return (int)h - 1; \
        }                                                                                           \
        return -1;                                                                                  \
    }                                                                                               \
    static void prefix##_remember(State *s, uint64_t key, unsigned index) {                         \
        unsigned b = hint_bucket(key), victim = b;                                                  \
        for (unsigned p = 0; p < HINT_PROBES; p++) {                                                \
            unsigned at = (b + p) & (SST_ANIM_HINTS - 1), h = s->hint[at];                          \
            if (h == index + 1) return;                                                             \
            if (!h || h > SST_ENEMIES || !s->actors[h - 1].used) { victim = at; break; }            \
        }                                                                                           \
        s->hint[victim] = (uint16_t)(index + 1);                                                    \
    }
ANIM_HINTS(tx, SstAnimSender)
ANIM_HINTS(rx, SstAnimState)

// ---- Owner side ----------------------------------------------------------------------------
void sst_anim_sender_begin(SstAnimSender *s, const SstScene *scene, uint32_t load) {
    if (!s) return;
    if (!scene) { memset(s, 0, sizeof *s); return; }
    if (s->load != load || !sst_world_same_area(&s->scene, scene)) {
        memset(s, 0, sizeof *s); s->scene = *scene; s->load = load;
    }
}
void sst_anim_sender_pause(SstAnimSender *s) {
    if (!s) return;
    for (unsigned i = 0; i < SST_ENEMIES; i++) {
        SstAnimSource *a = &s->actors[i];
        a->has_prev = a->has_speed = a->speed_pending = false;
        a->speed = 0; a->prev_ms = a->sent_ms = 0; a->prev = (SstAnimNative){0};
    }
}
static SstAnimSource *source(SstAnimSender *s, uint64_t key, uint32_t instance, uint16_t profile) {
    SstAnimSource *slot = NULL;
    int known = tx_hinted(s, key);
    if (known >= 0) slot = &s->actors[known];
    else
        for (unsigned i = 0; i < SST_ENEMIES; i++) {
            SstAnimSource *a = &s->actors[i];
            if (a->used && a->key == key) { slot = a; break; }
            if (!a->used && !slot) slot = a;
        }
    if (slot) tx_remember(s, key, (unsigned)(slot - s->actors));
    if (slot && (!slot->used || slot->instance != instance || slot->profile != profile))
        *slot = (SstAnimSource){.used = true, .key = key, .instance = instance, .profile = profile};
    return slot;
}
static bool restarted(const SstAnimNative *prev, const SstAnimNative *n) {
    if (looping(n->mode)) return false;  // a loop wrapping is not a restart
    if (n->mode & 2) return n->frame > prev->frame + 1.0f; // reversed one-shot runs backwards
    return n->frame + 1.0f < prev->frame;
}
bool sst_anim_sender_observe(SstAnimSender *s, uint64_t key, uint32_t instance, uint16_t profile,
                             const SstAnimNative *native, uint64_t now, SstEnemyAnim *out) {
    if (!s || !native || !out || !s->scene.stage[0] || !sst_world_enemy_profile(profile) ||
        !sst_anim_native_valid(native)) return false;
    SstAnimSource *a = source(s, key, instance, profile);
    if (!a) return false;
    SstAnimNative n = *native;
    bool state_changed = !a->has_prev || a->prev.state != n.state;
    bool clip_changed = !a->has_prev || a->prev.clip != n.clip || a->prev.mode != n.mode ||
                        (n.clip && restarted(&a->prev, &n));
    bool rate_changed = a->has_prev && !clip_changed && n.clip && fabsf(n.rate - a->prev.rate) > 1e-4f;
    // Not observed for a while (this client was a follower, or the game hitched): the frame delta
    // spans the gap and is not a playback speed. Measure again; change detection above still holds.
    bool gap = a->has_prev && now > a->prev_ms && now - a->prev_ms > SST_ANIM_OBSERVE_GAP_MS;
    if (state_changed && a->has_prev) a->state_serial++;
    if (clip_changed || gap) {
        if (clip_changed && a->has_prev) a->clip_serial++;
        a->has_speed = false; a->speed = 0; a->speed_pending = true; // a new clip may play at another rate
    } else if (n.clip && now > a->prev_ms) {
        float delta = sst_anim_frame_error(n.frame, a->prev.frame, n.length, looping(n.mode));
        float raw = delta * 1000.0f / (float)(now - a->prev_ms);
        if (isfinite(raw) && fabsf(raw) <= SST_ANIM_MAX_SPEED) {
            a->speed = a->has_speed ? a->speed * 0.75f + raw * 0.25f : raw;
            a->has_speed = true;
        }
    }
    a->prev = n; a->prev_ms = now; a->has_prev = true;
    bool due = !a->sent_ms || now - a->sent_ms >= SST_ANIM_REFRESH_MS;
    bool speed_ready = a->speed_pending && a->has_speed; // first measured rate of a new clip
    bool recent = a->sent_ms && now - a->sent_ms < SST_ANIM_MIN_GAP_MS;
    if (!(state_changed || clip_changed || due || ((speed_ready || rate_changed) && !recent))) return false;
    SstEnemyAnim m = {.scene = s->scene, .key = key, .sequence = a->sequence + 1, .profile = profile,
                      .state = n.state, .clip = n.clip, .state_serial = a->state_serial,
                      .clip_serial = a->clip_serial, .mode = n.mode};
    if (n.clip) {
        m.frame = n.frame; m.length = n.length; m.speed = a->has_speed ? a->speed : 0;
        // Unreadable or unusual native rates go out as 0 (unknown) instead of invalidating the packet.
        m.rate = isfinite(n.rate) && n.rate >= SST_ANIM_RATE_MIN && n.rate <= SST_ANIM_RATE_MAX ? n.rate : 0;
    }
    if (!sst_anim_valid(&m)) return false;
    a->sequence++; a->sent_ms = now ? now : 1;
    if (a->has_speed) a->speed_pending = false;
    *out = m;
    return true;
}

// ---- Follower side -------------------------------------------------------------------------
static uint64_t age(uint64_t t, uint64_t now) { return t >= now ? 0 : now - t; }
static bool live(uint64_t t, uint64_t now) {
    return t && (t <= now ? now - t <= SST_ANIM_TIMEOUT_MS : t - now <= SST_ANIM_FUTURE_MS);
}
void sst_anim_begin_at(SstAnimState *s, const SstScene *scene, uint32_t load, uint16_t owner, uint64_t now) {
    if (!s) return;
    SstAnimPolicy policy = s->policy; unsigned latency = s->latency_ms;
    if (!scene) { memset(s, 0, sizeof *s); s->policy = policy; s->latency_ms = latency; return; }
    if (s->load != load || !sst_world_same_area(&s->scene, scene)) {
        memset(s, 0, sizeof *s);
        s->policy = policy; s->latency_ms = latency; s->scene = *scene; s->load = load; s->owner = owner; s->owner_since_ms = now;
        return;
    }
    if (s->owner != owner) {
        s->previous_owner = s->owner; s->owner = owner; s->owner_since_ms = now;
    }
}
void sst_anim_observe(SstAnimState *s, uint64_t key, uint32_t instance, uint16_t profile) {
    if (!s || !sst_world_enemy_profile(profile)) return;
    SstAnimTrack *slot = NULL;
    int known = rx_hinted(s, key);
    if (known >= 0) slot = &s->actors[known];
    else
        for (unsigned i = 0; i < SST_ENEMIES; i++) {
            SstAnimTrack *a = &s->actors[i];
            if (a->used && a->key == key) { slot = a; break; }
            if (!a->used && !slot) slot = a;
        }
    if (slot) rx_remember(s, key, (unsigned)(slot - s->actors));
    if (slot && (!slot->used || slot->instance != instance || slot->profile != profile))
        *slot = (SstAnimTrack){.used = true, .key = key, .instance = instance, .profile = profile};
}
static bool reject(SstAnimState *s) { s->rejected++; return false; }
bool sst_anim_receive(SstAnimState *s, const SstEnemyAnim *m, uint64_t now) {
    if (!s || !m) return false;
    if (!s->owner || !m->from || !sst_world_same_area(&s->scene, &m->scene) || !sst_anim_valid(m) ||
        !live(m->received_ms, now)) return reject(s);
    bool handoff = m->from != s->owner;
    if (handoff && (m->from != s->previous_owner || age(s->owner_since_ms, now) > SST_ANIM_HANDOFF_MS))
        return reject(s);
    int known = rx_hinted(s, m->key);
    for (unsigned i = known >= 0 ? (unsigned)known : 0; i < SST_ENEMIES; i++) {
        SstAnimTrack *a = &s->actors[i];
        if (!a->used || a->key != m->key || a->profile != m->profile) {
            if (known >= 0) break; // the only track with this key
            continue;
        }
        if (handoff && (!a->has_target || a->target.from != m->from)) return reject(s);
        bool same = a->has_target && a->target.from == m->from;
        if (same && a->presence_generation != m->presence_generation) {
            if ((int32_t)(m->presence_generation - a->presence_generation) < 0) return reject(s);
            same = false; // reconnect: a new serial namespace
        }
        // Sequences restart when the owner alone reloads or its actor respawns; a follower that
        // stayed keeps its track. Order only within a live stream (TCP never replays old frames).
        if (same && live(a->target.received_ms, now) && (int32_t)(m->sequence - a->target.sequence) <= 0)
            return reject(s);
        bool state_new = !a->has_target || a->target.state != m->state ||
                         (same && a->target.state_serial != m->state_serial);
        if (state_new) a->state_since_ms = now;
        if (!same) { a->has_applied_clip = false; a->has_applied_state = false; }
        a->target = *m; a->presence_generation = m->presence_generation; a->has_target = true;
        s->accepted++;
        return true;
    }
    return reject(s);
}
// The elected owner, or the previous one while its in-flight samples may still arrive.
static bool source_current(const SstAnimState *s, uint16_t from, uint64_t now) {
    return from == s->owner ||
        (from == s->previous_owner && age(s->owner_since_ms, now) <= SST_ANIM_HANDOFF_MS);
}
// A one-shot at rest on its last frame (first frame when reversed).
static bool finished(const SstEnemyAnim *t) {
    if (looping(t->mode)) return false;
    return t->mode & 2 ? t->frame <= 0 : t->frame >= (t->length >= 1 ? t->length - 1 : 0);
}
static SstAnimCommand clip_command(SstAnimState *s, SstAnimTrack *a, const SstAnimNative *n,
                                   uint64_t now, SstAnimCommand c) {
    const SstEnemyAnim *t = &a->target;
    if (!t->clip || !n->clip) { c.action = SST_ANIM_KEEP; return c; }
    unsigned latency = s->latency_ms < SST_ANIM_LATENCY_MAX_MS ? s->latency_ms : SST_ANIM_LATENCY_MAX_MS;
    float predicted = sst_anim_predict(t, age(t->received_ms, now) + latency);
    if (n->clip != t->clip) {
        bool repeat = a->has_applied_clip && a->applied_clip == t->clip &&
                      a->applied_clip_serial == t->clip_serial && now - a->applied_clip_ms < SST_ANIM_SWITCH_COOLDOWN_MS;
        if (s->policy == SST_ANIM_POLICY_FRAMES || s->policy == SST_ANIM_POLICY_LOOPS || repeat) {
            c.action = SST_ANIM_KEEP; return c;
        }
        a->has_applied_clip = true; a->applied_clip = t->clip; a->applied_clip_serial = t->clip_serial;
        a->applied_clip_ms = now; s->clip_switches++;
        c.action = SST_ANIM_SET_CLIP; c.frame = predicted; c.blend = SST_ANIM_BLEND_FRAMES;
        return c;
    }
    // Same clip. A new owner serial of the same clip is a restart: rephase without a blend.
    bool restart = !a->has_applied_clip || a->applied_clip != t->clip || a->applied_clip_serial != t->clip_serial;
    // Agreement is not a forced switch: leave the switch cooldown clock alone (0 = none pending).
    if (restart) {
        a->has_applied_clip = true; a->applied_clip = t->clip; a->applied_clip_serial = t->clip_serial; a->applied_clip_ms = 0;
        a->correcting = false; a->has_frame_cmd = false;
    }
    // LOOPS policy: a one-shot (attack, damage) is left entirely to the local AI.
    if (s->policy == SST_ANIM_POLICY_LOOPS && !looping(t->mode)) {
        s->oneshot_skips++; a->correcting = false; c.action = SST_ANIM_KEEP; c.frame = n->frame; return c;
    }
    // A finished owner one-shot is no phase reference: the follower's own run of the clip plays out.
    if (finished(t)) { a->correcting = false; c.action = SST_ANIM_KEEP; c.frame = n->frame; return c; }
    float length = t->length > 0 ? t->length : n->length;
    float err = sst_anim_frame_error(predicted, n->frame, length, looping(t->mode));
    float mag = fabsf(err);
    // Hysteresis (level-based on this tick's error, so a write the bridge skipped changes nothing):
    // start correcting above the dead zone, stop once inside the release band.
    if (mag <= SST_ANIM_FRAME_RELEASE || (!a->correcting && mag <= SST_ANIM_FRAME_DEADZONE)) {
        a->correcting = false; c.action = SST_ANIM_KEEP; c.frame = n->frame; return c;
    }
    float f;
    if (mag <= SST_ANIM_FRAME_SNAP) {
        c.action = SST_ANIM_NUDGE;
        float step = err * SST_ANIM_FRAME_PULL; // a fraction of the error: no overshoot
        if (step > SST_ANIM_FRAME_STEP_MAX) step = SST_ANIM_FRAME_STEP_MAX;
        if (step < -SST_ANIM_FRAME_STEP_MAX) step = -SST_ANIM_FRAME_STEP_MAX;
        f = n->frame + step;
        f = looping(t->mode) ? wrap_or_clamp(f, length, t->mode) : f < 0 ? 0 : f > length ? length : f;
    } else {
        c.action = SST_ANIM_SET_FRAME; f = predicted;
    }
    // Do not propose the same frame again within SST_ANIM_FRAME_REPEAT_MS for one owner clip instance
    // (a frozen owner frame would otherwise be rewritten every tick against a native that keeps
    // playing); after that it may be proposed once more, so a frozen owner still bounds the drift.
    float w = wrap_or_clamp(f, length, t->mode);
    if (a->has_frame_cmd && now - a->frame_cmd_ms < SST_ANIM_FRAME_REPEAT_MS && fabsf(sst_anim_frame_error(w, a->frame_cmd, length, looping(t->mode))) < SST_ANIM_FRAME_EPSILON) {
        a->correcting = true; c.action = SST_ANIM_KEEP; c.frame = n->frame; return c; // still outside the band
    }
    a->has_frame_cmd = true; a->frame_cmd = w; a->frame_cmd_ms = now; a->correcting = true;
    if (c.action == SST_ANIM_SET_FRAME) s->frame_snaps++; else s->frame_nudges++;
    c.frame = f;
    return c;
}
SstAnimCommand sst_anim_steer(SstAnimState *s, uint64_t key, uint32_t instance,
                              const SstAnimNative *native, uint64_t now) {
    SstAnimCommand c = {.action = SST_ANIM_NONE};
    if (!s || !s->owner || !sst_anim_native_valid(native)) return c;
    int known = rx_hinted(s, key);
    for (unsigned i = known >= 0 ? (unsigned)known : 0; i < SST_ENEMIES; i++) {
        SstAnimTrack *a = &s->actors[i];
        if (!a->used || a->key != key || a->instance != instance || !a->has_target ||
            !live(a->target.received_ms, now) || !source_current(s, a->target.from, now)) {
            if (known >= 0) break; // the only track with this key
            continue;
        }
        const SstEnemyAnim *t = &a->target;
        c.state = t->state; c.clip = t->clip; c.mode = t->mode; c.speed = t->speed; c.frame = native->frame;
        if (s->policy == SST_ANIM_POLICY_STATES && t->state && native->state && native->state != t->state) {
            // Let the native state transition set its own clip; never force a clip across states.
            c.action = SST_ANIM_KEEP;
            if (age(a->state_since_ms, now) < SST_ANIM_STATE_HOLD_MS) return c;
            bool repeat = a->has_applied_state && a->applied_state == t->state &&
                          a->applied_state_serial == t->state_serial && now - a->applied_state_ms < SST_ANIM_STATE_COOLDOWN_MS;
            if (repeat) return c;
            a->has_applied_state = true; a->applied_state = t->state; a->applied_state_serial = t->state_serial;
            a->applied_state_ms = now; s->state_changes++;
            c.change_state = true;
            return c;
        }
        return clip_command(s, a, native, now, c);
    }
    return c;
}

// ---- Engine bridge helpers -----------------------------------------------------------------
static bool ident(const char *s, size_t n) {
    if (!n) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    return true;
}
// Rows live in sst_enemy_anim_layouts.inc (evidence required per row).
static const SstAnimLayout layouts[] = {
#define SST_ANIM_LAYOUT(p, w, sid, own, cls, ev) {p, w, sid, own, cls, ev},
#include "sst_enemy_anim_layouts.inc"
#undef SST_ANIM_LAYOUT
};
#define LAYOUTS (sizeof layouts / sizeof layouts[0])
static bool offset_ok(uint32_t off) { return off && !(off & 7) && off < SST_ANIM_ACTOR_SPAN; }
bool sst_anim_layout_valid(const SstAnimLayout *l) {
    if (!l || !sst_world_enemy_profile(l->profile) || sst_world_boss_profile(l->profile) ||
        !offset_ok(l->wrapper) || !offset_ok(l->state_id) || !offset_ok(l->state_owner) ||
        l->state_owner < SST_ANIM_MGR_OWNER ||
        l->state_id - l->state_owner != SST_ANIM_MGR_STATE - SST_ANIM_MGR_OWNER) return false;
    // The bridge reads the wrapper through the anmChr_c mode word; that range must not overlap the
    // state manager (mgr .. mpStateID + 8).
    uint32_t w0 = l->wrapper, w1 = l->wrapper + SST_ANIM_WRAP_ANM + SST_ANIM_REC_MODE + 4; // as anim_read checks
    uint32_t m0 = l->state_owner - SST_ANIM_MGR_OWNER, m1 = l->state_id + 8;
    if (w0 < m1 && m0 < w1) return false;
    if (!l->state_class || !l->evidence || !l->evidence[0]) return false;
    size_t n = strnlen(l->state_class, 64);
    return n >= 5 && n < 64 && ident(l->state_class, n) && !memcmp(l->state_class, "dAc", 3) &&
           !memcmp(l->state_class + n - 2, "_c", 2);
}
unsigned sst_anim_layout_count(void) { return (unsigned)LAYOUTS; }
const SstAnimLayout *sst_anim_layout_at(unsigned i) { return i < LAYOUTS ? &layouts[i] : NULL; }
static bool duplicate(unsigned i) {
    for (unsigned j = 0; j < i; j++) if (layouts[j].profile == layouts[i].profile) return true;
    return false;
}
unsigned sst_anim_layout_problems(void) {
    unsigned bad = 0;
    for (unsigned i = 0; i < LAYOUTS; i++) bad += !sst_anim_layout_valid(&layouts[i]) || duplicate(i);
    return bad;
}
// The bridge asks once per actor per tick; the rows are const, so each row's verdict is computed
// once (0 = not yet, 1 = valid, 2 = invalid). Racing first calls store the same value.
static _Atomic unsigned char layout_verdict[LAYOUTS + 1];
const SstAnimLayout *sst_anim_layout(uint16_t profile) {
    // The first row for a profile decides; an invalid row disables the profile instead of falling
    // through to a later duplicate.
    for (unsigned i = 0; i < LAYOUTS; i++)
        if (layouts[i].profile == profile) {
            unsigned char v = atomic_load_explicit(&layout_verdict[i], memory_order_relaxed);
            if (!v) {
                v = sst_anim_layout_valid(&layouts[i]) ? 1 : 2;
                atomic_store_explicit(&layout_verdict[i], v, memory_order_relaxed);
            }
            return v == 1 ? &layouts[i] : NULL;
        }
    return NULL;
}
bool sst_anim_state_name_ok(const char *name, const char *cls) {
    if (!name || !cls) return false;
    static const char sep[] = "::StateID_";
    size_t c = strnlen(cls, 64), n = strnlen(name, 96), s = sizeof sep - 1;
    if (c >= 64 || n >= 96 || !ident(cls, c) || n <= c + s || memcmp(name, cls, c) || memcmp(name + c, sep, s))
        return false;
    return ident(name + c + s, n - c - s);
}
#define CLIP_SPAN 0x40000000ull // a resource archive is far smaller; larger offsets are not provable
uint32_t sst_anim_clip_ref(uint64_t chr0, uint64_t anm_file, uint64_t mdl_file) {
    if (anm_file && chr0 > anm_file && chr0 - anm_file < CLIP_SPAN) return (uint32_t)(chr0 - anm_file);
    if (mdl_file && chr0 > mdl_file && chr0 - mdl_file < CLIP_SPAN) return 0x80000000u | (uint32_t)(chr0 - mdl_file);
    return 0;
}
bool sst_anim_policy_parse(const char *t, SstAnimPolicy *out) {
    SstAnimPolicy p;
    if (!t || !*t || !strcmp(t, "frames")) p = SST_ANIM_POLICY_FRAMES;
    else if (!strcmp(t, "loops")) p = SST_ANIM_POLICY_LOOPS;
    else if (!strcmp(t, "clips")) p = SST_ANIM_POLICY_CLIPS;
    else if (!strcmp(t, "states")) p = SST_ANIM_POLICY_STATES;
    else return false;
    if (out) *out = p;
    return true;
}
bool sst_anim_frame_to_write(const SstAnimCommand *c, const SstAnimNative *n, float *out) {
    if (!c || !n || !out || (c->action != SST_ANIM_NUDGE && c->action != SST_ANIM_SET_FRAME) ||
        !sst_anim_native_valid(n) || !n->clip || c->clip != n->clip || c->mode != n->mode ||
        !isfinite(c->frame) || !(n->length > 0)) return false;
    float f = wrap_or_clamp(c->frame, n->length, n->mode);
    if (!isfinite(f) || f < 0 || f > n->length) return false;
    if (fabsf(sst_anim_frame_error(f, n->frame, n->length, looping(n->mode))) < SST_ANIM_FRAME_EPSILON) return false;
    *out = f;
    return true;
}
bool sst_anim_rate_to_write(SstAnimState *s, uint64_t key, uint32_t instance, const SstAnimCommand *c,
                            const SstAnimNative *n, float native_rate, uint64_t now, float *out) {
    if (!s || !c || !n || !out || !s->owner || !sst_anim_native_valid(n) || !n->clip ||
        (c->action != SST_ANIM_KEEP && c->action != SST_ANIM_NUDGE && c->action != SST_ANIM_SET_FRAME) ||
        c->clip != n->clip || c->mode != n->mode || !looping(n->mode) || !isfinite(native_rate) ||
        !(native_rate > 0)) return false;
    int known = rx_hinted(s, key);
    for (unsigned i = known >= 0 ? (unsigned)known : 0; i < SST_ENEMIES; i++) {
        SstAnimTrack *a = &s->actors[i];
        if (!a->used || a->key != key || a->instance != instance || !a->has_target ||
            !live(a->target.received_ms, now) || a->target.clip != n->clip) {
            if (known >= 0) break; // the only track with this key
            continue;
        }
        const SstEnemyAnim *t = &a->target;
        if (a->rate_clip != t->clip || a->rate_clip_serial != t->clip_serial) { // new owner clip instance
            a->rate_clip = t->clip; a->rate_clip_serial = t->clip_serial;
            a->has_applied_rate = false; a->rate_hold_until_ms = now + SST_ANIM_RATE_SETTLE_MS;
        }
        if (a->has_applied_rate && fabsf(native_rate - a->applied_rate) > 1e-4f) {
            // Native AI set its own rate (state entry, setAnm): do not fight it every tick.
            a->has_applied_rate = false; a->rate_hold_until_ms = now + SST_ANIM_RATE_HOLD_MS;
            s->rate_overrides++;
            return false;
        }
        if (now < a->rate_hold_until_ms) return false;
        // The owner's native rate is what we mirror; wall-clock speed depends on the owner's fps.
        float want = t->rate > 0 ? t->rate : t->speed / SST_ANIM_RATE_FPS;
        if (!isfinite(want) || want < SST_ANIM_RATE_MIN || want > SST_ANIM_RATE_MAX) return false;
        if (fabsf(want - native_rate) <= SST_ANIM_RATE_DEADBAND) return false;
        if (a->has_applied_rate && now - a->applied_rate_ms < SST_ANIM_RATE_COOLDOWN_MS) return false;
        a->has_applied_rate = true; a->applied_rate = want; a->applied_rate_ms = now;
        s->rate_writes++;
        *out = want;
        return true;
    }
    return false;
}
void sst_anim_rate_unapply(SstAnimState *s, uint64_t key, uint32_t instance, uint64_t now) {
    if (!s) return;
    int known = rx_hinted(s, key);
    for (unsigned i = known >= 0 ? (unsigned)known : 0; i < SST_ENEMIES; i++) {
        SstAnimTrack *a = &s->actors[i];
        if (!a->used || a->key != key || a->instance != instance || !a->has_applied_rate) {
            if (known >= 0) break; // the only track with this key
            continue;
        }
        a->has_applied_rate = false; a->rate_hold_until_ms = now + SST_ANIM_RATE_HOLD_MS;
        if (s->rate_writes) s->rate_writes--;
        return;
    }
}

void sst_anim_rate_forget(SstAnimState *s) {
    if (!s) return;
    for (unsigned i = 0; i < SST_ENEMIES; i++) {
        SstAnimTrack *a = &s->actors[i];
        a->has_applied_rate = false; a->applied_rate = 0; a->applied_rate_ms = 0;
        a->rate_clip = 0; a->rate_clip_serial = 0; a->rate_hold_until_ms = 0;
    }
}

void sst_anim_reset(SstAnimSender *tx, SstAnimState *rx) {
    sst_anim_sender_pause(tx);
    if (!rx) return;
    SstAnimPolicy p = rx->policy;
    memset(rx, 0, sizeof *rx);
    rx->policy = p;
}
