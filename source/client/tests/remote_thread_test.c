// SPDX-License-Identifier: MIT
// ThreadSanitizer test of the remote-avatar path, driven from the threads the engine uses:
//   render  - the guest thread that runs nvnQueueSubmitCommands -> backend_execute (exec.c:
//             sst_remote_frame, body sst_remote_network_sample, sst_rig_remote_prepare/uniform,
//             sst_remote_carry_drawn/body_drawn, sst_rig_local_frame/draw, sst_avatar_note_local) and
//             nvnQueuePresentTexture -> backend_present (menu.mm sst_overlay_draw, sst_frame:
//             sst_rig_local_packets, sst_avatar_local_equipment).
//   guest   - the game's actor thread: the carried-object execute override in
//             hle/sst_prop_bridge.h calls sst_remote_carry_displayed.
//   net     - sst_net's socket thread: player table, sst_rig_remote_receive/forget,
//             sst_rig_set_remote_players.
//   loader  - exec.c's detached romfs thread: sst_rig_load_* publishing the models.
//   main    - RT_ON_RESET teardown: sst_remote_reset after every other thread was joined.
// No sockets, game data or windows: the Link models are the synthetic BRRES of rig_bench_test.c.
// `--canary` also calls sst_remote_network_sample from the guest thread, which the engine never
// does: TSan must report that, proving the run can see the frame_*/slots state at all.
// Build/run: make tsan-test (clang -fsanitize=thread; see the Makefile note).
#define main rig_bench_main
#include "rig_bench_test.c"
#undef main
#include "../src/sst_remote.h"
#include "../src/sst_avatar.h"
#include "../src/sst_overlay.h"
#include "../src/sst_game.h"
#include "../src/sst_world.h"
#include <pthread.h>
#include <stdatomic.h>
#include <unistd.h>

// ---- thread-safe stand-ins for sst_net / sst_game / sst_world / ImGui
static const SstScene scene = {.stage = "F001r", .room = 1, .layer = 1, .entrance = 3};
static atomic_uint generation = 7;
static pthread_mutex_t players_mu = PTHREAD_MUTEX_INITIALIZER;
static SstPlayer player;
uint64_t sst_now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}
uint32_t sst_net_generation(void) { return atomic_load(&generation); }
SstStatus sst_net_status(char *why, int size) { (void)why; (void)size; return SST_ONLINE; }
int sst_net_players(SstPlayer *out, int capacity) {
    int n = 0;
    pthread_mutex_lock(&players_mu);
    if (capacity > 0 && player.active) out[n++] = player;
    pthread_mutex_unlock(&players_mu);
    return n;
}
bool sst_animation_clip(uint16_t clip, float *length, bool *loop) {
    (void)clip; if (length) *length = 0; if (loop) *loop = false; return false;
}
SstSettings g_sst = {.show_names = true, .show_avatars = true};
SstLocal sst_game_local(void) {
    return (SstLocal){.valid = true, .scene = scene, .pose = {.health = 24, .max_health = 24}};
}
uint8_t sst_world_pose_flags(void) { return 0; }
bool sst_world_trial_stage(const char *stage) { (void)stage; return false; }
static unsigned labels; // render thread only
void sst_draw_text(float x, float y, unsigned col, const char *text) { (void)x; (void)y; (void)col; (void)text; labels++; }
void sst_draw_rect_filled(float x, float y, float w, float h, unsigned col) { (void)x; (void)y; (void)w; (void)h; (void)col; }

// ---- shared inputs, built before any thread starts
enum { PEER = 2, PRESENCE = 11, SEGMENTS = 8, RENDER_FRAMES = 900 };
static uint8_t seg[SEGMENTS][2][SST_RIG_SEGMENT_MAX];
static size_t seg_n[SEGMENTS][2];
static atomic_bool stop, canary;
static atomic_uint guest_carry_hits, guest_display_hits, canary_samples;
static atomic_bool loaded;
static atomic_uint frames_done;

static void *loader_thread(void *unused) {
    (void)unused;
    // Render frames run (and poll sst_rig_ready) before the models arrive, as after a boot.
    while (atomic_load(&frames_done) < 40) usleep(1000);
    atomic_store(&loaded, sst_rig_load_brres(brres_data, brres_size)); // CHECK() counters are main-thread only
    return NULL;
}

static void *net_thread(void *unused) {
    (void)unused;
    for (uint32_t tick = 1; !atomic_load(&stop); tick++) {
        uint64_t now = sst_now_ms();
        pthread_mutex_lock(&players_mu);
        player.pose.tick = tick;
        player.pose.pos[0] = (float)(tick % 400);
        player.pose.rot[1] = (uint16_t)(tick * 97);
        // Alternate carrying (small-carry context) and empty-handed in long runs.
        player.pose.equip_flags = (tick / 120) & 1 ? SST_POSE_CONTEXT_SMALL_CARRY : 0;
        player.pose_time_ms = now;
        if (tick % 700 == 0) player.presence_generation++; // a re-JOIN: new incarnation
        uint32_t presence = player.presence_generation;
        pthread_mutex_unlock(&players_mu);
        if (tick % 900 == 0) atomic_fetch_add(&generation, 1); // reconnect: render resets its state
        sst_rig_set_remote_players(1);
        if (tick % 2 == 0)
            for (unsigned s = 0; s < 2; s++) {
                uint8_t b[SST_RIG_SEGMENT_MAX];
                size_t n = seg_n[tick % SEGMENTS][s];
                memcpy(b, seg[tick % SEGMENTS][s], n);
                b[1] = (uint8_t)tick; b[2] = (uint8_t)(tick >> 8); b[3] = (uint8_t)(tick >> 16); b[4] = (uint8_t)(tick >> 24);
                sst_rig_remote_receive(PEER, presence, b, n, now);
            }
        if (tick % 500 == 0) sst_rig_remote_forget(PEER);
        usleep(1000);
    }
    return NULL;
}

static void *guest_thread(void *unused) {
    (void)unused;
    while (!atomic_load(&stop)) {
        pthread_mutex_lock(&players_mu);
        uint32_t presence = player.presence_generation;
        pthread_mutex_unlock(&players_mu);
        SstPose out;
        if (sst_remote_carry_displayed(&scene, PEER, presence, &out)) atomic_fetch_add(&guest_carry_hits, 1);
        if (sst_remote_displayed(&scene, PEER, presence, &out)) atomic_fetch_add(&guest_display_hits, 1);
        if (atomic_load(&canary)) {
            SstRemote peers[SST_MAX_PLAYERS];
            if (sst_remote_network_sample(&scene, peers, SST_MAX_PLAYERS)) atomic_fetch_add(&canary_samples, 1);
        }
        usleep(700);
    }
    return NULL;
}

// One presented frame, in the order exec.c / device.c / menu.mm run it.
static unsigned peers_seen, rig_prepared, rig_uniforms, carry_receipts, ready_frames;
static void render_frame(uint64_t frame) {
    static SstRigPose pose[SST_MAX_PLAYERS];
    float view[12] = {0.8f, 0, -0.6f, 10, 0, 1, 0, -120, 0.6f, 0, 0.8f, -300};
    uint64_t now = sst_now_ms();
    // backend_execute: frame snapshot, then the Link draws.
    sst_remote_frame(&scene, frame);
    bool ready = sst_rig_ready();
    ready_frames += ready;
    sst_rig_local_frame(frame);
    if (ready) {
        SstPose me = {.tick = (uint32_t)frame, .health = 24, .max_health = 24};
        sst_rig_local_draw(BODY_MESH, &me, view_identity, view_identity, tick_palette[frame % TICKS][0], 368 * 48);
        sst_rig_local_draw(HEAD_MESH, &me, view_identity, view_identity, tick_palette[frame % TICKS][1], 24 * 48);
        sst_rig_local_draw(SWORD_MESH, &me, view_identity, sword, NULL, 0);
    }
    sst_avatar_note_local(BODY_MESH, frame);
    SstRemote remote[SST_MAX_PLAYERS];
    int n = sst_remote_network_sample(&scene, remote, SST_MAX_PLAYERS);
    peers_seen += n > 0;
    for (int i = 0; i < n; i++) {
        if (sst_rig_remote_prepare(remote[i].id, remote[i].presence_generation, remote[i].tick_a, remote[i].tick_c,
                                   remote[i].tick_t, now, &pose[i])) {
            rig_prepared++;
            if (sst_rig_uniform_palette(&pose[i], BODY_MESH, &remote[i].pose, view, 3, 368 * 48)) rig_uniforms++;
        }
        bool carry = (remote[i].pose.equip_flags & SST_POSE_CONTEXT_MASK) == SST_POSE_CONTEXT_SMALL_CARRY;
        sst_remote_carry_drawn(&scene, &remote[i], carry ? &remote[i].pose : NULL);
        carry_receipts += carry;
        sst_remote_body_drawn(&scene, &remote[i]); // skinned body draw receipt: the name tag follows it
    }
    // backend_present: name labels, then sst_frame.
    SstCamera camera = {.screen_w = 1280, .screen_h = 720};
    camera.view_proj[0] = camera.view_proj[5] = camera.view_proj[10] = camera.view_proj[15] = 1e-3f;
    camera.view_proj[15] = 1;
    sst_overlay_draw(&camera);
    uint8_t packets[2][SST_RIG_SEGMENT_MAX];
    size_t sizes[2];
    (void)sst_rig_local_packets(packets, sizes);
    (void)sst_avatar_local_equipment();
    (void)sst_rig_stats();
}

static void *render_thread(void *unused) {
    (void)unused;
    for (uint64_t frame = 1; frame <= RENDER_FRAMES; frame++) {
        render_frame(frame);
        atomic_store(&frames_done, (unsigned)frame);
        usleep(1000);
    }
    atomic_store(&stop, true);
    return NULL;
}

int main(int argc, char **argv) {
    atomic_store(&canary, argc > 1 && !strcmp(argv[1], "--canary"));
    build_brres();
    static SstSkelModel body, head;
    CHECK(sst_skeleton_model(brres_data, brres_size, mdl0_body, &body));
    CHECK(sst_skeleton_model(brres_data, brres_size, mdl0_head, &head));
    if (!body.ready || !head.ready) { fprintf(stderr, "synthetic models unavailable\n"); return 1; }
    for (unsigned t = 0; t < TICKS; t++) {
        CHECK(pose_palette(&body, .4f, 1e-3f, tick_palette[t][0]));
        CHECK(pose_palette(&head, .4f, 1e-3f, tick_palette[t][1]));
    }
    for (unsigned s = 0; s < SEGMENTS; s++) {
        static SstRigFrame f;
        memset(&f, 0, sizeof f);
        f.classes = (1u << SST_RIG_BODY) | (1u << SST_RIG_HEAD);
        f.joint_count[SST_RIG_BODY] = 35; f.joint_count[SST_RIG_HEAD] = 10;
        f.part_count = 1; f.part_mesh[0] = SWORD_MESH; memcpy(f.part[0], sword, sizeof sword);
        float e;
        CHECK(ref_solve(&body, (const float (*)[12])tick_palette[s][0], 368, f.joints[SST_RIG_BODY], &e));
        CHECK(ref_solve(&head, (const float (*)[12])tick_palette[s][1], 24, f.joints[SST_RIG_HEAD], &e));
        seg_n[s][0] = sst_rig_encode(&f, 0, seg[s][0], SST_RIG_SEGMENT_MAX);
        seg_n[s][1] = sst_rig_encode(&f, 1, seg[s][1], SST_RIG_SEGMENT_MAX);
        CHECK(seg_n[s][0] && seg_n[s][1]);
    }
    player = (SstPlayer){.active = true, .id = PEER, .presence_generation = PRESENCE, .has_pose = true, .scene = scene,
                         .pose = {.health = 24, .max_health = 24, .anim_id = 26}, .pose_time_ms = sst_now_ms()};
    strcpy(player.name, "Peer");

    pthread_t render, guest, net, loader;
    CHECK(!pthread_create(&net, NULL, net_thread, NULL));
    CHECK(!pthread_create(&loader, NULL, loader_thread, NULL));
    CHECK(!pthread_create(&guest, NULL, guest_thread, NULL));
    CHECK(!pthread_create(&render, NULL, render_thread, NULL));
    pthread_join(render, NULL);
    pthread_join(guest, NULL);
    pthread_join(net, NULL);
    pthread_join(loader, NULL);
    // RT_ON_RESET teardown: every guest thread joined, then the reset hooks on the main thread.
    sst_remote_reset();
    sst_avatar_equipment_reset();
    sst_rig_remote_reset();

    CHECK(atomic_load(&loaded));
    // Not vacuous: every cross-thread handoff actually carried data during the run.
    CHECK(ready_frames > 0 && ready_frames < RENDER_FRAMES); // models published mid-run
    CHECK(peers_seen > RENDER_FRAMES / 2);
    CHECK(rig_prepared > 0 && rig_uniforms > 0);
    CHECK(carry_receipts > 0 && labels > 0);
    CHECK(atomic_load(&guest_display_hits) > 0 && atomic_load(&guest_carry_hits) > 0);
    printf("remote_thread_test%s: %u frames (%u with models), peers %u, rig prepared %u/uniform %u, carry receipts %u, "
           "labels %u, guest display %u/carry %u%s; %u checks, %u failures\n",
           atomic_load(&canary) ? " --canary" : "", RENDER_FRAMES, ready_frames, peers_seen, rig_prepared, rig_uniforms,
           carry_receipts, labels, atomic_load(&guest_display_hits), atomic_load(&guest_carry_hits),
           atomic_load(&canary) ? "" : "", checks, failures);
    if (atomic_load(&canary)) printf("canary: %u off-thread samples\n", atomic_load(&canary_samples));
    return failures != 0;
}
