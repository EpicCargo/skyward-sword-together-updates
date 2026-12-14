// SPDX-License-Identifier: MIT
// Enemy animation/action-state sync (ENEMY_ANIM 0x35): wire codec, owner change detection,
// follower ordering/ownership and steering policy, plus a two-client playout simulation.
// Pure: no game, no sockets.
#include "../src/sst_enemy_anim.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

static const SstScene area = {"D100", 2, 0, 0};
#define PROFILE 0x16d
#define KEY ((uint64_t)7 << 32 | (uint64_t)PROFILE << 16 | 42)
#define INSTANCE 9001u
#define IDLE 0x1000u
#define ATTACK 0x2000u
#define WALK 0x3000u
#define S_WAIT 0x51u
#define S_ATTACK 0x52u

static SstEnemyAnim sample(void) {
    return (SstEnemyAnim){.scene = area, .key = KEY, .sequence = 1, .profile = PROFILE, .from = 2,
                          .state = S_WAIT, .clip = IDLE, .state_serial = 3, .clip_serial = 9, .mode = 0,
                          .frame = 12.5f, .length = 60, .speed = 30, .presence_generation = 1};
}

static void test_codec(void) {
    SstEnemyAnim a = sample(), b;
    uint8_t buf[SST_ANIM_WIRE_MAX + 8];
    size_t n = sst_anim_encode(&a, buf, sizeof buf);
    CHECK(n == 1 + 4 + 2 + SST_ANIM_WIRE_SUFFIX && n <= SST_ANIM_WIRE_MAX && SST_ANIM_WIRE_MAX + 2 <= 512);
    CHECK(sst_anim_decode(buf, n, &b));
    CHECK(!strcmp(b.scene.stage, "D100") && b.scene.room == 2 && b.scene.layer == 0 && b.key == KEY);
    CHECK(b.sequence == 1 && b.profile == PROFILE && b.state == S_WAIT && b.clip == IDLE);
    CHECK(b.state_serial == 3 && b.clip_serial == 9 && b.mode == 0);
    CHECK(b.frame == 12.5f && b.length == 60 && b.speed == 30);
    CHECK(b.from == 0 && b.received_ms == 0 && b.presence_generation == 0); // local-only fields
    // Byte layout shared with relay.js: offsets after stage/room/layer.
    const uint8_t *d = buf + 1 + 4 + 2;
    CHECK(d[12] == (PROFILE & 0xff) && d[13] == PROFILE >> 8 && d[2] == (PROFILE & 0xff));
    CHECK(d[18] == 3 && d[23] == 9 && d[24] == 0);
    float f; memcpy(&f, d + 25, 4); CHECK(f == 12.5f);
    memcpy(&f, d + 29, 4); CHECK(f == 60);
    memcpy(&f, d + 33, 4); CHECK(f == 30);
    memcpy(&f, d + 37, 4); CHECK(f == 0 && b.rate == 0);                  // native rate unknown
    a.rate = 1.07f; n = sst_anim_encode(&a, buf, sizeof buf);
    CHECK(sst_anim_decode(buf, n, &b) && b.rate == 1.07f);
    memcpy(&f, d + 37, 4); CHECK(f == 1.07f);
    a.rate = 0;
    // Exact length only: truncated or extended bodies are ignored.
    CHECK(!sst_anim_decode(buf, n - 1, &b) && !sst_anim_decode(buf, n + 1, &b) && !sst_anim_decode(buf, 0, &b));
    CHECK(!sst_anim_encode(&a, buf, n - 1));
    uint8_t bad[sizeof buf]; memcpy(bad, buf, n); bad[2] = 0; CHECK(!sst_anim_decode(bad, n, &b)); // NUL in stage
    memcpy(bad, buf, n); bad[0] = 0; CHECK(!sst_anim_decode(bad, n, &b));
    memcpy(bad, buf, n); bad[7 + 24] = 5; CHECK(!sst_anim_decode(bad, n, &b)); // play mode
    // Semantic validation.
    SstEnemyAnim v;
    v = a; strcpy(v.scene.stage, "B100"); CHECK(!sst_anim_valid(&v));   // boss arena
    v = a; strcpy(v.scene.stage, "F403"); CHECK(!sst_anim_valid(&v));
    v = a; strcpy(v.scene.stage, "S000"); CHECK(!sst_anim_valid(&v));   // sky/other prefixes
    v = a; strcpy(v.scene.stage, "D1-0"); CHECK(!sst_anim_valid(&v));
    v = a; strcpy(v.scene.stage, "D1000000"); CHECK(!sst_anim_valid(&v));
    v = a; v.profile = 0x1f0; CHECK(!sst_anim_valid(&v));               // not a regular enemy
    v = a; v.key = (uint64_t)7 << 32 | (uint64_t)0x16e << 16 | 42; CHECK(!sst_anim_valid(&v));
    v = a; v.key = (uint64_t)PROFILE << 16 | 0xffff; CHECK(!sst_anim_valid(&v));
    v = a; v.frame = NAN; CHECK(!sst_anim_valid(&v));
    v = a; v.frame = 61; CHECK(!sst_anim_valid(&v));
    v = a; v.frame = -1; CHECK(!sst_anim_valid(&v));
    v = a; v.length = 0; CHECK(!sst_anim_valid(&v));
    v = a; v.length = INFINITY; CHECK(!sst_anim_valid(&v));
    v = a; v.speed = 601; CHECK(!sst_anim_valid(&v));
    v = a; v.speed = NAN; CHECK(!sst_anim_valid(&v));
    v = a; v.clip = 0; CHECK(!sst_anim_valid(&v));                     // unknown clip carries no frame
    v.frame = v.length = v.speed = 0; CHECK(sst_anim_valid(&v));
    v = a; v.state = 0; CHECK(sst_anim_valid(&v));                     // unknown state is allowed
    v = a; v.speed = -45; v.mode = 2; CHECK(sst_anim_valid(&v));       // reversed clips
    // Native rate: 0 (unknown) or SST_ANIM_RATE_MIN..MAX, and only with a known clip.
    v = a; v.rate = SST_ANIM_RATE_MIN; CHECK(sst_anim_valid(&v));
    v = a; v.rate = SST_ANIM_RATE_MAX; CHECK(sst_anim_valid(&v));
    v = a; v.rate = 0.2f; CHECK(!sst_anim_valid(&v));
    v = a; v.rate = 4.5f; CHECK(!sst_anim_valid(&v));
    v = a; v.rate = -1; CHECK(!sst_anim_valid(&v));
    v = a; v.rate = NAN; CHECK(!sst_anim_valid(&v));
    v = a; v.rate = INFINITY; CHECK(!sst_anim_valid(&v));
    v = a; v.clip = 0; v.frame = v.length = v.speed = 0; v.rate = 1; CHECK(!sst_anim_valid(&v));
}

static void test_predict(void) {
    SstEnemyAnim a = sample(); // loop, 60 frames, 30 fps from frame 12.5
    CHECK(fabsf(sst_anim_predict(&a, 0) - 12.5f) < 1e-4f);
    CHECK(fabsf(sst_anim_predict(&a, 100) - 15.5f) < 1e-3f);
    a.frame = 58; CHECK(fabsf(sst_anim_predict(&a, 200) - 4) < 1e-3f);   // loop wraps
    CHECK(fabsf(sst_anim_predict(&a, 10000) - sst_anim_predict(&a, SST_ANIM_EXTRAP_MS)) < 1e-4f);
    a.mode = 1; a.length = 30; a.frame = 25; // one-shot clamps at end-1
    CHECK(fabsf(sst_anim_predict(&a, 300) - 29) < 1e-4f);
    a.frame = 30; CHECK(sst_anim_predict(&a, 0) == 30);
    a.mode = 3; a.speed = -30; a.frame = 2; CHECK(sst_anim_predict(&a, 300) == 0); // reverse one-shot
    a.clip = 0; CHECK(sst_anim_predict(&a, 50) == 0);
    // One lost 250 ms refresh plus latency (560 ms) is still a sample steer() accepts: the prediction
    // must keep running, not stop at an earlier cap and pull the follower behind the owner.
    a = sample(); a.frame = 0;
    CHECK(fabsf(sst_anim_predict(&a, 2 * SST_ANIM_REFRESH_MS + 60) - 16.8f) < 1e-3f);
    CHECK(SST_ANIM_EXTRAP_MS >= SST_ANIM_TIMEOUT_MS + SST_ANIM_LATENCY_MAX_MS);
    CHECK(fabsf(sst_anim_frame_error(1, 59, 60, true) - 2) < 1e-4f);
    CHECK(fabsf(sst_anim_frame_error(59, 1, 60, true) + 2) < 1e-4f);
    CHECK(fabsf(sst_anim_frame_error(1, 59, 60, false) + 58) < 1e-4f);
}

static SstAnimSender sender;
static bool owner_tick(const SstAnimNative *n, uint64_t now, SstEnemyAnim *out) {
    return sst_anim_sender_observe(&sender, KEY, INSTANCE, PROFILE, n, now, out);
}
static void test_sender(void) {
    memset(&sender, 0, sizeof sender);
    SstEnemyAnim out = {0};
    SstAnimNative n = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = 0, .length = 60};
    CHECK(!owner_tick(&n, 1000, &out));                // not begun: no area
    sst_anim_sender_begin(&sender, &area, 1);
    CHECK(owner_tick(&n, 1000, &out) && out.sequence == 1 && out.speed == 0);
    uint8_t first_state = out.state_serial, first_clip = out.clip_serial;
    n.frame = 1; CHECK(owner_tick(&n, 1033, &out)); // first measured rate goes out at once
    CHECK(out.sequence == 2 && fabsf(out.speed - 30.3f) < 0.5f);
    unsigned sent = 0; uint64_t t = 1033;
    for (; t + 33 < 1033 + SST_ANIM_REFRESH_MS; t += 33) { n.frame = fmodf(n.frame + 1, 60); sent += owner_tick(&n, t + 33, &out); }
    CHECK(sent == 0);                                  // unchanged: wait for the refresh
    n.frame = fmodf(n.frame + 1, 60); CHECK(owner_tick(&n, 1033 + 264, &out) && out.sequence == 3);
    CHECK(out.state_serial == first_state && out.clip_serial == first_clip && fabsf(out.speed - 30.3f) < 0.6f);
    // Loop wrap: neither a restart nor a speed glitch.
    uint64_t now = 1033 + 264;
    n.frame = 59.5f; owner_tick(&n, now += 16, &out);
    n.frame = 0.5f; bool s = owner_tick(&n, now += 33, &out);
    CHECK(!s || out.clip_serial == first_clip);
    // State change: immediate, serial advances; clip unchanged.
    n.state = S_ATTACK; CHECK(owner_tick(&n, now += 33, &out) && out.state_serial == (uint8_t)(first_state + 1));
    CHECK(out.clip_serial == first_clip);
    // Clip change: immediate with speed 0, then the first measured speed right after.
    n.clip = ATTACK; n.mode = 1; n.length = 30; n.frame = 0;
    CHECK(owner_tick(&n, now += 33, &out) && out.clip == ATTACK && out.clip_serial == (uint8_t)(first_clip + 1) && out.speed == 0);
    n.frame = 2; CHECK(owner_tick(&n, now += 33, &out) && out.speed > 50 && out.speed < 70);
    n.frame = 4; CHECK(!owner_tick(&n, now += 33, &out));
    // One-shot restart of the same clip (attack twice) is a new clip serial.
    uint8_t before = out.clip_serial;
    n.frame = 0; CHECK(owner_tick(&n, now += 33, &out) && out.clip_serial == (uint8_t)(before + 1));
    // A finished one-shot holding its end is not a restart.
    n.frame = 29; owner_tick(&n, now += 33, &out); before = out.clip_serial;
    n.frame = 29; owner_tick(&n, now += 300, &out); CHECK(out.clip_serial == before);
    // Unknown clip is sent canonically; invalid native data is never sent.
    n.clip = 0; n.frame = 0; n.length = 0; CHECK(owner_tick(&n, now += 33, &out) && out.clip == 0 && out.frame == 0);
    SstAnimNative bad = n; bad.clip = WALK; bad.length = 10; bad.frame = 11; CHECK(!owner_tick(&bad, now += 33, &out));
    bad.frame = NAN; CHECK(!owner_tick(&bad, now += 33, &out));
    // A respawned actor (new instance) restarts sequence and serials.
    n = (SstAnimNative){.state = S_WAIT, .clip = IDLE, .length = 60};
    CHECK(sst_anim_sender_observe(&sender, KEY, INSTANCE + 1, PROFILE, &n, now += 33, &out) && out.sequence == 1);
    CHECK(!sst_anim_sender_observe(&sender, KEY, INSTANCE + 1, 0x1f0, &n, now += 300, &out)); // not an enemy
    // New area wipes sources.
    SstScene other = area; other.room = 3;
    sst_anim_sender_begin(&sender, &other, 1);
    CHECK(owner_tick(&n, now += 1, &out) && out.sequence == 1 && out.scene.room == 3);
}

static SstAnimState follower;
static SstEnemyAnim arriving(uint16_t from, uint32_t seq, uint64_t at) {
    SstEnemyAnim a = sample(); a.from = from; a.sequence = seq; a.received_ms = at; return a;
}
static void fresh(uint16_t owner, uint64_t now, SstAnimPolicy policy) {
    memset(&follower, 0, sizeof follower);
    follower.policy = policy;
    sst_anim_begin_at(&follower, &area, 1, owner, now);
    sst_anim_observe(&follower, KEY, INSTANCE, PROFILE);
}
static void test_receive(void) {
    fresh(2, 1000, SST_ANIM_POLICY_STATES);
    CHECK(follower.policy == SST_ANIM_POLICY_STATES);
    SstEnemyAnim a = arriving(2, 5, 1000);
    CHECK(sst_anim_receive(&follower, &a, 1000));
    a = arriving(2, 5, 1010); CHECK(!sst_anim_receive(&follower, &a, 1010));  // duplicate
    a = arriving(2, 4, 1010); CHECK(!sst_anim_receive(&follower, &a, 1010));  // older
    a = arriving(3, 6, 1010); CHECK(!sst_anim_receive(&follower, &a, 1010));  // not the owner
    a = arriving(2, 6, 300); CHECK(!sst_anim_receive(&follower, &a, 1010));   // stale
    a = arriving(2, 6, 1010); a.scene.room = 3; CHECK(!sst_anim_receive(&follower, &a, 1010));
    a = arriving(2, 6, 1010); a.key ^= 1; CHECK(!sst_anim_receive(&follower, &a, 1010)); // unknown actor
    a = arriving(2, 6, 1010); CHECK(sst_anim_receive(&follower, &a, 1010));
    // Reconnect: lower sequence with a newer presence generation is a new stream.
    a = arriving(2, 1, 1020); a.presence_generation = 2; CHECK(sst_anim_receive(&follower, &a, 1020));
    a = arriving(2, 50, 1030); a.presence_generation = 1; CHECK(!sst_anim_receive(&follower, &a, 1030));
    // Handoff: the previous owner may finish in-flight samples for a short grace only.
    sst_anim_begin_at(&follower, &area, 1, 3, 1100);
    a = arriving(2, 2, 1100); a.presence_generation = 2; CHECK(sst_anim_receive(&follower, &a, 1100));
    a = arriving(2, 3, 1600); a.presence_generation = 2; CHECK(!sst_anim_receive(&follower, &a, 1600));
    a = arriving(3, 1, 1600); CHECK(sst_anim_receive(&follower, &a, 1600));
    // Owner change keeps tracks; a new load wipes them, but keeps the configured policy.
    CHECK(follower.actors[0].has_target);
    sst_anim_begin_at(&follower, &area, 2, 3, 1700);
    CHECK(!follower.actors[0].used && follower.policy == SST_ANIM_POLICY_STATES);
    // No owner: nothing is accepted.
    fresh(0, 1000, SST_ANIM_POLICY_CLIPS);
    a = arriving(2, 1, 1000); CHECK(!sst_anim_receive(&follower, &a, 1000));
}

static SstAnimCommand steer(const SstAnimNative *n, uint64_t now) {
    return sst_anim_steer(&follower, KEY, INSTANCE, n, now);
}
static void test_steer(void) {
    fresh(2, 1000, SST_ANIM_POLICY_CLIPS);
    SstAnimNative n = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = 12.5f, .length = 60};
    CHECK(steer(&n, 1000).action == SST_ANIM_NONE);   // no owner data yet: native untouched
    SstEnemyAnim a = arriving(2, 1, 1000);
    sst_anim_receive(&follower, &a, 1000);
    SstAnimCommand c = steer(&n, 1000);
    CHECK(c.action == SST_ANIM_KEEP && !c.change_state);
    n.frame = 14.5f; c = steer(&n, 1000);              // 2 frames ahead: gentle pull back
    CHECK(c.action == SST_ANIM_NUDGE && c.frame < 14.5f && c.frame > 12.5f);
    n.frame = 40; c = steer(&n, 1000);
    CHECK(c.action == SST_ANIM_SET_FRAME && fabsf(c.frame - 12.5f) < 1e-3f);
    n.frame = 12.5f; c = steer(&n, 1100);              // owner advanced 3 frames meanwhile
    CHECK(c.action == SST_ANIM_NUDGE && c.frame > 12.5f);
    // Loop seam: native 59.5 vs owner 0.5 is a 1-frame error, not 59.
    a = arriving(2, 2, 1200); a.frame = 0.5f; sst_anim_receive(&follower, &a, 1200);
    n.frame = 59.5f; c = steer(&n, 1200);              // still correcting (hysteresis), across the seam
    CHECK(c.action == SST_ANIM_NUDGE && fabsf(sst_anim_frame_error(c.frame, 59.5f, 60, true)) < 1.0f);
    n.frame = 0.3f; CHECK(steer(&n, 1200).action == SST_ANIM_KEEP);   // inside the release band
    // Different clip: forced once, then a cooldown while native AI disagrees.
    a = arriving(2, 3, 1300); a.clip = ATTACK; a.mode = 1; a.length = 30; a.frame = 3; a.speed = 30; a.clip_serial = 10;
    sst_anim_receive(&follower, &a, 1300);
    n.frame = 20; c = steer(&n, 1310);
    CHECK(c.action == SST_ANIM_SET_CLIP && c.clip == ATTACK && c.mode == 1 && c.blend > 0 && fabsf(c.frame - 3.3f) < 0.01f);
    CHECK(steer(&n, 1340).action == SST_ANIM_KEEP);                       // native refused: no thrash
    CHECK(steer(&n, 1310 + SST_ANIM_SWITCH_COOLDOWN_MS).action == SST_ANIM_SET_CLIP); // retry later
    // Once native plays the owner clip, frames converge.
    SstAnimNative m = {.state = S_WAIT, .clip = ATTACK, .mode = 1, .frame = 3.3f, .length = 30};
    CHECK(steer(&m, 1310).action == SST_ANIM_KEEP);
    // Owner restarts the same one-shot (new serial): rephase without a clip blend.
    a = arriving(2, 4, 1700); a.clip = ATTACK; a.mode = 1; a.length = 30; a.frame = 0; a.speed = 30; a.clip_serial = 11;
    sst_anim_receive(&follower, &a, 1700);
    m.frame = 29; c = steer(&m, 1700);
    CHECK(c.action == SST_ANIM_SET_FRAME && c.frame == 0);
    // FRAMES policy never changes clips.
    follower.policy = SST_ANIM_POLICY_FRAMES;
    CHECK(steer(&n, 2000).action == SST_ANIM_KEEP);
    // Timeout: stop steering, native continues alone.
    CHECK(steer(&m, 1700 + SST_ANIM_TIMEOUT_MS + 1).action == SST_ANIM_NONE);
    // Unknown owner clip: keep native.
    follower.policy = SST_ANIM_POLICY_CLIPS;
    a = arriving(2, 5, 3000); a.clip = 0; a.frame = a.length = a.speed = 0; sst_anim_receive(&follower, &a, 3000);
    CHECK(steer(&n, 3000).action == SST_ANIM_KEEP);
    // Wrong instance (respawned actor) is never steered by the old track.
    CHECK(sst_anim_steer(&follower, KEY, INSTANCE + 1, &n, 3000).action == SST_ANIM_NONE);
    SstAnimNative invalid = n; invalid.frame = NAN; CHECK(steer(&invalid, 3000).action == SST_ANIM_NONE);
}

static void test_states(void) {
    fresh(2, 1000, SST_ANIM_POLICY_STATES);
    SstEnemyAnim a = arriving(2, 1, 1000); a.state = S_ATTACK; a.clip = ATTACK; a.mode = 1; a.length = 30; a.frame = 0; a.speed = 30;
    sst_anim_receive(&follower, &a, 1000);
    SstAnimNative n = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = 5, .length = 60};
    SstAnimCommand c = steer(&n, 1000);
    CHECK(c.action == SST_ANIM_KEEP && !c.change_state);              // hold: owner state may be brief
    c = steer(&n, 1000 + SST_ANIM_STATE_HOLD_MS);
    CHECK(c.change_state && c.state == S_ATTACK && c.action == SST_ANIM_KEEP); // never force a clip across states
    CHECK(!steer(&n, 1000 + SST_ANIM_STATE_HOLD_MS + 33).change_state);       // no per-tick re-entry
    // Refresh packets of the same state do not restart the hold.
    a.sequence = 2; a.received_ms = 1400; sst_anim_receive(&follower, &a, 1400);
    CHECK(steer(&n, 1000 + SST_ANIM_STATE_HOLD_MS + SST_ANIM_STATE_COOLDOWN_MS).change_state);
    // States agree: clip/frame logic takes over.
    n.state = S_ATTACK; n.clip = ATTACK; n.mode = 1; n.length = 30; n.frame = 25;
    c = steer(&n, 1700);
    CHECK(!c.change_state && c.action == SST_ANIM_SET_FRAME);
    // Unknown native state: fall back to clip logic.
    n.state = 0; n.clip = IDLE; n.mode = 0; n.length = 60;
    CHECK(steer(&n, 1700).action == SST_ANIM_SET_CLIP);
    CHECK(follower.state_changes == 2 && follower.clip_switches == 1);
}

// Two clients: the owner's AI picks clips; the follower's AI keeps idling on its own phase and
// only reacts to steering commands. Packets travel encoded with 60 ms latency and 15% loss.
typedef struct { uint32_t state, clip; uint8_t mode; float frame, length; } Native;
static void advance(Native *n, float frames) {
    n->frame += frames;
    if (n->mode & 1) { if (n->frame > n->length - 1) n->frame = n->length - 1; }
    else n->frame = fmodf(n->frame, n->length);
}
static void test_playout(void) {
    memset(&sender, 0, sizeof sender);
    sst_anim_sender_begin(&sender, &area, 1);
    fresh(2, 0, SST_ANIM_POLICY_CLIPS);
    follower.latency_ms = 60; // the engine feeds RTT/2 from the network diagnostics
    Native owner = {S_WAIT, IDLE, 0, 0, 60}, local = {S_WAIT, IDLE, 0, 37, 60};
    struct { uint8_t b[SST_ANIM_WIRE_MAX]; size_t n; uint64_t at; } wire[64]; unsigned queued = 0;
    unsigned owner_switches = 0, clip_commands = 0, mismatched_ms = 0, rng = 12345, frame_writes = 0;
    float worst_steady = 0;
    uint64_t last_switch = 0;
    for (uint64_t t = 0; t < 6000; t += 16) {
        // Owner AI script: attack every 1.5 s, idle in between.
        uint32_t want = (t % 1500) >= 900 && (t % 1500) < 1500 ? ATTACK : IDLE;
        if (want != owner.clip) {
            owner = want == ATTACK ? (Native){S_ATTACK, ATTACK, 1, 0, 30} : (Native){S_WAIT, IDLE, 0, 0, 60};
            owner_switches++; last_switch = t;
        } else advance(&owner, 30.0f * 16 / 1000);
        SstEnemyAnim out;
        SstAnimNative on = {owner.state, owner.clip, owner.mode, owner.frame, owner.length, 0};
        if (sst_anim_sender_observe(&sender, KEY, INSTANCE, PROFILE, &on, t, &out)) {
            out.from = 2;
            rng = rng * 1103515245u + 12345u;
            if ((rng >> 16) % 100 >= 15 && queued < 64) {
                wire[queued].n = sst_anim_encode(&out, wire[queued].b, sizeof wire[queued].b);
                CHECK(wire[queued].n);
                wire[queued].at = t + 60; queued++;
            }
        }
        for (unsigned i = 0; i < queued;) {
            if (wire[i].at > t) { i++; continue; }
            SstEnemyAnim in;
            CHECK(sst_anim_decode(wire[i].b, wire[i].n, &in));
            in.from = 2; in.received_ms = t; in.presence_generation = 1;
            sst_anim_receive(&follower, &in, t);
            wire[i] = wire[--queued];
        }
        // Follower native: idles on its own unless told otherwise.
        advance(&local, 30.0f * 16 / 1000);
        SstAnimNative ln = {local.state, local.clip, local.mode, local.frame, local.length, 0};
        SstAnimCommand c = sst_anim_steer(&follower, KEY, INSTANCE, &ln, t);
        if (c.action == SST_ANIM_SET_CLIP) {
            clip_commands++;
            local = (Native){c.state, c.clip, c.mode, c.frame, c.clip == ATTACK ? 30 : 60};
        } else if (c.action == SST_ANIM_NUDGE || c.action == SST_ANIM_SET_FRAME) { local.frame = c.frame; frame_writes++; }
        // The local AI returns to idle by itself once its attack finishes (as native AI would).
        if (local.clip == ATTACK && local.frame >= 29 && owner.clip == IDLE && c.action == SST_ANIM_NONE)
            local = (Native){S_WAIT, IDLE, 0, 0, 60};
        if (t < 300) continue;
        if (local.clip != owner.clip) mismatched_ms += 16;
        else if (t - last_switch > 500) {
            float err = fabsf(sst_anim_frame_error(owner.frame, local.frame, owner.length, !(owner.mode & 1)));
            if (err > worst_steady) worst_steady = err;
            if (getenv("ANIM_TRACE") && err > 2) printf("t=%llu clip=%x owner=%.2f local=%.2f act=%d\n", (unsigned long long)t, owner.clip, owner.frame, local.frame, c.action);
        }
    }
    // Every owner clip change reaches the follower about one latency later, without thrash.
    CHECK(clip_commands >= owner_switches - 1 && clip_commands <= owner_switches + 2);
    CHECK(mismatched_ms <= owner_switches * 200);
    // Steady state (500 ms after a switch, 15% loss, 60 ms latency) stays near the dead zone.
    CHECK(worst_steady <= SST_ANIM_FRAME_DEADZONE + 1.0f); // refresh/loss transients stay near one frame
    CHECK(frame_writes * 1000.0 / 6000 <= 8.0); // before: 342 writes, 57 per second (62.5 Hz tick)
    printf("playout: owner switches %u, follower clip commands %u, frame writes %u (%.1f/s), mismatched %u ms, worst steady error %.2f frames\n",
           owner_switches, clip_commands, frame_writes, frame_writes * 1000.0 / 6000, mismatched_ms, worst_steady);
}

// ---- Engine bridge helpers ----------------------------------------------------------------
static void test_bridge_helpers(void) {
    const SstAnimLayout *l = sst_anim_layout(0x17e);
    CHECK(l && l->wrapper == 0x470 && l->state_id == 0x1958 && l->state_owner == 0x1918 &&
          !strcmp(l->state_class, "dAcEbc_c"));
    CHECK(l && l->state_id - l->state_owner == 0x40); // mpStateID (mgr+0x60) - mpOwner (mgr+0x20)
    CHECK(!sst_anim_layout(0x16d) && !sst_anim_layout(0x187) && !sst_anim_layout(0));
    CHECK(l && l->evidence && l->evidence[0]);
    CHECK(SST_ANIM_WRAP_ANM + SST_ANIM_REC_END == 0x4c8 - 0x470 + 0x48);
    CHECK(sst_anim_state_name_ok("dAcEbc_c::StateID_Standby", "dAcEbc_c"));
    CHECK(sst_anim_state_name_ok("dAcEbc_c::StateID_Attack2", "dAcEbc_c"));
    CHECK(!sst_anim_state_name_ok("dAcEKs_c::StateID_Wait", "dAcEbc_c"));     // other class
    CHECK(!sst_anim_state_name_ok("dAcEbc_c::StateID_", "dAcEbc_c"));         // empty state
    CHECK(!sst_anim_state_name_ok("dAcEbc_c::StateID_A:b", "dAcEbc_c"));
    CHECK(!sst_anim_state_name_ok("dAcEbc_c:StateID_Wait", "dAcEbc_c"));
    CHECK(!sst_anim_state_name_ok("dAcEbc_cX::StateID_Wait", "dAcEbc_c"));
    CHECK(!sst_anim_state_name_ok(NULL, "dAcEbc_c") && !sst_anim_state_name_ok("x", NULL));
    CHECK(sst_anim_clip_ref(0x7010001234ull, 0x7010000000ull, 0x7020000000ull) == 0x1234);
    CHECK(sst_anim_clip_ref(0x7020000040ull, 0x7030000000ull, 0x7020000000ull) == 0x80000040u);
    CHECK(sst_anim_clip_ref(0x7010000000ull, 0x7010000000ull, 0) == 0);        // header, not a clip
    CHECK(sst_anim_clip_ref(0x7090000000ull, 0x7010000000ull, 0x7020000000ull) == 0); // too far
    CHECK(sst_anim_clip_ref(0x7010000040ull, 0, 0) == 0);
    SstAnimPolicy p = SST_ANIM_POLICY_STATES;
    CHECK(sst_anim_policy_parse(NULL, &p) && p == SST_ANIM_POLICY_FRAMES);
    // Shipped default (sync on for everyone): full frame sync of every clip, not loops-only. Both an
    // unset/empty SST_ENEMY_ANIM_POLICY and a zeroed follower select FRAMES.
    p = SST_ANIM_POLICY_LOOPS;
    CHECK(sst_anim_policy_parse("", &p) && p == SST_ANIM_POLICY_FRAMES);
    CHECK(sst_anim_policy_parse("loops", &p) && p == SST_ANIM_POLICY_LOOPS);
    { SstAnimState zero; memset(&zero, 0, sizeof zero); CHECK(zero.policy == SST_ANIM_POLICY_FRAMES); }
    CHECK(sst_anim_policy_parse("clips", &p) && p == SST_ANIM_POLICY_CLIPS);
    CHECK(sst_anim_policy_parse("states", &p) && p == SST_ANIM_POLICY_STATES);
    CHECK(sst_anim_policy_parse("frames", &p) && p == SST_ANIM_POLICY_FRAMES);
    CHECK(!sst_anim_policy_parse("STATES", &p) && !sst_anim_policy_parse("1", &p));

    SstAnimNative n = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = 10, .length = 30};
    SstAnimCommand c = {.action = SST_ANIM_SET_FRAME, .clip = IDLE, .mode = 0, .frame = 31.5f};
    float f = -1;
    CHECK(sst_anim_frame_to_write(&c, &n, &f) && fabsf(f - 1.5f) < 1e-4f);   // loop wraps
    c.frame = 29.99f; CHECK(sst_anim_frame_to_write(&c, &n, &f) && f < 30);
    c.action = SST_ANIM_NUDGE; c.frame = 11; CHECK(sst_anim_frame_to_write(&c, &n, &f) && f == 11);
    n.mode = c.mode = 1; c.frame = 40;                                         // one-shot clamps at end-1
    CHECK(sst_anim_frame_to_write(&c, &n, &f) && f == 29);
    c.frame = -3; CHECK(sst_anim_frame_to_write(&c, &n, &f) && f == 0);
    c.mode = 0; CHECK(!sst_anim_frame_to_write(&c, &n, &f));                 // mode differs
    c.mode = 1; c.clip = ATTACK; CHECK(!sst_anim_frame_to_write(&c, &n, &f)); // clip differs
    c.clip = IDLE; c.frame = NAN; CHECK(!sst_anim_frame_to_write(&c, &n, &f));
    c.frame = 5; c.action = SST_ANIM_KEEP; CHECK(!sst_anim_frame_to_write(&c, &n, &f));
    c.action = SST_ANIM_SET_CLIP; CHECK(!sst_anim_frame_to_write(&c, &n, &f));
    c.action = SST_ANIM_SET_FRAME; n.clip = 0; n.frame = n.length = 0; CHECK(!sst_anim_frame_to_write(&c, &n, &f));
}

// Native model of the bridge's reads and writes: the AnmObj frame (AnmObjChrRes +0x28) is what
// both clients read and what AnmMdlWrapper::setFrame sets; fanm_c::play advances it by the rate
// once per game frame (loop wraps at end). Owner and follower run the same clip at different
// rates, as Bokoblins do (initializeState_Standby randomizes the rate). The follower's 30 Hz
// bridge tick must keep the follower near the owner without a permanent one-step lag.
typedef struct { float frame, rate, end; } FakeAnm;
static void fake_play(FakeAnm *a) {
    a->frame += a->rate;
    if (a->frame >= a->end) a->frame -= a->end;
}
static void test_bridge_playout(void) {
    FakeAnm owner = {0, 1.0f, 30}, local = {17, 0.92f, 30};
    SstAnimSender tx; sst_anim_sender_begin(&tx, &area, 1);
    fresh(2, 0, SST_ANIM_POLICY_FRAMES);
    follower.latency_ms = 40; // the bridge configures RTT/2
    SstEnemyAnim in_flight[64]; uint64_t due[64]; unsigned q = 0;
    float worst_late = 0; unsigned writes = 0, ticks = 0;
    // 30 game frames per second; the bridge runs every game frame here (its 30 Hz tick).
    for (uint64_t t = 0; t < 20000; t += 33) {
        fake_play(&owner); fake_play(&local);
        SstAnimNative on = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = owner.frame, .length = owner.end};
        SstEnemyAnim m;
        if (sst_anim_sender_observe(&tx, KEY, INSTANCE, PROFILE, &on, t, &m) && q < 64) {
            m.from = 2; m.presence_generation = 1; in_flight[q] = m; due[q++] = t + 40;
        }
        for (unsigned i = 0; i < q;)
            if (due[i] <= t) {
                in_flight[i].received_ms = t;
                sst_anim_receive(&follower, &in_flight[i], t);
                in_flight[i] = in_flight[--q]; due[i] = due[q];
            } else i++;
        SstAnimNative ln = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = local.frame, .length = local.end};
        SstAnimCommand c = steer(&ln, t);
        float f;
        if (sst_anim_frame_to_write(&c, &ln, &f)) { local.frame = f; writes++; }
        if (t > 3000) {
            ticks++;
            float err = fabsf(sst_anim_frame_error(owner.frame, local.frame, owner.end, true));
            if (err > worst_late) worst_late = err;
        }
    }
    // Rate mismatch alone would drift 0.08 frames per game frame (~48 frames over 20 s); steering
    // holds the follower within the dead zone plus the 40 ms delay and one native step.
    // Hysteresis: one short correction each time the drift leaves the dead zone, not one per tick.
    // Before (pull at the dead-zone edge every tick): 602 writes in 20 s, about 30 per second.
    CHECK(writes > 0);
    CHECK(writes * 1000.0 / 20000 <= 5.0);
    CHECK(worst_late <= SST_ANIM_FRAME_DEADZONE + 1.5f);
    printf("bridge playout: %u writes over %u steady ticks (%.1f writes/s), worst steady error %.2f frames\n",
           writes, ticks, writes * 1000.0 / 20000, worst_late);
}

// Rate mirroring: dead band, same-clip gate, cooldown and back-off when native AI rewrites the rate.
static uint32_t rate_seq;
static void owner_speed(float speed, uint64_t at) {
    SstEnemyAnim a = arriving(2, ++rate_seq, at); a.speed = speed;
    CHECK(sst_anim_receive(&follower, &a, at));
}
static void test_rate(void) {
    fresh(2, 1000, SST_ANIM_POLICY_FRAMES); rate_seq = 0;
    SstAnimNative n = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = 12.5f, .length = 60};
    SstAnimCommand c = {.action = SST_ANIM_KEEP, .clip = IDLE, .mode = 0};
    float r = -1;
    CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, 0.92f, 1000, &r)); // no owner data
    owner_speed(30, 1000);                                                              // owner plays at 1.0
    CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, 0.92f, 1000, &r)); // new clip: settling
    uint64_t t = 1000 + SST_ANIM_RATE_SETTLE_MS;
    owner_speed(30, t);
    CHECK(sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, 0.92f, t, &r) && fabsf(r - 1.0f) < 1e-5f);
    CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, 1.0f, t + 33, &r)); // applied: dead band
    CHECK(follower.rate_overrides == 0);
    t += 66;
    CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, 0.95f, t, &r));     // native rewrote it
    CHECK(follower.rate_overrides == 1);
    uint64_t hold = t + SST_ANIM_RATE_HOLD_MS;
    for (; t < hold; t += 200) {                                 // backing off
        owner_speed(30, t);
        CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, 0.95f, t, &r));
    }
    t = hold; owner_speed(30, t);
    CHECK(sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, 0.95f, t, &r) && fabsf(r - 1.0f) < 1e-5f);
    CHECK(follower.rate_writes == 2 && follower.rate_overrides == 1);
    owner_speed(33, t + 33);                                                              // owner sped up
    CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, 1.0f, t + 100, &r)); // cooldown
    t += SST_ANIM_RATE_COOLDOWN_MS;
    CHECK(sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, 1.0f, t, &r) && fabsf(r - 1.1f) < 1e-5f);
    t += SST_ANIM_RATE_COOLDOWN_MS;
    owner_speed(33.2f, t);
    CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, 1.1f, t, &r));       // 1.107: in band
    // Gates: other clip/mode/action, bad native rate, reverse owner speed, stale owner data.
    owner_speed(15, t);
    SstAnimCommand o = c; o.clip = ATTACK;
    CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &o, &n, 1.1f, t, &r));
    o = c; o.mode = 1; CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &o, &n, 1.1f, t, &r));
    o = c; o.action = SST_ANIM_SET_CLIP; CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &o, &n, 1.1f, t, &r));
    CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, NAN, t, &r));
    CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, 0, t, &r));
    owner_speed(-30, t);
    CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, 1.1f, t, &r));
    owner_speed(15, t);
    CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, 1.1f, t + SST_ANIM_TIMEOUT_MS + 1, &r)); // stale
    CHECK(sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, 1.1f, t, &r) && fabsf(r - 0.5f) < 1e-5f);
    CHECK(follower.rate_writes == 4 && follower.rate_overrides == 1);
    // A write the bridge did not make (dry run) is forgotten, not reported as a native override.
    sst_anim_rate_unapply(&follower, KEY, INSTANCE, t);
    CHECK(follower.rate_writes == 3);
    CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, 1.1f, t + 33, &r));
    CHECK(follower.rate_overrides == 1);
    // One-shots are left alone: the owner's speed decays to 0 at the end of the clip.
    SstAnimNative one = n; one.mode = 1; SstAnimCommand oc = c; oc.mode = 1;
    CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &oc, &one, 1.1f, t + SST_ANIM_RATE_HOLD_MS, &r));
}
// The bridge playout again, now also mirroring the rate. A residual rate error still keeps the
// follower at the dead-zone edge, so setFrame calls continue, but each is a tiny correction.
static void test_rate_playout(void) {
    FakeAnm owner = {0, 1.0f, 30}, local = {17, 0.92f, 30};
    SstAnimSender tx; sst_anim_sender_begin(&tx, &area, 1);
    fresh(2, 0, SST_ANIM_POLICY_FRAMES);
    follower.latency_ms = 40;
    SstEnemyAnim in_flight[64]; uint64_t due[64]; unsigned q = 0;
    unsigned early = 0, late = 0, rates = 0;
    float worst_late = 0, pulled = 0; // total |frame correction| in steady state
    for (uint64_t k = 0, t = 0; t < 20000; t = ++k * 1000 / 30) { // exact 30 Hz in whole ms (33/34)
        fake_play(&owner); fake_play(&local);
        SstAnimNative on = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = owner.frame, .length = owner.end};
        SstEnemyAnim m;
        if (sst_anim_sender_observe(&tx, KEY, INSTANCE, PROFILE, &on, t, &m) && q < 64) {
            m.from = 2; m.presence_generation = 1; in_flight[q] = m; due[q++] = t + 40;
        }
        for (unsigned i = 0; i < q;)
            if (due[i] <= t) {
                in_flight[i].received_ms = t;
                sst_anim_receive(&follower, &in_flight[i], t);
                in_flight[i] = in_flight[--q]; due[i] = due[q];
            } else i++;
        SstAnimNative ln = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = local.frame, .length = local.end};
        SstAnimCommand c = steer(&ln, t);
        float f, r;
        if (sst_anim_frame_to_write(&c, &ln, &f)) {
            if (t > 3000) { late++; pulled += fabsf(sst_anim_frame_error(f, local.frame, local.end, true)); } else early++;
            local.frame = f;
        }
        if (sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &ln, local.rate, t, &r)) { local.rate = r; rates++; }
        if (t > 3000) {
            float err = fabsf(sst_anim_frame_error(owner.frame, local.frame, owner.end, true));
            if (err > worst_late) worst_late = err;
        }
    }
    CHECK(rates >= 1 && rates <= 4);                    // set once (plus EMA settling), never per tick
    CHECK(fabsf(local.rate - 1.0f) <= SST_ANIM_RATE_DEADBAND + 0.02f);
    CHECK(follower.rate_overrides == 0);
    // Steering still nudges at the dead-zone edge for the residual rate error, but the total
    // correction drops from ~0.08 frames per tick (test_bridge_playout, 0.92 vs 1.0) to noise.
    CHECK(pulled < 3.0f);
    CHECK(worst_late <= SST_ANIM_FRAME_DEADZONE + 1.5f);
    CHECK((early + late) * 1000.0 / 20000 <= 1.0);
    printf("rate playout: %u rate writes, frame writes %u early / %u steady (%.2f writes/s, %.2f frames pulled), worst %.2f frames, rate %.3f\n",
           rates, early, late, (early + late) * 1000.0 / 20000, pulled, worst_late, local.rate);
}

// The bridge pauses the sender on menus/events/ownership loss. A follower keeps the owner's last
// sample, so the owner's sequence must continue after the pause or every packet is "old".
// Owner native rate on the wire: sanitized to 0 instead of dropping the packet, and a rate change
// on the same clip goes out without waiting for the refresh.
static void test_sender_rate(void) {
    SstAnimSender tx; sst_anim_sender_begin(&tx, &area, 1);
    SstAnimNative n = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = 0, .length = 60, .rate = 1.07f};
    SstEnemyAnim m; uint64_t t = 1;
    CHECK(sst_anim_sender_observe(&tx, KEY, INSTANCE, PROFILE, &n, t, &m) && m.rate == 1.07f);
    n.frame = 1.07f; t += 33;
    CHECK(sst_anim_sender_observe(&tx, KEY, INSTANCE, PROFILE, &n, t, &m) && m.rate == 1.07f); // first speed
    n.frame += 1.07f; t += 33;
    CHECK(!sst_anim_sender_observe(&tx, KEY, INSTANCE, PROFILE, &n, t, &m));                    // unchanged
    n.rate = 0.93f; n.frame += 0.93f; t += 33;
    CHECK(sst_anim_sender_observe(&tx, KEY, INSTANCE, PROFILE, &n, t, &m) && m.rate == 0.93f);  // rate change
    float bad[] = {0, -1, 0.1f, 5, NAN, INFINITY};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        n.rate = bad[i]; n.frame = fmodf(n.frame + 1, 60); t += SST_ANIM_REFRESH_MS;
        CHECK(sst_anim_sender_observe(&tx, KEY, INSTANCE, PROFILE, &n, t, &m) && m.rate == 0 && sst_anim_valid(&m));
    }
    n.clip = 0; n.frame = n.length = 0; n.rate = 1; t += SST_ANIM_REFRESH_MS;     // unknown clip: no rate
    CHECK(sst_anim_sender_observe(&tx, KEY, INSTANCE, PROFILE, &n, t, &m) && m.rate == 0 && sst_anim_valid(&m));
}
// The live bug: an owner game running at 25 fps measures 25 frames/s for a 1.0-rate loop. With the
// native rate on the wire the follower mirrors 1.0 (not 0.833); without it the old fallback remains.
static void test_rate_native(void) {
    fresh(2, 1000, SST_ANIM_POLICY_FRAMES);
    SstAnimNative n = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = 12.5f, .length = 60};
    SstAnimCommand c = {.action = SST_ANIM_KEEP, .clip = IDLE, .mode = 0};
    float r = -1;
    SstEnemyAnim a = arriving(2, 1, 1000); a.speed = 25; a.rate = 1.0f;
    CHECK(sst_anim_receive(&follower, &a, 1000));
    CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, 0.92f, 1000, &r)); // settling
    uint64_t t = 1000 + SST_ANIM_RATE_SETTLE_MS;
    a = arriving(2, 2, t); a.speed = 25; a.rate = 1.0f; CHECK(sst_anim_receive(&follower, &a, t));
    CHECK(sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, 0.92f, t, &r) && fabsf(r - 1.0f) < 1e-6f);
    // A randomized Bokoblin rate (0.9..1.1) is copied exactly, whatever the owner's fps.
    t += SST_ANIM_RATE_COOLDOWN_MS;
    a = arriving(2, 3, t); a.speed = 27.5f; a.rate = 1.1f; CHECK(sst_anim_receive(&follower, &a, t));
    CHECK(sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, 1.0f, t, &r) && fabsf(r - 1.1f) < 1e-6f);
    // Owner rate unknown: fall back to wall-clock speed / 30.
    t += SST_ANIM_RATE_COOLDOWN_MS;
    a = arriving(2, 4, t); a.speed = 15; a.rate = 0; CHECK(sst_anim_receive(&follower, &a, t));
    CHECK(sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &n, 1.1f, t, &r) && fabsf(r - 0.5f) < 1e-6f);
}
// End to end at mismatched frame rates: owner game at 25 Hz with a 1.05 rate, follower at 30 Hz.
static void test_rate_playout_25fps(void) {
    FakeAnm owner = {0, 1.05f, 30}, local = {17, 0.92f, 30};
    SstAnimSender tx; sst_anim_sender_begin(&tx, &area, 1);
    fresh(2, 0, SST_ANIM_POLICY_FRAMES);
    unsigned rates = 0;
    for (uint64_t k = 0, t = 0; t < 10000; t = ++k * 1000 / 30) {
        fake_play(&local);
        if (k % 6 != 5) { // 25 of every 30 ticks
            fake_play(&owner);
            SstAnimNative on = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = owner.frame, .length = owner.end,
                                .rate = owner.rate};
            SstEnemyAnim m;
            if (sst_anim_sender_observe(&tx, KEY, INSTANCE, PROFILE, &on, t, &m)) {
                m.from = 2; m.presence_generation = 1; m.received_ms = t; sst_anim_receive(&follower, &m, t);
            }
        }
        SstAnimNative ln = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = local.frame, .length = local.end};
        SstAnimCommand c = steer(&ln, t);
        float r;
        if (sst_anim_rate_to_write(&follower, KEY, INSTANCE, &c, &ln, local.rate, t, &r)) { local.rate = r; rates++; }
    }
    CHECK(rates == 1 && fabsf(local.rate - 1.05f) < 1e-6f && follower.rate_overrides == 0);
}

static void test_sender_pause(void) {
    SstAnimSender tx; sst_anim_sender_begin(&tx, &area, 1);
    fresh(2, 0, SST_ANIM_POLICY_FRAMES);
    SstAnimNative n = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = 0, .length = 60};
    SstEnemyAnim m; uint64_t t = 0; unsigned accepted = 0, last_seq = 0;
    for (; t < 2000; t += 33) {
        n.frame = fmodf((float)t * 0.03f, 60);
        if (sst_anim_sender_observe(&tx, KEY, INSTANCE, PROFILE, &n, t, &m)) {
            m.from = 2; m.presence_generation = 1; m.received_ms = t; last_seq = m.sequence;
            accepted += sst_anim_receive(&follower, &m, t);
        }
    }
    CHECK(accepted > 5 && last_seq > 5);
    sst_anim_sender_pause(&tx);                   // menu: owner stops observing for a while
    t += 5000;
    sst_anim_begin_at(&follower, &area, 1, 2, t); // follower keeps its tracks (same load/area)
    n.frame = 3;
    CHECK(sst_anim_sender_observe(&tx, KEY, INSTANCE, PROFILE, &n, t, &m)); // resumes at once
    CHECK(m.sequence == last_seq + 1 && m.frame == 3);
    m.from = 2; m.presence_generation = 1; m.received_ms = t;
    CHECK(sst_anim_receive(&follower, &m, t));
    // A full reset (begin on a new load) restarts sequences; followers reset on the same load change.
    sst_anim_sender_begin(&tx, &area, 2);
    CHECK(sst_anim_sender_observe(&tx, KEY, INSTANCE, PROFILE, &n, t + 33, &m) && m.sequence == 1);
    // ...but a follower that stayed (only the owner reloaded) still holds the old, now stale
    // stream: the restarted sequence must be accepted, not rejected until it passes the old one.
    t += 5000; m.from = 2; m.presence_generation = 1; m.received_ms = t;
    CHECK(sst_anim_receive(&follower, &m, t));
    // A live stream still refuses a stale or duplicate sequence.
    CHECK(!sst_anim_receive(&follower, &m, t + 10));
    sst_anim_sender_pause(NULL);
}

// Ownership robustness (COOP-REMAINING item 3).
// The engine observes only while this client owns the area. As a follower the sender is not fed, so
// on regaining ownership the first frame delta spans the whole gap: it must not be read as a speed.
static void test_sender_gap(void) {
    SstAnimSender tx; sst_anim_sender_begin(&tx, &area, 1);
    SstAnimNative n = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = 0, .length = 60, .rate = 1};
    SstEnemyAnim m = {0}; uint64_t t = 1000; float f = 0;
    for (int i = 0; i < 40; i++, t += 33) { // 30 frames per second
        n.frame = fmodf(f, 60); f += 0.99f;
        if (sst_anim_sender_observe(&tx, KEY, INSTANCE, PROFILE, &n, t, &m)) CHECK(m.speed == 0 || fabsf(m.speed - 30) < 0.5f);
    }
    CHECK(fabsf(m.speed - 30) < 0.5f);
    unsigned seq = m.sequence; uint8_t clip_serial = m.clip_serial, state_serial = m.state_serial;
    t += 10000; f += 300.3f;                 // ten seconds as a follower, then owner again
    n.frame = fmodf(f, 60);
    CHECK(sst_anim_sender_observe(&tx, KEY, INSTANCE, PROFILE, &n, t, &m)); // refresh is due at once
    CHECK(m.sequence == seq + 1 && m.clip_serial == clip_serial && m.state_serial == state_serial);
    CHECK(m.speed == 0);                     // unknown again, not 0.75 x the old speed
    bool measured = false;
    for (int i = 0; i < 12; i++) {
        t += 33; f += 0.99f; n.frame = fmodf(f, 60);
        if (sst_anim_sender_observe(&tx, KEY, INSTANCE, PROFILE, &n, t, &m)) {
            CHECK(m.speed == 0 || fabsf(m.speed - 30) < 0.5f);
            measured = measured || m.speed != 0;
        }
    }
    CHECK(measured);                         // the first rate measured after the gap is sent
    // A one-shot that was restarted during the gap is still a new clip instance.
    n = (SstAnimNative){.state = S_ATTACK, .clip = ATTACK, .mode = 1, .frame = 25, .length = 30, .rate = 1};
    t += 33; CHECK(sst_anim_sender_observe(&tx, KEY, INSTANCE, PROFILE, &n, t, &m));
    clip_serial = m.clip_serial;
    t += 5000; n.frame = 4;
    CHECK(sst_anim_sender_observe(&tx, KEY, INSTANCE, PROFILE, &n, t, &m) && m.clip_serial == (uint8_t)(clip_serial + 1));
}
// A sample is steered only while its sender is the elected owner, or the previous owner inside the
// handoff grace. Otherwise a player that paused, left or lost the election keeps driving frames
// until the 600 ms timeout, although receive() already refuses its packets.
static void test_steer_source(void) {
    fresh(2, 1000, SST_ANIM_POLICY_FRAMES);
    SstAnimNative n = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = 40, .length = 60};
    SstEnemyAnim a = arriving(2, 1, 1000); a.speed = 0;
    CHECK(sst_anim_receive(&follower, &a, 1000));
    CHECK(steer(&n, 1010).action == SST_ANIM_SET_FRAME);
    sst_anim_begin_at(&follower, &area, 1, 3, 1050);                      // owner 2 -> 3
    CHECK(steer(&n, 1050 + SST_ANIM_HANDOFF_MS).action == SST_ANIM_SET_FRAME); // grace: continuous
    CHECK(steer(&n, 1051 + SST_ANIM_HANDOFF_MS).action == SST_ANIM_NONE); // then player 2 is nobody
    a = arriving(3, 1, 1500); a.speed = 0;
    CHECK(sst_anim_receive(&follower, &a, 1500) && steer(&n, 1500).action == SST_ANIM_SET_FRAME);
    // Two handoffs in a row (2 -> 3 -> 4): only the latest previous owner has a grace.
    fresh(2, 1000, SST_ANIM_POLICY_FRAMES);
    a = arriving(2, 1, 1000); a.speed = 0; sst_anim_receive(&follower, &a, 1000);
    sst_anim_begin_at(&follower, &area, 1, 3, 1050);
    sst_anim_begin_at(&follower, &area, 1, 4, 1100);
    CHECK(steer(&n, 1100).action == SST_ANIM_NONE);
    float rate;
    SstAnimCommand none = steer(&n, 1100);
    CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &none, &n, 1.0f, 1100, &rate));
}
// A one-shot the owner has finished holds no phase: it must not fast-forward (skip) the same clip
// that the follower's own AI has just started. An owner that is still playing or restarts it does.
static void test_stopped_one_shot(void) {
    fresh(2, 1000, SST_ANIM_POLICY_FRAMES);
    SstAnimNative n = {.state = S_ATTACK, .clip = ATTACK, .mode = 1, .frame = 5, .length = 30};
    SstEnemyAnim a = arriving(2, 1, 1000);
    a.state = S_ATTACK; a.clip = ATTACK; a.mode = 1; a.length = 30; a.frame = 29; a.speed = 0;
    CHECK(sst_anim_receive(&follower, &a, 1000));
    SstAnimCommand c = steer(&n, 1000);
    CHECK(c.action == SST_ANIM_KEEP && c.frame == 5);
    n.frame = 26; CHECK(steer(&n, 1010).action == SST_ANIM_KEEP);        // nor a nudge to the end
    a = arriving(2, 2, 1100); a.state = S_ATTACK; a.clip = ATTACK; a.mode = 1; a.length = 30; a.frame = 30; a.speed = 30;
    sst_anim_receive(&follower, &a, 1100);                                // sitting exactly on its end
    n.frame = 5; CHECK(steer(&n, 1100).action == SST_ANIM_KEEP);
    a = arriving(2, 3, 1200); a.state = S_ATTACK; a.clip = ATTACK; a.mode = 1; a.length = 30; a.frame = 20; a.speed = 30;
    sst_anim_receive(&follower, &a, 1200);                                // still playing: phase reference
    c = steer(&n, 1200); CHECK(c.action == SST_ANIM_SET_FRAME && c.frame == 20);
    a = arriving(2, 4, 1300); a.state = S_ATTACK; a.clip = ATTACK; a.mode = 1; a.length = 30; a.frame = 0; a.speed = 30; a.clip_serial = 10;
    sst_anim_receive(&follower, &a, 1300);                                // owner restart rephases as before
    n.frame = 28; c = steer(&n, 1300); CHECK(c.action == SST_ANIM_SET_FRAME && c.frame == 0);
    // Reversed one-shots stop at their start.
    a = arriving(2, 5, 1400); a.state = S_ATTACK; a.clip = ATTACK; a.mode = 3; a.length = 30; a.frame = 0; a.speed = 0; a.clip_serial = 11;
    sst_anim_receive(&follower, &a, 1400);
    n.mode = 3; n.frame = 25; CHECK(steer(&n, 1400).action == SST_ANIM_KEEP);
    // Loops are unaffected: frame length-1 of a loop is an ordinary phase.
    a = arriving(2, 6, 1500); a.frame = 59; a.speed = 0; a.clip_serial = 12;
    sst_anim_receive(&follower, &a, 1500);
    SstAnimNative idle = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = 30, .length = 60};
    CHECK(steer(&idle, 1500).action == SST_ANIM_SET_FRAME);
}

// Runtime toggles (Multiplayer tab or env): turning anim sync off wipes every follower track, so
// nothing stale is steered when it comes back on, while the owner keeps its sequence so a follower
// that stayed on accepts the next packet at once. Turning only rate mirroring off forgets the rate
// bookkeeping, so a re-enable is not mistaken for a native override (no 2 s hold).
static void test_runtime_toggle(void) {
    // Follower side: steering, then off, then on again in the same area with the same owner.
    fresh(2, 1000, SST_ANIM_POLICY_CLIPS);
    SstAnimNative n = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = 40, .length = 60};
    SstEnemyAnim a = arriving(2, 7, 1000); a.speed = 0;
    CHECK(sst_anim_receive(&follower, &a, 1000) && steer(&n, 1010).action == SST_ANIM_SET_FRAME);
    sst_anim_reset(NULL, &follower);                               // switched off
    CHECK(follower.policy == SST_ANIM_POLICY_CLIPS && !follower.owner && !follower.actors[0].used);
    sst_anim_begin_at(&follower, &area, 1, 2, 1050);               // switched on again
    sst_anim_observe(&follower, KEY, INSTANCE, PROFILE);
    CHECK(steer(&n, 1050).action == SST_ANIM_NONE);                // old target is gone
    float r;
    SstAnimCommand k = {.action = SST_ANIM_KEEP, .clip = IDLE, .mode = 0};
    CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &k, &n, 0.9f, 1050, &r));
    a = arriving(2, 8, 1060); a.speed = 0;                         // fresh owner data steers again
    CHECK(sst_anim_receive(&follower, &a, 1060) && steer(&n, 1060).action == SST_ANIM_SET_FRAME);

    // Owner side: off then on keeps sequence and serials; a follower that stayed on accepts it.
    SstAnimSender tx; sst_anim_sender_begin(&tx, &area, 1);
    fresh(2, 0, SST_ANIM_POLICY_FRAMES);
    SstAnimNative o = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = 5, .length = 60};
    SstEnemyAnim m; unsigned last = 0, accepted = 0;
    for (uint64_t t = 0; t < 1000; t += 33) {
        o.frame = fmodf((float)t * 0.03f, 60);
        if (sst_anim_sender_observe(&tx, KEY, INSTANCE, PROFILE, &o, t, &m)) {
            m.from = 2; m.presence_generation = 1; m.received_ms = t; last = m.sequence;
            accepted += sst_anim_receive(&follower, &m, t);
        }
    }
    CHECK(accepted > 2);
    SstAnimState mine = {.policy = SST_ANIM_POLICY_STATES};
    sst_anim_reset(&tx, &mine);                                    // owner switched off for 3 s
    CHECK(mine.policy == SST_ANIM_POLICY_STATES);
    sst_anim_sender_begin(&tx, &area, 1);
    CHECK(sst_anim_sender_observe(&tx, KEY, INSTANCE, PROFILE, &o, 4000, &m) && m.sequence == last + 1 && m.speed == 0);
    m.from = 2; m.presence_generation = 1; m.received_ms = 4000;
    CHECK(sst_anim_receive(&follower, &m, 4000));

    // Rate only: applied, switched off (native AI later changes the rate), switched on again.
    fresh(2, 1000, SST_ANIM_POLICY_FRAMES); rate_seq = 0;
    SstAnimNative rn = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = 12.5f, .length = 60};
    owner_speed(30, 1000);
    CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &k, &rn, 0.92f, 1000, &r)); // settling
    uint64_t t = 1000 + SST_ANIM_RATE_SETTLE_MS;
    owner_speed(30, t);
    CHECK(sst_anim_rate_to_write(&follower, KEY, INSTANCE, &k, &rn, 0.92f, t, &r) && fabsf(r - 1.0f) < 1e-5f);
    sst_anim_rate_forget(&follower);                               // rate mirroring switched off
    CHECK(!follower.actors[0].has_applied_rate && !follower.actors[0].rate_hold_until_ms);
    t += 3000; owner_speed(30, t);                                 // native AI picked 0.8 meanwhile
    CHECK(!sst_anim_rate_to_write(&follower, KEY, INSTANCE, &k, &rn, 0.8f, t, &r));     // fresh settle
    CHECK(follower.rate_overrides == 0);                           // not counted as a native override
    t += SST_ANIM_RATE_SETTLE_MS; owner_speed(30, t);
    CHECK(sst_anim_rate_to_write(&follower, KEY, INSTANCE, &k, &rn, 0.8f, t, &r) && fabsf(r - 1.0f) < 1e-5f);
    sst_anim_rate_forget(NULL); sst_anim_reset(NULL, NULL);
}

// Frame-write hysteresis: start above the dead zone, correct until inside the release band, then
// stay quiet; level-based (a skipped write changes nothing); no identical frame proposed twice; and
// no write that would leave the native frame where it is.
static void test_frame_hysteresis(void) {
    fresh(2, 1000, SST_ANIM_POLICY_FRAMES);
    SstEnemyAnim a = arriving(2, 1, 1000); a.speed = 0; a.frame = 20; // owner frozen at 20 (loop, 60)
    CHECK(sst_anim_receive(&follower, &a, 1000));
    SstAnimNative n = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = 21.4f, .length = 60};
    CHECK(steer(&n, 1000).action == SST_ANIM_KEEP);                     // inside the dead zone: idle
    n.frame = 22; SstAnimCommand c = steer(&n, 1001);                   // 2 frames: engage
    CHECK(c.action == SST_ANIM_NUDGE && fabsf(c.frame - (22 - 2 * SST_ANIM_FRAME_PULL)) < 1e-4f);
    CHECK(c.frame > 20);                                                // a fraction: no overshoot
    n.frame = 21.2f; c = steer(&n, 1002);                               // 1.2 < dead zone, still correcting
    CHECK(c.action == SST_ANIM_NUDGE);
    c = steer(&n, 1003);                                                // write skipped by the bridge: level-based
    CHECK(c.action == SST_ANIM_KEEP);                                   // ...but the same frame is never proposed twice
    n.frame = 21.0f; CHECK(steer(&n, 1004).action == SST_ANIM_NUDGE);
    n.frame = 20.4f; CHECK(steer(&n, 1005).action == SST_ANIM_KEEP);    // released
    n.frame = 21.4f; CHECK(steer(&n, 1006).action == SST_ANIM_KEEP);    // idle again until > dead zone
    n.frame = 21.6f; CHECK(steer(&n, 1007).action == SST_ANIM_NUDGE);
    // A large error snaps once; the identical snap target is not proposed again.
    n.frame = 45; c = steer(&n, 1008); CHECK(c.action == SST_ANIM_SET_FRAME && c.frame == 20);
    CHECK(steer(&n, 1009).action == SST_ANIM_KEEP);
    n.frame = 46; c = steer(&n, 1010); CHECK(c.action == SST_ANIM_KEEP); // still 20: same frame
    c = steer(&n, 1008 + SST_ANIM_FRAME_REPEAT_MS);                       // ...until the repeat window ends
    CHECK(c.action == SST_ANIM_SET_FRAME && c.frame == 20);
    // A nudge moves at most SST_ANIM_FRAME_STEP_MAX frames per write.
    n.frame = 29; c = steer(&n, 1008 + SST_ANIM_FRAME_REPEAT_MS + 1);    // 9 frames behind
    CHECK(c.action == SST_ANIM_NUDGE && fabsf(c.frame - (29 - SST_ANIM_FRAME_STEP_MAX)) < 1e-4f);
    // A new owner sample (another frame) re-arms.
    n.frame = 46; a = arriving(2, 2, 1100); a.speed = 0; a.frame = 30; CHECK(sst_anim_receive(&follower, &a, 1100));
    c = steer(&n, 1100); CHECK(c.action == SST_ANIM_SET_FRAME && c.frame == 30);
    // A new owner clip instance (serial) clears the repeat guard.
    a = arriving(2, 3, 1200); a.speed = 0; a.frame = 30; a.clip_serial = 10; CHECK(sst_anim_receive(&follower, &a, 1200));
    c = steer(&n, 1200); CHECK(c.action == SST_ANIM_SET_FRAME && c.frame == 30);
    // frame_to_write refuses a no-op (the native frame already is the target, wrapped).
    SstAnimNative m = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = 0.004f, .length = 60};
    SstAnimCommand w = {.action = SST_ANIM_NUDGE, .clip = IDLE, .mode = 0, .frame = 60.0f};
    float f; CHECK(!sst_anim_frame_to_write(&w, &m, &f));
    w.frame = 0.5f; CHECK(sst_anim_frame_to_write(&w, &m, &f) && f == 0.5f);
}

// Policy "loops": frames steer looping clips only; one-shots (attack, damage) stay with the local AI,
// even when the owner restarts them. "frames" (default) still steers playing one-shots.
static void test_loops_policy(void) {
    SstAnimPolicy p = SST_ANIM_POLICY_FRAMES;
    CHECK(sst_anim_policy_parse("loops", &p) && p == SST_ANIM_POLICY_LOOPS);
    CHECK(sst_anim_policy_parse(NULL, &p) && p == SST_ANIM_POLICY_FRAMES);   // default unchanged
    CHECK(SST_ANIM_POLICY_FRAMES == 0);
    for (int pass = 0; pass < 2; pass++) {
        SstAnimPolicy policy = pass ? SST_ANIM_POLICY_LOOPS : SST_ANIM_POLICY_FRAMES;
        fresh(2, 1000, policy);
        SstAnimNative n = {.state = S_ATTACK, .clip = ATTACK, .mode = 1, .frame = 5, .length = 30};
        SstEnemyAnim a = arriving(2, 1, 1000);
        a.state = S_ATTACK; a.clip = ATTACK; a.mode = 1; a.length = 30; a.frame = 20; a.speed = 30;
        CHECK(sst_anim_receive(&follower, &a, 1000));
        SstAnimCommand c = steer(&n, 1000);                           // owner mid-attack, 15 frames ahead
        CHECK(pass ? c.action == SST_ANIM_KEEP : c.action == SST_ANIM_SET_FRAME);
        n.frame = 18; c = steer(&n, 1000);                            // small error: nudge only under frames
        CHECK(pass ? c.action == SST_ANIM_KEEP : c.action == SST_ANIM_NUDGE);
        a = arriving(2, 2, 1100); a.state = S_ATTACK; a.clip = ATTACK; a.mode = 1; a.length = 30;
        a.frame = 0; a.speed = 30; a.clip_serial = 10;                // owner restarts the attack
        CHECK(sst_anim_receive(&follower, &a, 1100));
        n.frame = 25; c = steer(&n, 1100);
        CHECK(pass ? c.action == SST_ANIM_KEEP : (c.action == SST_ANIM_SET_FRAME && c.frame == 0));
        float f; CHECK(pass ? !sst_anim_frame_to_write(&c, &n, &f) : sst_anim_frame_to_write(&c, &n, &f));
        // A different owner clip is never forced under either policy.
        SstAnimNative idle = {.state = S_WAIT, .clip = IDLE, .mode = 0, .frame = 3, .length = 60};
        CHECK(steer(&idle, 1100).action == SST_ANIM_KEEP);
        // Loops are steered under both.
        a = arriving(2, 3, 1200); a.speed = 0; a.frame = 20; a.clip_serial = 11;
        CHECK(sst_anim_receive(&follower, &a, 1200));
        idle.frame = 40; c = steer(&idle, 1200);
        CHECK(c.action == SST_ANIM_SET_FRAME && c.frame == 20);
        CHECK(pass ? follower.oneshot_skips == 3 : follower.oneshot_skips == 0);
        CHECK(follower.clip_switches == 0 && !c.change_state);
    }
    // Policy survives an area change and a reset, like the other policies.
    SstScene other = {"D101", 0, 0, 0};
    sst_anim_begin_at(&follower, &other, 2, 2, 5000); CHECK(follower.policy == SST_ANIM_POLICY_LOOPS);
    sst_anim_reset(NULL, &follower); CHECK(follower.policy == SST_ANIM_POLICY_LOOPS);
}

// The layout table is data (sst_enemy_anim_layouts.inc), checked row by row; bad rows are refused.
static void test_layout_table(void) {
    CHECK(sst_anim_layout_count() >= 1 && sst_anim_layout_problems() == 0);
    for (unsigned i = 0; i < sst_anim_layout_count(); i++) {
        const SstAnimLayout *l = sst_anim_layout_at(i);
        CHECK(l && sst_anim_layout_valid(l) && sst_anim_layout(l->profile) == l);
    }
    CHECK(!sst_anim_layout_at(sst_anim_layout_count()));
    const SstAnimLayout good = *sst_anim_layout(0x17e);
    CHECK(sst_anim_layout_valid(&good));
    SstAnimLayout b;
    b = good; b.profile = 0x16d; CHECK(sst_anim_layout_valid(&b));            // shape only, not evidence
    b = good; b.profile = 0; CHECK(!sst_anim_layout_valid(&b));               // not an enemy
    b = good; b.profile = 0x187; CHECK(!sst_anim_layout_valid(&b) || !sst_world_boss_profile(0x187));
    for (uint16_t q = 0; q < 0x800; q++)                                       // never a boss
        if (sst_world_boss_profile(q)) { b = good; b.profile = q; CHECK(!sst_anim_layout_valid(&b)); }
    b = good; b.wrapper = 0; CHECK(!sst_anim_layout_valid(&b));
    b = good; b.wrapper = 0x474; CHECK(!sst_anim_layout_valid(&b));           // misaligned
    b = good; b.wrapper = SST_ANIM_ACTOR_SPAN; CHECK(!sst_anim_layout_valid(&b));
    b = good; b.state_id += 8; CHECK(!sst_anim_layout_valid(&b));             // mpStateID - mpOwner != 0x40
    b = good; b.state_owner = 0x18; b.state_id = 0x58; CHECK(!sst_anim_layout_valid(&b)); // manager before actor
    b = good; b.wrapper = good.state_owner - 0x20 - 0x58; CHECK(!sst_anim_layout_valid(&b)); // overlaps manager
    b = good; b.wrapper = good.state_id + 8; CHECK(sst_anim_layout_valid(&b)); // right after it is fine
    b = good; b.state_class = "dAcEbc"; CHECK(!sst_anim_layout_valid(&b));
    b = good; b.state_class = "Ebc_c"; CHECK(!sst_anim_layout_valid(&b));
    b = good; b.state_class = "dAc::E_c"; CHECK(!sst_anim_layout_valid(&b));
    b = good; b.state_class = NULL; CHECK(!sst_anim_layout_valid(&b));
    b = good; b.evidence = ""; CHECK(!sst_anim_layout_valid(&b));
    b = good; b.evidence = NULL; CHECK(!sst_anim_layout_valid(&b));
    CHECK(!sst_anim_layout_valid(NULL));
}

int main(void) {
    test_frame_hysteresis();
    test_loops_policy();
    test_layout_table();
    test_sender_pause();
    test_sender_gap();
    test_steer_source();
    test_stopped_one_shot();
    test_bridge_helpers();
    test_bridge_playout();
    test_rate();
    test_rate_playout();
    test_sender_rate();
    test_rate_native();
    test_rate_playout_25fps();
    test_codec();
    test_predict();
    test_sender();
    test_receive();
    test_steer();
    test_states();
    test_playout();
    test_runtime_toggle();
    printf("enemy_anim_test: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
