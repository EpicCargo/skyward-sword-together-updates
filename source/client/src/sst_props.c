#include "sst_props.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static bool same_area(const SstScene *a, const SstScene *b) {
    return !strcmp(a->stage, b->stage) && a->room == b->room && a->layer == b->layer;
}
static size_t stage_length(const SstScene *s) {
    size_t n = 0;
    while (n < SST_STR && s->stage[n]) n++;
    if (!n || n > 7) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s->stage[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '_')) return 0;
    }
    return n;
}
static bool bounded(float f) { return isfinite(f) && fabsf(f) <= 1000000.0f; }
static bool newer(uint32_t a, uint32_t b) { uint32_t d = a - b; return d && d < 0x80000000u; }
static bool fresh(uint64_t at, uint64_t now) { return now >= at && now - at <= SST_PROP_FRESH_MS; }
bool sst_prop_key_equal(const SstPropKey *a, const SstPropKey *b) {
    return a && b && a->placed_id == b->placed_id && a->profile == b->profile &&
        a->params == b->params && a->room == b->room && a->layer == b->layer;
}
bool sst_prop_profile_allowed(uint16_t profile, uint32_t params) {
    if (profile == SST_PROP_PROFILE || profile == SST_PROP_BIG_PROFILE) return true;
    unsigned type = params & 15u;
    return profile == SST_PROP_BARREL_PROFILE && (type == 0 || type == 15) &&
        ((params >> 6) & 3u) >= 2;
}
bool sst_prop_adapter(uint16_t profile, uint32_t params, SstPropAdapter *out) {
    if (!sst_prop_profile_allowed(profile, params)) return false;
    // One conservative envelope for every reviewed class until native throws are measured.
    SstPropAdapter a = {.profile = profile, .hold_reach = 512.0f, .throw_reach = 3000.0f,
                        .throw_speed = 3000.0f};
    if (out) *out = a;
    return true;
}
static bool is_event_phase(SstPropPhase phase) {
    return phase == SST_PROP_THROW || phase == SST_PROP_BREAK || phase == SST_PROP_DROP ||
        phase == SST_PROP_REVOKE;
}
static bool held_phase(SstPropPhase phase) { return phase == SST_PROP_CARRY || phase == SST_PROP_THROW; }
// Shared identity/matrix checks. reach<0 disables the holder-distance bound (settled objects).
static bool shape_valid(const SstProp *p, float reach) {
    if (!p || !stage_length(&p->scene) || !sst_prop_profile_allowed(p->key.profile, p->key.params) ||
        p->key.placed_id == 0xffff || p->key.layer != p->scene.layer ||
        (p->key.room != p->scene.room && p->key.room != 0xff)) return false;
    float source_distance = 0, matrix_distance = 0;
    for (unsigned i = 0; i < 3; i++) {
        if (!bounded(p->origin[i]) || !bounded(p->pos[i]) || !bounded(p->matrix[i * 4 + 3])) return false;
        float d = p->pos[i] - p->origin[i]; source_distance += d * d;
        d = p->pos[i] - p->matrix[i * 4 + 3]; matrix_distance += d * d;
        float norm = 0;
        for (unsigned j = 0; j < 3; j++) {
            float v = p->matrix[i * 4 + j];
            if (!isfinite(v)) return false;
            norm += v * v;
        }
        if (!isfinite(norm) || fabsf(norm - 1) > 0.05f) return false;
        for (unsigned j = 0; j < i; j++) {
            float dot = 0;
            for (unsigned k = 0; k < 3; k++) dot += p->matrix[i * 4 + k] * p->matrix[j * 4 + k];
            if (fabsf(dot) > 0.05f) return false;
        }
    }
    const float *m = p->matrix;
    float det = m[0] * (m[5] * m[10] - m[6] * m[9]) -
                m[1] * (m[4] * m[10] - m[6] * m[8]) + m[2] * (m[4] * m[9] - m[5] * m[8]);
    return isfinite(det) && fabsf(det - 1) <= 0.1f && matrix_distance <= 128.0f * 128.0f &&
        (reach < 0 || source_distance <= reach * reach);
}
static bool extras_zero(const SstProp *p, bool velocity, bool holder) {
    if (!velocity) for (unsigned i = 0; i < 3; i++) if (p->velocity[i] != 0.0f) return false;
    return holder || !p->holder;
}
bool sst_prop_valid(const SstProp *p) {
    if (!p || (p->phase != SST_PROP_CARRY && p->phase != SST_PROP_PLACE)) return false;
    // Legacy layout has no velocity/holder; stray values are ignored by the legacy codec.
    return shape_valid(p, p->phase == SST_PROP_CARRY ? 512.0f : -1.0f);
}
bool sst_prop_event_valid(const SstProp *p) {
    SstPropAdapter a;
    if (!p || (!is_event_phase(p->phase) && p->phase != SST_PROP_PLACE) ||
        !sst_prop_adapter(p->key.profile, p->key.params, &a) ||
        !extras_zero(p, p->phase == SST_PROP_THROW, p->phase == SST_PROP_REVOKE) ||
        (p->phase == SST_PROP_REVOKE && !p->holder)) return false;
    if (p->phase == SST_PROP_THROW) {
        float speed = 0;
        for (unsigned i = 0; i < 3; i++) {
            if (!isfinite(p->velocity[i])) return false;
            speed += p->velocity[i] * p->velocity[i];
        }
        if (!isfinite(speed) || speed > a.throw_speed * a.throw_speed) return false;
        return shape_valid(p, a.throw_reach);
    }
    return shape_valid(p, -1.0f);
}

// Same explicit little-endian primitives as sst_net.c's private Buf/Rd helpers.
typedef struct { uint8_t *p; size_t at; } Writer;
static void put8(Writer *w, uint8_t v) { w->p[w->at++] = v; }
static void put16(Writer *w, uint16_t v) { put8(w, (uint8_t)v); put8(w, (uint8_t)(v >> 8)); }
static void put32(Writer *w, uint32_t v) { put16(w, (uint16_t)v); put16(w, (uint16_t)(v >> 16)); }
static void putf(Writer *w, float f) { uint32_t v; memcpy(&v, &f, 4); put32(w, v); }
typedef struct { const uint8_t *p; size_t size, at; bool bad; } Reader;
static uint8_t get8(Reader *r) {
    if (r->at >= r->size) { r->bad = true; return 0; }
    return r->p[r->at++];
}
static uint16_t get16(Reader *r) { uint16_t v = get8(r); return v | (uint16_t)get8(r) << 8; }
static uint32_t get32(Reader *r) { uint32_t v = get16(r); return v | (uint32_t)get16(r) << 16; }
static float getf(Reader *r) { uint32_t v = get32(r); float f; memcpy(&f, &v, 4); return f; }
static void write_body(Writer *w, const SstProp *p, size_t n) {
    put8(w, (uint8_t)n);
    for (size_t i = 0; i < n; i++) put8(w, (uint8_t)p->scene.stage[i]);
    put8(w, p->scene.room); put8(w, p->scene.layer); put8(w, p->scene.entrance);
    put16(w, p->key.placed_id); put16(w, p->key.profile); put32(w, p->key.params);
    put8(w, p->key.room); put8(w, p->key.layer);
    put32(w, p->sequence); put8(w, (uint8_t)p->phase); put32(w, p->pose_tick);
    for (unsigned i = 0; i < 3; i++) putf(w, p->origin[i]);
    put16(w, (uint16_t)p->yaw);
    for (unsigned i = 0; i < 12; i++) putf(w, p->matrix[i]);
    for (unsigned i = 0; i < 3; i++) putf(w, p->pos[i]);
    for (unsigned i = 0; i < 3; i++) put16(w, (uint16_t)p->rot[i]);
}
// Reads the common body; returns its stage length or0.
static unsigned read_body(Reader *r, SstProp *p) {
    unsigned n = get8(r);
    if (!n || n > 7) return 0;
    for (unsigned i = 0; i < n; i++) {
        p->scene.stage[i] = (char)get8(r);
        if (!p->scene.stage[i]) return 0;
    }
    p->scene.room = get8(r); p->scene.layer = get8(r); p->scene.entrance = get8(r);
    p->key.placed_id = get16(r); p->key.profile = get16(r); p->key.params = get32(r);
    p->key.room = get8(r); p->key.layer = get8(r);
    p->sequence = get32(r); p->phase = (SstPropPhase)get8(r); p->pose_tick = get32(r);
    for (unsigned i = 0; i < 3; i++) p->origin[i] = getf(r);
    p->yaw = (int16_t)get16(r);
    for (unsigned i = 0; i < 12; i++) p->matrix[i] = getf(r);
    for (unsigned i = 0; i < 3; i++) p->pos[i] = getf(r);
    for (unsigned i = 0; i < 3; i++) p->rot[i] = (int16_t)get16(r);
    return r->bad ? 0 : n;
}
size_t sst_prop_encode(const SstProp *p, uint8_t *out, size_t capacity) {
    if (!out || !sst_prop_valid(p)) return 0;
    size_t n = stage_length(&p->scene), need = 103 + n;
    if (capacity < need) return 0;
    Writer w = {.p = out};
    write_body(&w, p, n);
    return w.at;
}
bool sst_prop_decode(const uint8_t *data, size_t size, SstProp *out) {
    if (!data || !out || size < 104 || size > SST_PROP_WIRE_MAX) return false;
    Reader r = {.p = data, .size = size}; SstProp p = {0};
    unsigned n = read_body(&r, &p);
    if (!n || size != 103 + n) return false;
    if (r.bad || r.at != size || !sst_prop_valid(&p)) return false;
    *out = p; return true;
}
static size_t event_tail(SstPropPhase phase) {
    return phase == SST_PROP_THROW ? 12 : phase == SST_PROP_REVOKE ? 2 : 0;
}
size_t sst_prop_event_encode(const SstProp *p, uint8_t *out, size_t capacity) {
    if (!out || !sst_prop_event_valid(p)) return 0;
    size_t n = stage_length(&p->scene), need = 103 + n + event_tail(p->phase);
    if (capacity < need) return 0;
    Writer w = {.p = out};
    write_body(&w, p, n);
    if (p->phase == SST_PROP_THROW) for (unsigned i = 0; i < 3; i++) putf(&w, p->velocity[i]);
    if (p->phase == SST_PROP_REVOKE) put16(&w, p->holder);
    return w.at;
}
bool sst_prop_event_decode(const uint8_t *data, size_t size, SstProp *out) {
    if (!data || !out || size < 104 || size > SST_PROP_EVENT_WIRE_MAX) return false;
    Reader r = {.p = data, .size = size}; SstProp p = {0};
    unsigned n = read_body(&r, &p);
    if (!n || size != 103 + n + event_tail(p.phase)) return false;
    if (p.phase == SST_PROP_THROW) for (unsigned i = 0; i < 3; i++) p.velocity[i] = getf(&r);
    if (p.phase == SST_PROP_REVOKE) p.holder = get16(&r);
    if (r.bad || r.at != size || !sst_prop_event_valid(&p)) return false;
    *out = p; return true;
}
bool sst_prop_flight_position(const SstProp *p, uint64_t now, float gravity, float out[3]) {
    if (!p || !out || p->phase != SST_PROP_THROW || !isfinite(gravity) || fabsf(gravity) > 100000.0f) return false;
    uint64_t at = p->received_ms;
    uint64_t ms = now > at ? now - at : 0;
    if (ms > SST_PROP_PREDICT_MS) ms = SST_PROP_PREDICT_MS;
    float t = (float)ms / 1000.0f;
    for (unsigned i = 0; i < 3; i++) out[i] = p->pos[i] + p->velocity[i] * t;
    out[1] -= 0.5f * gravity * t * t;
    return true;
}

// A destroyed object stays destroyed for this area load even after its breaker departs.
static bool tombstone(const SstPropTrack *t) { return t->has_target && t->target.phase == SST_PROP_BREAK; }
void sst_props_reset(SstPropState *s) { if (s) memset(s, 0, sizeof *s); }
void sst_props_begin(SstPropState *s, const SstScene *scene, uint32_t generation) {
    if (!s) return;
    if (!scene || !stage_length(scene)) { sst_props_reset(s); return; }
    if (!s->initialized || s->generation != generation || !same_area(&s->scene, scene)) {
        sst_props_reset(s); s->initialized = true; s->scene = *scene; s->generation = generation;
        // Normalize ignored trailing stage bytes so exact comparison is independent of padding.
        size_t n = stage_length(scene); memset(s->scene.stage + n, 0, SST_STR - n);
    }
}
bool sst_props_roster(SstPropState *s, const SstPropPresence *live, size_t count) {
    if (!s || !s->initialized || count > SST_MAX_PLAYERS || (count && !live)) return false;
    for (size_t i = 0; i < count; i++) {
        if (!live[i].id) return false;
        for (size_t j = 0; j < i; j++) if (live[i].id == live[j].id) return false;
    }
    bool keep[SST_MAX_PLAYERS] = {0}, mapped[SST_MAX_PLAYERS] = {0};
    for (size_t i = 0; i < count; i++) for (unsigned slot = 0; slot < SST_MAX_PLAYERS; slot++) {
        SstPropPeer *peer = &s->peers[slot];
        if (peer->used && peer->active && peer->id == live[i].id && peer->generation == live[i].generation) {
            keep[slot] = true; mapped[i] = true; break;
        }
    }
    for (unsigned slot = 0; slot < SST_MAX_PLAYERS; slot++) {
        if (keep[slot]) continue;
        SstPropPeer old = s->peers[slot];
        // An unused slot is all zero and owns no watermarks: sst_props_update records a sender only
        // in a used slot, and only reset or this retirement frees one (both clear its watermarks).
        // The prop bridge refreshes the roster twice per actor callback (up to 64 per tick), so the
        // 12+ empty slots of a 4-player room are skipped instead of re-zeroed over all 32 tracks.
        if (!old.used) continue;
        for (unsigned prop = 0; prop < SST_PROPS; prop++) {
            SstPropTrack *track = &s->props[prop];
            track->senders[slot] = (SstPropSequence){0};
            if (old.used && track->has_target && track->target.from == old.id &&
                track->owner_generation == old.generation && !tombstone(track)) track->has_target = false;
        }
        s->peers[slot] = (SstPropPeer){0};
    }
    for (size_t i = 0; i < count; i++) {
        if (mapped[i]) continue;
        for (unsigned slot = 0; slot < SST_MAX_PLAYERS; slot++) if (!s->peers[slot].used) {
            s->peers[slot] = (SstPropPeer){.used = true, .active = true,
                .id = live[i].id, .generation = live[i].generation};
            break;
        }
    }
    // Retired slots have lost their targets and sender watermarks above. A
    // targetless key with no surviving replay evidence no longer owns capacity.
    for (unsigned prop = 0; prop < SST_PROPS; prop++) {
        SstPropTrack *track = &s->props[prop];
        if (!track->used || track->has_target) continue;
        bool evidence = false;
        for (unsigned slot = 0; slot < SST_MAX_PLAYERS; slot++) {
            if (track->senders[slot].seen) { evidence = true; break; }
        }
        if (!evidence) memset(track, 0, sizeof *track);
    }
    s->roster_bound = true;
    return true;
}
static int peer_slot(SstPropState *s, uint16_t sender, uint32_t generation) {
    if (s->roster_bound) {
        for (unsigned i = 0; i < SST_MAX_PLAYERS; i++) {
            const SstPropPeer *peer = &s->peers[i];
            if (peer->used && peer->active && peer->id == sender && peer->generation == generation) return (int)i;
        }
        return -1;
    }
    int empty = -1;
    for (unsigned i = 0; i < SST_MAX_PLAYERS; i++) {
        SstPropPeer *p = &s->peers[i];
        if (!p->used) { if (empty < 0) empty = (int)i; continue; }
        if (p->id != sender) continue;
        if (p->generation == generation) return p->active ? (int)i : -1;
        if (!newer(generation, p->generation)) return -1;
        // A returning ID has a new stream; all targets/watermarks from its old incarnation end.
        for (unsigned j = 0; j < SST_PROPS; j++) {
            SstPropTrack *t = &s->props[j];
            t->senders[i] = (SstPropSequence){0};
            if (t->has_target && t->target.from == sender && !tombstone(t)) t->has_target = false;
        }
        p->generation = generation; p->active = true; return (int)i;
    }
    if (empty >= 0) s->peers[empty] = (SstPropPeer){.used = true, .active = true, .id = sender, .generation = generation};
    return empty;
}
static SstPropTrack *find_track(SstPropState *s, const SstPropKey *key, SstPropTrack **empty) {
    for (unsigned i = 0; i < SST_PROPS; i++) {
        if (!s->props[i].used) { if (empty && !*empty) *empty = &s->props[i]; continue; }
        if (sst_prop_key_equal(&s->props[i].target.key, key)) return &s->props[i];
    }
    return NULL;
}
static bool in_area(const SstPropState *s, const SstProp *p) {
    SstScene area = p->scene;
    size_t n = stage_length(&area); memset(area.stage + n, 0, SST_STR - n);
    return same_area(&s->scene, &area);
}
static bool active_hold(const SstPropTrack *t, uint64_t now) {
    if (!t->has_target || !held_phase(t->target.phase) || !fresh(t->received_ms, now)) return false;
    return t->target.phase != SST_PROP_THROW ||
        (now >= t->thrown_ms && now - t->thrown_ms <= SST_PROP_FLIGHT_MAX_MS);
}
bool sst_props_update(SstPropState *s, uint16_t sender, uint32_t source_generation,
                      const SstProp *p, uint64_t now) {
    if (!s || !s->initialized || !sender || !p || p->phase == SST_PROP_REVOKE ||
        !(p->phase == SST_PROP_CARRY || p->phase == SST_PROP_PLACE ? sst_prop_valid(p) : sst_prop_event_valid(p)) ||
        (p->received_ms && (!fresh(p->received_ms, now)))) return false;
    if (!in_area(s, p)) return false;
    int peer = peer_slot(s, sender, source_generation);
    if (peer < 0) return false;
    SstPropTrack *empty = NULL, *t = find_track(s, &p->key, &empty);
    if (t && tombstone(t)) return false; // nothing revives a broken object before reload
    if (!t) {
        // DROP restores something this receiver saw held; with no target there is nothing to do.
        if (p->phase == SST_PROP_DROP || !empty) return false; // never evict settled data
        t = empty; t->used = true; t->target.key = p->key;
    }
    SstPropSequence *seq = &t->senders[peer];
    if (seq->seen && !newer(p->sequence, seq->sequence)) return false;
    // Keep rejected contenders' watermarks too, so an old conflicting packet cannot later win.
    *seq = (SstPropSequence){.seen = true, .sequence = p->sequence};
    bool owner = t->has_target && t->target.from == sender;
    if (t->has_target && !owner) {
        bool active = active_hold(t, now);
        bool settled = t->target.phase == SST_PROP_PLACE || t->target.phase == SST_PROP_DROP;
        switch (p->phase) {
        case SST_PROP_PLACE:
            if (settled || fresh(t->received_ms, now)) return false;
            break;
        case SST_PROP_CARRY: // lowest fresh carrier wins; nobody lifts an object in flight
            if (active && (t->target.phase == SST_PROP_THROW || t->target.from < sender)) return false;
            break;
        case SST_PROP_THROW: case SST_PROP_BREAK:
            if (active) return false;
            break;
        default: return false; // DROP only from the current holder
        }
    }
    if (p->phase == SST_PROP_DROP && !(owner && held_phase(t->target.phase))) return false;
    uint64_t received = p->received_ms ? p->received_ms : now;
    if (p->phase == SST_PROP_THROW && !(owner && t->target.phase == SST_PROP_THROW)) t->thrown_ms = received;
    t->target = *p; t->target.from = sender; t->owner_generation = source_generation;
    t->target.presence_generation = source_generation;
    t->target.received_ms = received;
    t->received_ms = received; t->has_target = true;
    return true;
}
static const SstPropTrack *lookup(const SstPropState *s, const SstPropKey *key) {
    if (!s || !s->initialized || !key) return NULL;
    for (unsigned i = 0; i < SST_PROPS; i++) {
        const SstPropTrack *t = &s->props[i];
        if (t->used && t->has_target && sst_prop_key_equal(&t->target.key, key)) return t;
    }
    return NULL;
}
bool sst_props_get(const SstPropState *s, const SstPropKey *key, uint64_t now, SstProp *out) {
    const SstPropTrack *t = lookup(s, key);
    if (!t || !out) return false;
    if (t->target.phase != SST_PROP_CARRY && t->target.phase != SST_PROP_PLACE) return false;
    if (t->target.phase == SST_PROP_CARRY && !fresh(t->received_ms, now)) return false;
    *out = t->target; return true;
}
bool sst_props_get_any(const SstPropState *s, const SstPropKey *key, uint64_t now, SstProp *out) {
    const SstPropTrack *t = lookup(s, key);
    if (!t || !out) return false;
    if (held_phase(t->target.phase) && !active_hold(t, now)) return false;
    *out = t->target; return true;
}
bool sst_props_snapshot(SstPropState *s, const SstProp *p, uint64_t now) {
    if (!s || !s->initialized || !p || (p->phase != SST_PROP_PLACE && p->phase != SST_PROP_BREAK) ||
        !sst_prop_event_valid(p) || !in_area(s, p)) return false;
    SstPropTrack *empty = NULL, *t = find_track(s, &p->key, &empty);
    if (t && t->has_target) {
        if (tombstone(t) || active_hold(t, now) || p->phase == SST_PROP_PLACE) return false;
    } else if (!t) {
        if (!empty) return false;
        t = empty; t->used = true;
    }
    // Sender watermarks stay: a snapshot is host state, never a peer stream position.
    t->target = *p; t->target.from = 0; t->target.presence_generation = 0;
    t->target.received_ms = now; t->owner_generation = 0;
    t->received_ms = now; t->has_target = true;
    return true;
}
void sst_props_forget(SstPropState *s, uint16_t sender, uint32_t generation) {
    if (!s || !sender) return;
    for (unsigned i = 0; i < SST_MAX_PLAYERS; i++) {
        SstPropPeer *p = &s->peers[i];
        if (!p->used || p->id != sender || p->generation != generation) continue;
        p->active = false;
        for (unsigned j = 0; j < SST_PROPS; j++)
            if (s->props[j].has_target && s->props[j].target.from == sender && !tombstone(&s->props[j]))
                s->props[j].has_target = false;
        return;
    }
}

// ---- Sender-side ledger ----
static SstScene normal_area(const SstScene *scene) {
    SstScene a = {0};
    size_t n = stage_length(scene);
    if (n) { memcpy(a.stage, scene->stage, n); a.room = scene->room; a.layer = scene->layer; }
    return a; // entrance and padding are not area identity
}
void sst_prop_local_reset(SstPropLocal *l) { if (l) memset(l, 0, sizeof *l); }
static SstPropLocalTrack *local_track(SstPropLocal *l, const SstPropKey *key, SstPropLocalTrack **empty) {
    for (unsigned i = 0; i < SST_PROP_LOCAL; i++) {
        SstPropLocalTrack *t = &l->tracks[i];
        if (!t->used) { if (empty && !*empty) *empty = t; continue; }
        if (sst_prop_key_equal(&t->key, key)) return t;
    }
    return NULL;
}
bool sst_prop_local_outgoing(SstPropLocal *l, const SstProp *p) {
    if (!l || !p || p->phase == SST_PROP_REVOKE || !stage_length(&p->scene)) return false;
    SstScene area = normal_area(&p->scene);
    // A different area without leave(): earlier streams cannot follow the player.
    if (!l->initialized || !same_area(&l->scene, &area)) {
        sst_prop_local_reset(l); l->initialized = true; l->scene = area;
    }
    SstPropLocalTrack *empty = NULL, *t = local_track(l, &p->key, &empty);
    if (t && t->revoked) {
        // CARRY/THROW: native release is pending. PLACE/DROP/BREAK: the loser's putdown must
        // not move/destroy the winner's object; it also ends the revoked acquisition.
        if (!held_phase(p->phase)) memset(t, 0, sizeof *t);
        return false;
    }
    if (!t) {
        if (!held_phase(p->phase)) return true; // settled/destroyed and untracked: nothing to record
        if (!empty) return true; // fail open: legacy behavior, just untracked
        t = empty; *t = (SstPropLocalTrack){.used = true, .key = p->key, .acquired = p->sequence};
    }
    t->last = *p;
    if (!held_phase(p->phase)) memset(t, 0, sizeof *t); // settled/destroyed: nothing to drop later
    return true;
}
bool sst_prop_local_revoke(SstPropLocal *l, const SstProp *r, uint16_t mine) {
    if (!l || !l->initialized || !r || r->phase != SST_PROP_REVOKE || !r->holder || r->holder == mine ||
        !sst_prop_event_valid(r)) return false;
    SstScene area = normal_area(&r->scene);
    if (!same_area(&l->scene, &area)) return false;
    SstPropLocalTrack *t = local_track(l, &r->key, NULL);
    if (!t || t->revoked || !held_phase(t->last.phase)) return false;
    // Only the acquisition the host saw: an older acquisition's revoke cannot cancel a new lift.
    if (newer(t->acquired, r->sequence)) return false;
    t->revoked = true;
    return true;
}
bool sst_prop_local_yield(SstPropLocal *l, const SstProp *refused, const SstProp *active, uint16_t mine) {
    if (!l || !l->initialized || !refused || !active || !held_phase(refused->phase) ||
        !sst_prop_key_equal(&refused->key, &active->key) || active->from == mine) return false;
    // A teammate's live hold, or the object broken (by a teammate, or the host's snapshot).
    if (!(active->phase == SST_PROP_BREAK || (active->from && held_phase(active->phase)))) return false;
    SstPropLocalTrack *t = local_track(l, &refused->key, NULL);
    if (!t || t->revoked || !held_phase(t->last.phase)) return false;
    // A claim older than this sample (accepted here before the teammate's hold or the break) yields.
    // A fresh lift yields only to a teammate's live CARRY (taken out of their hands; with the lower
    // ID the host would revoke it): refused by a THROW in flight or a BREAK it is just refused, and
    // after a flight it starts once the flight has landed.
    if (!newer(refused->sequence, t->acquired) && active->phase != SST_PROP_CARRY) return false;
    t->revoked = true;
    return true;
}
// DROP for a held, unrevoked track: its last allowed sample (holder's in-hand pose), next sequence.
static bool local_drop(const SstPropLocalTrack *t, SstProp *out) {
    if (!t->used || t->revoked || !held_phase(t->last.phase)) return false;
    SstProp d = t->last;
    d.phase = SST_PROP_DROP; d.sequence = t->last.sequence + 1;
    memset(d.velocity, 0, sizeof d.velocity); d.holder = 0;
    if (!sst_prop_event_valid(&d)) return false;
    *out = d;
    return true;
}
size_t sst_prop_local_leave(SstPropLocal *l, const SstScene *next, SstProp *drops, size_t capacity) {
    if (!l) return 0;
    bool has_next = next && stage_length(next);
    SstScene area = has_next ? normal_area(next) : (SstScene){0};
    if (l->initialized && has_next && same_area(&l->scene, &area)) return 0; // nothing leaves
    size_t count = 0;
    for (unsigned i = 0; l->initialized && drops && i < SST_PROP_LOCAL && count < capacity; i++)
        if (local_drop(&l->tracks[i], &drops[count])) count++;
    sst_prop_local_reset(l);
    if (has_next) { l->initialized = true; l->scene = area; }
    return count;
}

size_t sst_prop_local_release(SstPropLocal *l, SstProp *drops, size_t capacity) {
    if (!l || !l->initialized || !drops) return 0;
    size_t count = 0;
    for (unsigned i = 0; i < SST_PROP_LOCAL && count < capacity; i++) {
        SstPropLocalTrack *t = &l->tracks[i];
        if (local_drop(t, &drops[count])) { count++; memset(t, 0, sizeof *t); }
    }
    return count;
}
bool sst_prop_defeat_step(SstPropDefeat *d, bool readable, uint16_t health, uint16_t max_health) {
    // 0/0 is how sst_game_read_local reports an unreadable or implausible FileMgr: not a defeat.
    if (!d || !readable || !max_health) return false;
    if (health) { d->defeated = false; return false; }
    if (d->defeated) return false;
    d->defeated = true;
    return true;
}
bool sst_prop_defeat_allows(const SstPropDefeat *d, SstPropPhase phase) {
    return !(d && d->defeated && held_phase(phase));
}

// ---- Host arbitration ----
static bool same_team(const char *a, const char *b) { return !strncmp(a, b, SST_STR); }
void sst_prop_arbiter_reset(SstPropArbiter *a) { if (a) memset(a, 0, sizeof *a); }
static SstPropHold *hold_find(SstPropArbiter *a, const char *team, const SstScene *area,
                              const SstPropKey *key, SstPropHold **empty) {
    for (unsigned i = 0; i < SST_PROP_HOLDS; i++) {
        SstPropHold *h = &a->holds[i];
        if (!h->used) { if (empty && !*empty) *empty = h; continue; }
        if (same_team(h->team, team) && same_area(&h->scene, area) && sst_prop_key_equal(&h->key, key)) return h;
    }
    return NULL;
}
static SstPropHold *hold_new(SstPropHold *h, const char *team, const SstScene *area, const SstPropKey *key) {
    *h = (SstPropHold){.used = true, .scene = *area, .key = *key};
    snprintf(h->team, sizeof h->team, "%s", team);
    return h;
}
static SstProp revoke_of(const SstProp *lost, uint16_t winner) {
    SstProp r = *lost;
    r.phase = SST_PROP_REVOKE; r.holder = winner;
    memset(r.velocity, 0, sizeof r.velocity);
    r.from = 0; r.presence_generation = 0; r.received_ms = 0;
    return r;
}
SstPropVerdict sst_prop_arbitrate(SstPropArbiter *a, const char *team, uint16_t from,
                                  const SstProp *p, uint64_t now) {
    SstPropVerdict v = {0};
    if (!a || !team || !from || !p || p->phase == SST_PROP_REVOKE ||
        !(p->phase == SST_PROP_CARRY || p->phase == SST_PROP_PLACE ? sst_prop_valid(p) : sst_prop_event_valid(p)))
        return v;
    SstScene area = normal_area(&p->scene);
    SstPropHold *empty = NULL, *h = hold_find(a, team, &area, &p->key, &empty);
    if (h && h->broken) return v; // destroyed: drop duplicates and stale streams
    bool active = h && h->holder && fresh(h->last_ms, now);
    if (held_phase(p->phase)) {
        if (active && h->holder != from) {
            uint16_t q = h->holder;
            if (p->phase == SST_PROP_CARRY && h->last.phase == SST_PROP_CARRY && from < q &&
                now >= h->acquired_ms && now - h->acquired_ms <= SST_PROP_CONTEST_MS) {
                // Near-simultaneous lift: lowest ID wins, exactly as receivers already resolve it.
                v.revoke = true; v.revoke_to = q; v.revoke_event = revoke_of(&h->last, from);
                h->holder = from; h->last = *p; h->last_ms = now; h->revoked = 0;
                v.forward = true;
                return v;
            }
            if (h->revoked != from || now < h->revoked_ms || now - h->revoked_ms >= SST_PROP_REVOKE_MS) {
                v.revoke = true; v.revoke_to = from; v.revoke_event = revoke_of(p, q);
                h->revoked = from; h->revoked_ms = now;
            }
            return v; // suppressed: other players only ever see the winner
        }
        if (!h) {
            if (!empty) { v.forward = true; return v; } // fail open: legacy receiver rule applies
            h = hold_new(empty, team, &area, &p->key);
        }
        if (!active) { h->acquired_ms = now; h->revoked = 0; }
        h->holder = from; h->last = *p; h->last_ms = now;
        v.forward = true;
        return v;
    }
    // PLACE / DROP / BREAK
    if (active && h->holder != from) return v; // the holder's object cannot be moved/destroyed
    bool was_holder = h && h->holder == from;
    if (h) h->holder = 0;
    if (p->phase == SST_PROP_PLACE || p->phase == SST_PROP_BREAK) {
        if (!h) {
            if (!empty) { v.forward = true; return v; }
            h = hold_new(empty, team, &area, &p->key);
        }
        // A bystander's periodic announcement of an older resting place must not replace the
        // settled placement the last holder produced (receivers reject it the same way).
        if (p->phase == SST_PROP_PLACE && h->has_settled && !was_holder && h->placer != from) {
            v.forward = true; return v;
        }
        h->placer = from;
        h->settled = *p; h->has_settled = true;
        h->settled.from = 0; h->settled.presence_generation = 0; h->settled.received_ms = 0;
        memset(h->settled.velocity, 0, sizeof h->settled.velocity); h->settled.holder = 0;
        if (p->phase == SST_PROP_BREAK) h->broken = true;
    } else if (h && !h->has_settled) memset(h, 0, sizeof *h); // DROP: object back at native home
    v.forward = true; // DROP keeps any previous settled placement as the area's authority
    return v;
}
void sst_prop_arbiter_release(SstPropArbiter *a, uint16_t id) {
    if (!a || !id) return;
    for (unsigned i = 0; i < SST_PROP_HOLDS; i++) {
        SstPropHold *h = &a->holds[i];
        if (!h->used) continue;
        if (h->holder == id) h->holder = 0;
        if (h->revoked == id) h->revoked = 0;
        if (!h->holder && !h->has_settled) memset(h, 0, sizeof *h);
    }
}
void sst_prop_arbiter_prune(SstPropArbiter *a, const SstPropSeat *occupied, size_t count) {
    if (!a || (count && !occupied)) return;
    for (unsigned i = 0; i < SST_PROP_HOLDS; i++) {
        SstPropHold *h = &a->holds[i];
        if (!h->used) continue;
        bool found = false;
        for (size_t j = 0; j < count && !found; j++) {
            SstScene area = normal_area(&occupied[j].scene);
            found = same_team(h->team, occupied[j].team) && same_area(&h->scene, &area);
        }
        if (!found) memset(h, 0, sizeof *h);
    }
}
void sst_prop_arbiter_snapshots(const SstPropArbiter *a, const char *team, const SstScene *scene,
                                void (*fn)(const SstProp *, void *), void *user) {
    if (!a || !team || !scene || !fn || !stage_length(scene)) return;
    SstScene area = normal_area(scene);
    for (unsigned i = 0; i < SST_PROP_HOLDS; i++) {
        const SstPropHold *h = &a->holds[i];
        if (h->used && h->has_settled && same_team(h->team, team) && same_area(&h->scene, &area))
            fn(&h->settled, user);
    }
}
