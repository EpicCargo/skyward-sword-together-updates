// SPDX-License-Identifier: MIT
// What a viewer shows for a teammate through native events (cutscene, death and Continue, void-out,
// loading zone, an undrawn Link), driven through the real remote sampler (sst_remote.c), playout
// buffer (sst_pose_buffer.c) and streamed-skeleton table (sst_rig.c). No sockets, game or GPU:
// the sender is modelled as the POSE (30 Hz) and SKEL (15 Hz) streams sst_frame emits, and the
// viewer as the exec.c decision (streamed rig ready -> streamed body; else legacy replay, drawn only
// with a matching clip; no peer in the sample -> no body) and the sst_overlay.c tag decision (a tag
// only while a body receipt is within SST_REMOTE_TAG_GRACE_MS). See docs/streamed-skeletons.md "Events".
#include "../src/sst_remote.h"
#include "../src/sst_rig.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static unsigned failures, checks;
#define CHECK(x) do { checks++; if (!(x)) { failures++; fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

// ---- network stubs (sst_remote.c)
static uint64_t now_ms = 10000;
static SstPlayer player;
uint64_t sst_now_ms(void) { return now_ms; }
uint32_t sst_net_generation(void) { return 1; }
SstStatus sst_net_status(char *why, int size) { (void)why; (void)size; return SST_ONLINE; }
int sst_net_players(SstPlayer *out, int capacity) {
    if (capacity <= 0 || !player.active) return 0;
    out[0] = player; return 1;
}
bool sst_animation_clip(uint16_t clip, float *length, bool *loop) {
    (void)clip; if (length) *length = 0; if (loop) *loop = false; return false;
}

static const SstScene scene = {.stage = "F000", .room = 0, .layer = 1, .entrance = 0};
static uint64_t frame;

// ---- sender model
static uint32_t tick;                     // sender's pose tick (g_tick)
static bool send_pose = true, send_skel = true, send_aux_hands = true;
static float marker;                      // encoded into body joint 0 x: which skeleton is shown
static uint32_t rig_floor; // sst_frame's g_rig_floor: pose tick of the sender's last SCENE
static bool skeleton_gate = true;
static void skeleton(uint32_t at, unsigned segment, bool hands) {
    static const uint8_t joints[SST_RIG_CLASSES] = {35, 10, 5, 3};
    static SstRigFrame f;
    memset(&f, 0, sizeof f);
    f.tick = at;
    f.classes = (uint8_t)(0x7 | (hands ? 0x8 : 0));
    for (unsigned c = 0; c < SST_RIG_CLASSES; c++) {
        f.joint_count[c] = joints[c];
        for (unsigned i = 0; i < joints[c]; i++) {
            float *m = f.joints[c][i];
            m[0] = m[5] = m[10] = 1;
            m[3] = c == 0 && i == 0 ? marker : (float)i; m[7] = 100.f + (float)c; m[11] = 0;
        }
    }
    f.part_count = 1; f.part_mesh[0] = 55;
    f.part[0][0] = f.part[0][5] = f.part[0][10] = 1;
    uint8_t seg[SST_RIG_SEGMENT_MAX];
    size_t n = sst_rig_encode(&f, segment, seg, sizeof seg);
    CHECK(n > 0);
    if (skeleton_gate && !sst_rig_packet_since(seg, n, rig_floor)) return; // sst_frame does not send it
    sst_rig_remote_receive(player.id, player.presence_generation, seg, n, now_ms);
}
// One 33 ms sender tick: POSE every tick, SKEL (both segments) every second tick.
static void sender_tick(float x) {
    tick++;
    if (send_pose) {
        player.pose.tick = tick; player.pose.pos[0] = x;
        player.has_pose = true; player.pose_time_ms = now_ms;
    }
    if (send_pose && send_skel && !(tick & 1)) {
        marker = x;
        skeleton(tick, 0, true);
        skeleton(tick, 1, send_aux_hands);
    }
}
// What the viewer draws this render frame.
typedef enum { HIDDEN, STREAMED, LEGACY } View;
typedef struct { View view; bool body, tag; float pos, skel; SstRigFrame rig; } Shown;
static bool replay_clip; // the viewer's replay cache has a clip for the peer's animation
// The exec.c draw site of the peer body: first-person world replay, source74 forced draw, visible
// (colour/depth-writing) pass, local player in first person (action 104).
static bool draw_fp_replay, draw_forced, draw_visible_pass = true, draw_own_fp;
static Shown look(void) {
    static Shown s;
    memset(&s, 0, sizeof s);
    sst_remote_frame(&scene, frame++);
    SstRemote peers[SST_MAX_PLAYERS];
    int n = sst_remote_network_sample(&scene, peers, SST_MAX_PLAYERS);
    if (!n) return s; // no body draw, and sst_overlay_draw has no label to draw
    s.pos = peers[0].pose.pos[0];
    if (sst_rig_remote_frame(peers[0].id, peers[0].presence_generation, peers[0].tick_a, peers[0].tick_c,
                             peers[0].tick_t, now_ms, &s.rig)) {
        s.view = STREAMED; s.skel = s.rig.joints[SST_RIG_BODY][0][3];
    } else s.view = LEGACY;
    // exec.c emits a skinned body draw (and its receipt) for a streamed rig or a replay with a clip.
    s.body = s.view == STREAMED || replay_clip;
    if (s.body && sst_remote_body_receipt(draw_fp_replay, draw_forced, draw_visible_pass, draw_own_fp))
        sst_remote_body_drawn(&scene, &peers[0]);
    s.tag = sst_remote_body_shown(&scene, peers[0].id, peers[0].presence_generation);
    return s;
}
// Advance ms of wall time: sender ticks every 33 ms, viewer renders every ~16 ms.
static Shown run(unsigned ms, float x0, float dx) {
    Shown last = {0};
    for (unsigned t = 0; t < ms; t += 16) {
        now_ms += 16;
        if (t % 33 < 16) { sender_tick(x0); x0 += dx; }
        last = look();
    }
    return last;
}
static void start(void) {
    sst_remote_reset(); sst_rig_remote_reset();
    memset(&player, 0, sizeof player);
    player = (SstPlayer){.active = true, .id = 4, .presence_generation = 1, .scene = scene,
                         .pose = {.health = 24, .max_health = 24, .anim_id = 1}};
    strcpy(player.name, "Mate");
    send_pose = send_skel = send_aux_hands = skeleton_gate = true; replay_clip = false;
    draw_fp_replay = draw_forced = draw_own_fp = false; draw_visible_pass = true;
    tick = 1000; rig_floor = 0;
}
// SCENE from the sender (sst_net.c T_SCENE): new presence, old pose withdrawn.
static void scene_message(const SstScene *to) {
    rig_floor = tick;
    player.presence_generation++;
    player.scene = *to;
    player.has_pose = false;
}

// A cutscene that keeps Link drawn and readable: pose and skeleton keep flowing (event flag 0x40), so
// the teammate is shown streamed throughout; only the opt-in local hide removes it.
static void cutscene_with_link_drawn(void) {
    start();
    player.pose.equip_flags = 0x40;
    for (unsigned i = 0; i < 60; i++) { Shown s = run(16, 50, 1); if (i > 10) CHECK(s.view == STREAMED); }
    sst_remote_set_event_hide(true);
    CHECK(look().view == HIDDEN);
    sst_remote_set_event_hide(false);
    CHECK(look().view == STREAMED);
}

// Sender's Link not drawn (cutscene that hides Link, camera elsewhere) but still readable: POSE keeps
// coming, SKEL stops. The streamed body may hold its last skeleton only briefly, then the legacy path
// takes over; it never stays frozen in that skeleton.
static void skeleton_stops_pose_continues(void) {
    start();
    run(500, 0, 2);
    CHECK(look().view == STREAMED);
    send_skel = false;
    unsigned streamed_ms = 0;
    for (unsigned t = 0; t < 1000; t += 16) {
        Shown s = run(16, 200, 0);
        if (s.view == STREAMED) streamed_ms += 16;
        CHECK(s.view != HIDDEN);
    }
    CHECK(streamed_ms <= SST_RIG_FRESH_MS + 32);
}

// Same undrawn-Link stream, viewer's replay has no clip for the animation: no body is drawn, so the
// name tag must not stay over the invisible body for as long as poses keep coming. It is held only for
// the short grace after the last drawn frame, and it is back on the first frame a body draws again.
static void tag_follows_drawn_body(void) {
    start();
    run(500, 0, 2);
    Shown s = look();
    CHECK(s.view == STREAMED && s.body && s.tag);
    send_skel = false;
    unsigned tag_without_body_ms = 0, gap_ms = 0;
    for (unsigned t = 0; t < 2000; t += 16) {
        s = run(16, 200, 0);
        CHECK(s.view != HIDDEN); // poses still sampled
        if (s.body) gap_ms = 0; else gap_ms += 16;
        if (s.tag && !s.body) tag_without_body_ms += 16;
        if (gap_ms > SST_REMOTE_TAG_GRACE_MS + 16) CHECK(!s.tag);
    }
    CHECK(!s.body && !s.tag);
    CHECK(tag_without_body_ms <= SST_REMOTE_TAG_GRACE_MS + 16);
    // A replay clip becomes available (or skeletons resume): the tag returns with the body at once.
    replay_clip = true;
    s = run(16, 200, 0);
    CHECK(s.body && s.tag);
    // Intermittent bodies (the replay finds a clip on some frames only) keep a steady tag.
    for (unsigned i = 0; i < 40; i++) { replay_clip = (i % 5) == 0; s = run(16, 200, 0); CHECK(s.tag); }
    replay_clip = false;
}

// The local player in first person: the teammate's body is drawn by a source74 forced draw (or the
// first-person world replay), and its tag must follow it. A natural depth-only/first-person own-Link
// pass is no visible body and sends no receipt.
static void tag_in_own_first_person(void) {
    start();
    run(500, 0, 2);
    CHECK(look().tag);
    draw_own_fp = true;
    for (unsigned pass = 0; pass < 2; pass++) { // the forced draw inherits the game's first-person pass state
        draw_forced = true; draw_visible_pass = pass == 0;
        Shown s = run(SST_REMOTE_TAG_GRACE_MS * 3, 0, 2);
        CHECK(s.body && s.tag);
    }
    draw_forced = false; draw_visible_pass = false;
    Shown s = run(SST_REMOTE_TAG_GRACE_MS * 3, 0, 2);
    CHECK(s.body && !s.tag);
    draw_fp_replay = true;
    s = run(16, 0, 2);
    CHECK(s.body && s.tag);
    draw_fp_replay = draw_own_fp = false; draw_visible_pass = true;
}

// Death, Continue, respawn elsewhere in the same area. The sender sends SCENE (new player instance),
// then poses from the respawn point. The renderer publishes the last skeleton drawn before the fade only
// at its next Link draw, so that old-tick SKEL frame can arrive after the SCENE: it must not be shown on
// the respawned body.
static void death_continue_respawn(void) {
    start();
    run(500, 0, 3);
    player.pose.health = 0; // death animation: health 0 poses are still drawn, streamed
    Shown dead = run(600, 300, 0);
    CHECK(dead.view == STREAMED && dead.pos == 300);
    uint32_t last_drawn = tick & ~1u; float dead_marker = marker;
    // Game Over / Continue / load: nothing readable for 3 s.
    send_pose = false;
    Shown s = run(900, 0, 0);
    CHECK(s.view == STREAMED || s.view == LEGACY);
    s = run(300, 0, 0);
    CHECK(s.view == HIDDEN); // > 1 s without a pose: body and tag gone
    run(1800, 0, 0);
    scene_message(&scene);
    CHECK(look().view == HIDDEN);
    send_pose = true; send_skel = false;
    player.pose.health = 24;
    // First Link draw after the respawn publishes the pre-death frame; sst_frame sends it.
    marker = dead_marker; skeleton(last_drawn, 0, true); skeleton(last_drawn, 1, true);
    unsigned old_skeleton = 0, slid = 0;
    for (unsigned t = 0; t < 200; t += 16) {
        s = run(16, -900, 0);
        if (s.view == STREAMED && s.skel == dead_marker) old_skeleton++;
        if (s.view != HIDDEN && s.pos != -900) slid++;
    }
    CHECK(old_skeleton == 0);
    CHECK(slid == 0); // new presence: no slide from the death spot
    send_skel = true;
    s = run(300, -900, 0);
    CHECK(s.view == STREAMED && s.skel == -900);
}

// Quick same-area reload or a door into this room: SCENE only a few ticks after the last drawn frame, so
// the late pre-SCENE skeleton is too recent for the viewer's tick rule. The sender gate drops it.
static void quick_reload(bool gate) {
    start();
    skeleton_gate = gate;
    run(500, 0, 3);
    uint32_t last_drawn = tick & ~1u; float old_marker = marker;
    send_pose = false;
    run(100, 0, 0); // about 3 ticks without a readable Link
    scene_message(&scene);
    send_pose = true; send_skel = false;
    marker = old_marker; skeleton(last_drawn, 0, true); skeleton(last_drawn, 1, true);
    unsigned old_skeleton = 0;
    for (unsigned t = 0; t < 120; t += 16) {
        Shown s = run(16, -500, 0);
        if (s.view == STREAMED && s.skel == old_marker) old_skeleton++;
    }
    if (gate) CHECK(old_skeleton == 0);
    else CHECK(old_skeleton > 0); // the viewer's tick rule alone cannot tell a 3-tick-old frame apart
    send_skel = true;
    Shown s = run(200, -500, 0);
    CHECK(s.view == STREAMED && s.skel == -500);
    skeleton_gate = true;
}

// Void-out: the same player instance is put back at the entrance, so no SCENE is sent. A jump over
// 400 units snaps; a shorter one interpolates (documented, not a defect).
static void void_out(void) {
    start();
    run(500, 0, 0);
    Shown s = run(33, 1000, 0); s = run(200, 1000, 0);
    CHECK(s.pos == 1000 && s.view == STREAMED);
    start();
    run(500, 0, 0);
    float mid = 0;
    for (unsigned t = 0; t < 400; t += 16) { s = run(16, 1000, 0); if (s.pos != 0 && s.pos != 1000) mid = s.pos; }
    CHECK(mid == 0); // never drawn between the fall point and the entrance
    start();
    run(500, 0, 0);
    mid = 0;
    for (unsigned t = 0; t < 400; t += 16) { s = run(16, 300, 0); if (s.pos > 0 && s.pos < 300) mid = s.pos; }
    CHECK(mid > 0 && s.pos == 300); // under 400 units: slides over a few ticks, then settles
}

// Loading zone mid-animation: the sender stops sending during the load, then SCENE to another room.
static void loading_zone(void) {
    start();
    run(500, 0, 5);
    send_pose = false;
    unsigned shown_ms = 0;
    Shown s;
    for (unsigned t = 0; t < 1500; t += 16) { s = run(16, 0, 0); if (s.view != HIDDEN) shown_ms += 16; }
    CHECK(shown_ms <= 1000 + 32);
    SstScene other = scene; other.room = 3;
    scene_message(&other);
    send_pose = true;
    s = run(500, 0, 5);
    CHECK(s.view == HIDDEN); // different room: never drawn here
}

// Hands that stop being streamed (the sender's hands class is not solved any more): the viewer must not
// keep drawing the last streamed hands on a body that has moved on.
static void stale_hands(void) {
    start();
    run(500, 0, 1);
    Shown s = look();
    CHECK(s.view == STREAMED && (s.rig.classes & (1u << SST_RIG_HANDS)));
    send_aux_hands = false;
    s = run(300, 0, 1);
    CHECK(s.view == STREAMED && (s.rig.classes & (1u << SST_RIG_HEAD))); // a short gap keeps them
    s = run(1500, 0, 1);
    CHECK(s.view == STREAMED && (s.rig.classes & (1u << SST_RIG_HEAD)));
    CHECK(!(s.rig.classes & (1u << SST_RIG_HANDS)));
    send_aux_hands = true;
    s = run(200, 0, 1);
    CHECK(s.rig.classes & (1u << SST_RIG_HANDS));
}

const char *__ubsan_default_options(void);
const char *__ubsan_default_options(void) { return "halt_on_error=1:print_stacktrace=1"; }

int main(void) {
    cutscene_with_link_drawn();
    skeleton_stops_pose_continues();
    tag_follows_drawn_body();
    tag_in_own_first_person();
    death_continue_respawn();
    quick_reload(false);
    quick_reload(true);
    void_out();
    loading_zone();
    stale_hands();
    // The sender gate itself: segments at or after the floor pass, older ones (with wrap) do not.
    {
        static SstRigFrame f; uint8_t seg[SST_RIG_SEGMENT_MAX];
        memset(&f, 0, sizeof f); f.classes = 1; f.joint_count[0] = 35;
        for (unsigned i = 0; i < 35; i++) f.joints[0][i][0] = f.joints[0][i][5] = f.joints[0][i][10] = 1;
        f.tick = 5; size_t n = sst_rig_encode(&f, 0, seg, sizeof seg);
        CHECK(n && sst_rig_packet_since(seg, n, 5) && sst_rig_packet_since(seg, n, 0xfffffff0u));
        CHECK(!sst_rig_packet_since(seg, n, 6) && !sst_rig_packet_since(seg, 6, 0) && !sst_rig_packet_since(NULL, n, 0));
    }
    printf("avatar_events_test: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
