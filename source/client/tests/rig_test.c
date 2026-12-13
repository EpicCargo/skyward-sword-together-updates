// SPDX-License-Identifier: MIT
// Synthetic streamed-skeleton codec checks: no game data.
#include "../src/sst_rig.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static unsigned failures, checks;
#define CHECK(x) do { checks++; if (!(x)) { failures++; fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

static void rotation(float m[12], float yaw, float pitch, float x, float y, float z) {
    float cy = cosf(yaw), sy = sinf(yaw), cp = cosf(pitch), sp = sinf(pitch);
    // Ry * Rx
    float r[12] = {cy, sy * sp, sy * cp, x, 0, cp, -sp, y, -sy, cy * sp, cy * cp, z};
    memcpy(m, r, sizeof r);
}
static float diff(const float a[12], const float b[12]) {
    float w = 0;
    for (unsigned k = 0; k < 12; k++) w = fmaxf(w, fabsf(a[k] - b[k]));
    return w;
}
static void fill(SstRigFrame *f, uint32_t tick, float phase) {
    static const uint8_t joints[SST_RIG_CLASSES] = {35, 10, 5, 3};
    memset(f, 0, sizeof *f);
    f->tick = tick;
    f->classes = 0xf;
    for (unsigned c = 0; c < SST_RIG_CLASSES; c++) {
        f->joint_count[c] = joints[c];
        for (unsigned i = 0; i < joints[c]; i++)
            rotation(f->joints[c][i], phase + .1f * (float)i, .05f * (float)c - phase, (float)i * 3.f, 100.f + c, -(float)i);
    }
    f->part_count = 3;
    for (unsigned i = 0; i < 3; i++) {
        f->part_mesh[i] = (uint16_t)(46 + i);
        rotation(f->part[i], phase * 2 + (float)i, phase, 10.f * (float)i, 80, 5);
    }
}

// Sends the body segment of a synthetic frame; *decoded gets what the receiver stores.
static void send_body(uint16_t id, uint32_t presence, uint32_t tick, float phase, uint64_t now, SstRigFrame *decoded) {
    static SstRigFrame f;
    uint8_t seg[SST_RIG_SEGMENT_MAX];
    unsigned segment;
    fill(&f, tick, phase);
    size_t n = sst_rig_encode(&f, 0, seg, sizeof seg);
    CHECK(n > 0);
    if (decoded) CHECK(sst_rig_decode(seg, n, decoded, &segment));
    sst_rig_remote_receive(id, presence, seg, n, now);
}
// Sends the second segment (head/face/hands as in mask, parts) of a synthetic frame.
static void send_aux(uint16_t id, uint32_t presence, uint32_t tick, float phase, uint8_t mask, uint64_t now) {
    static SstRigFrame f;
    uint8_t seg[SST_RIG_SEGMENT_MAX];
    fill(&f, tick, phase);
    f.classes = (uint8_t)(1u | mask);
    size_t n = sst_rig_encode(&f, 1, seg, sizeof seg);
    CHECK(n > 0);
    sst_rig_remote_receive(id, presence, seg, n, now);
}
#define AUX_ALL 0xeu
#define HANDS (1u << SST_RIG_HANDS)
// Head/face/hands state is the same for both blend endpoints: a class the newer frame no longer has
// (expired) is not drawn from the older one, and a frame whose second segment is still on its way
// keeps the classes that were streaming instead of showing a body without head or hands.
static void aux_consistency(void) {
    static SstRigFrame a, c, out;
    fill(&a, 100, .1f); fill(&c, 102, .3f);
    c.classes = (uint8_t)(c.classes & ~HANDS); c.joint_count[SST_RIG_HANDS] = 0;
    for (float t = .1f; t < 1; t += .2f) { sst_rig_blend(&a, &c, t, &out); CHECK(out.classes == c.classes); }
    c.part_count = 0;
    sst_rig_blend(&a, &c, .25f, &out); CHECK(out.part_count == 0);

    // Hands stop streaming at tick 202; tick 230 is the last frame they are carried to, 232 drops them.
    sst_rig_remote_reset();
    for (uint32_t t = 200; t <= 234; t += 2) {
        send_body(9, 1, t, .01f * (float)t, 4000 + t, NULL);
        send_aux(9, 1, t, .01f * (float)t, t <= 200 ? AUX_ALL : (uint8_t)(AUX_ALL & ~HANDS), 4000 + t);
    }
    CHECK(sst_rig_remote_frame(9, 1, 230, 230, 0, 4240, &out) && (out.classes & HANDS));
    CHECK(sst_rig_remote_frame(9, 1, 232, 232, 0, 4240, &out) && !(out.classes & HANDS));
    for (float t = .1f; t < 1; t += .2f) { // every interpolation step between 230 and 232
        CHECK(sst_rig_remote_frame(9, 1, 230, 232, t, 4240, &out) && out.classes == 0x7);
    }
    // Their segment 1 not here yet: an expired class stays dropped.
    send_body(9, 1, 236, 2.36f, 4240, NULL);
    CHECK(sst_rig_remote_frame(9, 1, 236, 236, 0, 4240, &out) && out.classes == 0x7);

    // A gap of more than SST_RIG_AUX_TICKS: between the new tick's segment 0 and its segment 1 the
    // body keeps the head/face/hands that were streaming, then takes the new ones.
    sst_rig_remote_reset();
    send_body(9, 1, 300, .1f, 5000, NULL); send_aux(9, 1, 300, .1f, AUX_ALL, 5000);
    send_body(9, 1, 340, .5f, 5100, NULL);
    CHECK(sst_rig_remote_frame(9, 1, 340, 340, 0, 5100, &out) && out.classes == 0xf && out.part_count == 3);
    CHECK(sst_rig_remote_frame(9, 1, 300, 340, .5f, 5100, &out) && out.classes == 0xf);
    send_aux(9, 1, 340, .5f, AUX_ALL & ~HANDS, 5101);
    CHECK(sst_rig_remote_frame(9, 1, 340, 340, 0, 5101, &out) && out.classes == 0x7);
    CHECK(sst_rig_remote_frame(9, 1, 300, 340, .25f, 5101, &out) && out.classes == 0x7);
    // A newer segment 0 arrives before 340's late segment 1 would: 340 is no longer pending-newest.
    sst_rig_remote_reset();
    send_body(9, 1, 300, .1f, 5000, NULL); send_aux(9, 1, 300, .1f, AUX_ALL, 5000);
    send_body(9, 1, 340, .5f, 5100, NULL); // its segment 1 was lost
    send_body(9, 1, 342, .6f, 5110, NULL);
    CHECK(sst_rig_remote_frame(9, 1, 340, 340, 0, 5110, &out) && out.classes == 0x1);
    // Segment 1 stopped arriving altogether: the newest frame does not keep the old pieces either.
    CHECK(sst_rig_remote_frame(9, 1, 342, 342, 0, 5110, &out) && out.classes == 0x1 && !out.part_count);
    sst_rig_remote_reset();
}

static float body_diff(const SstRigFrame *a, const SstRigFrame *b) {
    float w = 0;
    for (unsigned i = 0; i < 35; i++) w = fmaxf(w, diff(a->joints[0][i], b->joints[0][i]));
    return w;
}

static void remote_regressions(void) {
    static SstRigFrame f100, f102, f104, out, want;
    // Skeletons arrive every second pose tick. The displayed pose between ticks 102 and 103 must move
    // toward the 104 skeleton instead of holding 102 and then catching up at double speed.
    sst_rig_remote_reset();
    send_body(7, 3, 100, .1f, 1000, &f100);
    send_body(7, 3, 102, .4f, 1010, &f102);
    send_body(7, 3, 104, .7f, 1020, &f104);
    CHECK(sst_rig_remote_frame(7, 3, 102, 103, .5f, 1030, &out));
    sst_rig_blend(&f102, &f104, .25f, &want);
    CHECK(body_diff(&out, &want) < 1e-5f && body_diff(&out, &f102) > 1e-3f);
    CHECK(sst_rig_remote_frame(7, 3, 101, 102, .5f, 1030, &out));
    sst_rig_blend(&f100, &f102, .75f, &want);
    CHECK(body_diff(&out, &want) < 1e-5f);
    // Equal, reversed or NaN brackets display tick_a itself, which lies between the 102 and 104 skeletons.
    sst_rig_blend(&f102, &f104, .5f, &want);
    CHECK(sst_rig_remote_frame(7, 3, 103, 103, .9f, 1030, &out) && body_diff(&out, &want) < 1e-5f);
    CHECK(sst_rig_remote_frame(7, 3, 103, 101, .9f, 1030, &out) && body_diff(&out, &want) < 1e-5f);
    CHECK(sst_rig_remote_frame(7, 3, 103, 105, NAN, 1030, &out) && body_diff(&out, &want) < 1e-5f);
    CHECK(sst_rig_remote_frame(7, 3, 102, 102, 0, 1030, &out) && body_diff(&out, &f102) == 0);
    // Past the newest: hold. Before the oldest: oldest.
    CHECK(sst_rig_remote_frame(7, 3, 110, 111, .5f, 1030, &out) && body_diff(&out, &f104) == 0);
    CHECK(sst_rig_remote_frame(7, 3, 90, 91, .5f, 1030, &out) && body_diff(&out, &f100) == 0);
    // A different presence generation never sees these frames.
    CHECK(!sst_rig_remote_frame(7, 4, 102, 103, .5f, 1030, &out));

    // A frame stamped just after the render thread read its clock is fresh, not rejected.
    CHECK(sst_rig_remote_frame(7, 3, 104, 104, 0, 1019, &out));
    CHECK(!sst_rig_remote_frame(7, 3, 104, 104, 0, 1020 + SST_RIG_FRESH_MS + 1, &out));

    // Restarted counter: the pre-restart history must not be shown as the "oldest" frame.
    static SstRigFrame f5;
    send_body(7, 3, 1000, .8f, 1035, NULL);
    send_body(7, 3, 5, .9f, 1040, &f5);
    CHECK(sst_rig_remote_frame(7, 3, 4, 4, 0, 1050, &out) && body_diff(&out, &f5) == 0);
    CHECK(sst_rig_remote_frame(7, 3, 5 + SST_RIG_FRESH_TICKS, 5 + SST_RIG_FRESH_TICKS, 0, 1050, &out) &&
          body_diff(&out, &f5) == 0);
    // A displayed tick far past the newest skeleton is stale even with a fresh receipt (a frame published
    // late across a death or load); neither the restarted nor the pre-restart history is shown.
    CHECK(!sst_rig_remote_frame(7, 3, 103, 103, 0, 1050, &out));
    CHECK(!sst_rig_remote_frame(7, 3, 6 + SST_RIG_FRESH_TICKS, 6 + SST_RIG_FRESH_TICKS, 0, 1050, &out));

    // The lifecycle soak's seed 5 sequence: live stream at 134, then two restarted counters back to
    // back (136 - 3952, 138 - 5055, wrapped below zero). Each becomes the newest stored frame and
    // is not shown on the pose at 136..140; the next pair at the pose tick is shown at once.
    static SstRigFrame f140;
    sst_rig_remote_reset();
    uint32_t newest = 0;
    send_body(3, 59, 132, .1f, 3000, NULL);
    send_body(3, 59, 134, .2f, 3064, NULL);
    CHECK(sst_rig_remote_frame(3, 59, 134, 135, .5f, 3070, &out));
    send_body(3, 59, 136u - 3952u, .3f, 3128, NULL);
    CHECK(sst_rig_remote_newest(3, 59, &newest) && newest == 136u - 3952u);
    CHECK(!sst_rig_remote_frame(3, 59, 135, 136, .2f, 3190, &out));
    send_body(3, 59, 138u - 5055u, .4f, 3192, NULL);
    CHECK(sst_rig_remote_newest(3, 59, &newest) && newest == 138u - 5055u);
    CHECK(!sst_rig_remote_frame(3, 59, 137, 138, .5f, 3200, &out));
    send_body(3, 59, 140, .5f, 3256, &f140);
    CHECK(sst_rig_remote_frame(3, 59, 140, 140, 0, 3260, &out) && body_diff(&out, &f140) == 0);
    // Just before it the lower bracket is the stored restart frame 5057 ticks back: weight ~1e-4.
    CHECK(sst_rig_remote_frame(3, 59, 139, 140, .5f, 3260, &out) && body_diff(&out, &f140) < 1e-3f);

    // Wraparound brackets interpolate across zero.
    static SstRigFrame w0, w1;
    sst_rig_remote_reset();
    send_body(8, 1, 0xfffffffeu, .2f, 2000, &w0);
    send_body(8, 1, 0, .6f, 2010, &w1);
    CHECK(sst_rig_remote_frame(8, 1, 0xffffffffu, 0, .5f, 2020, &out));
    sst_rig_blend(&w0, &w1, .75f, &want);
    CHECK(body_diff(&out, &want) < 1e-5f);

    // Players that vanished without a LEAVE must not exhaust the table for later players.
    sst_rig_remote_reset();
    for (uint16_t id = 1; id <= SST_MAX_PLAYERS; id++) send_body(id, 1, 10, .1f, 3000, NULL);
    send_body(100, 1, 10, .1f, 3000 + SST_RIG_FRESH_MS / 2, NULL);
    CHECK(!sst_rig_remote_frame(100, 1, 10, 10, 0, 3000 + SST_RIG_FRESH_MS / 2, &out)); // live peers keep their slots
    send_body(100, 1, 11, .1f, 3000 + SST_RIG_FRESH_MS + 1, NULL);
    CHECK(sst_rig_remote_frame(100, 1, 11, 11, 0, 3000 + SST_RIG_FRESH_MS + 1, &out));
    sst_rig_remote_reset();
}

// Any sanitizer report fails the test (the Makefile builds it in recover mode).
const char *__ubsan_default_options(void);
const char *__ubsan_default_options(void) { return "halt_on_error=1:print_stacktrace=1"; }

static void put_be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
// U8 archive with eight nested 127-character directories: the joined path is longer than the
// loader's 512-byte path buffer. Must be rejected without writing past it (ASan).
static void u8_deep_path_regression(void) {
    enum { DIRS = 8, NAME = 127, COUNT = 1 + DIRS + 1, ROOT = 0x20, NAMES = ROOT + COUNT * 12 };
    static uint8_t u8[NAMES + 1 + DIRS * (NAME + 1) + 16];
    memset(u8, 0, sizeof u8);
    put_be32(u8, 0x55aa382du); put_be32(u8 + 4, ROOT);
    put_be32(u8 + ROOT, 0x01000000u); put_be32(u8 + ROOT + 8, COUNT); // root directory, name ""
    uint32_t name_at = 1;
    for (unsigned i = 1; i <= DIRS; i++) {
        put_be32(u8 + ROOT + i * 12, 0x01000000u | name_at); put_be32(u8 + ROOT + i * 12 + 8, COUNT);
        memset(u8 + NAMES + name_at, 'a' + (int)i, NAME); name_at += NAME + 1;
    }
    put_be32(u8 + ROOT + (DIRS + 1) * 12, name_at); put_be32(u8 + ROOT + (DIRS + 1) * 12 + 4, 0);
    put_be32(u8 + ROOT + (DIRS + 1) * 12 + 8, 4);
    u8[NAMES + name_at] = 'x';
    CHECK(!sst_rig_load_objectpack(u8, sizeof u8));
}

int main(void) {
    SstRigFrame a, b, out;
    u8_deep_path_regression();
    unsigned segment;
    uint8_t seg[2][SST_RIG_SEGMENT_MAX];
    fill(&a, 1000, .3f);
    size_t n0 = sst_rig_encode(&a, 0, seg[0], sizeof seg[0]), n1 = sst_rig_encode(&a, 1, seg[1], sizeof seg[1]);
    CHECK(n0 > 0 && n0 <= SST_RIG_SEGMENT_MAX);
    CHECK(n1 > 0 && n1 <= SST_RIG_SEGMENT_MAX);
    CHECK(n0 == 7 + 35 * 14);
    CHECK(sst_rig_decode(seg[0], n0, &out, &segment) && segment == 0 && out.tick == 1000 && out.classes == 1);
    float worst = 0;
    for (unsigned i = 0; i < 35; i++) worst = fmaxf(worst, diff(out.joints[0][i], a.joints[0][i]));
    CHECK(worst < 2e-3f);
    CHECK(sst_rig_decode(seg[1], n1, &out, &segment) && segment == 1 && out.classes == 0xe && out.part_count == 3);
    worst = 0;
    for (unsigned c = 1; c < SST_RIG_CLASSES; c++)
        for (unsigned i = 0; i < out.joint_count[c]; i++) worst = fmaxf(worst, diff(out.joints[c][i], a.joints[c][i]));
    for (unsigned i = 0; i < 3; i++) worst = fmaxf(worst, diff(out.part[i], a.part[i]));
    CHECK(worst < 2e-3f);
    CHECK(out.part_mesh[2] == 48);

    // Malformed segments are rejected without crashing.
    for (size_t cut = 0; cut < n0; cut++) CHECK(!sst_rig_decode(seg[0], cut, &out, &segment));
    for (size_t cut = 0; cut < n1; cut++) CHECK(!sst_rig_decode(seg[1], cut, &out, &segment));
    uint8_t bad[SST_RIG_SEGMENT_MAX];
    memcpy(bad, seg[0], n0); bad[0] = 9; CHECK(!sst_rig_decode(bad, n0, &out, &segment));
    memcpy(bad, seg[0], n0); bad[6] = 2; CHECK(!sst_rig_decode(bad, n0, &out, &segment));
    memcpy(bad, seg[1], n1); bad[5] = 0; CHECK(!sst_rig_decode(bad, n1, &out, &segment));
    CHECK(!sst_rig_decode(seg[0], SST_RIG_SEGMENT_MAX + 1, &out, &segment));
    // A frame without a body has no first segment.
    SstRigFrame nobody = a; nobody.classes = 0xe;
    CHECK(sst_rig_encode(&nobody, 0, bad, sizeof bad) == 0);
    // Parts are capped to keep the segment under the host frame limit.
    SstRigFrame many = a; many.part_count = SST_RIG_MAX_PARTS;
    for (unsigned i = 0; i < SST_RIG_MAX_PARTS; i++) { many.part_mesh[i] = (uint16_t)i; memcpy(many.part[i], a.part[0], 48); }
    size_t nm = sst_rig_encode(&many, 1, bad, sizeof bad);
    CHECK(nm > 0 && nm <= SST_RIG_SEGMENT_MAX);

    // Blend: endpoints exact, midpoint between, rigid.
    fill(&b, 1002, .5f);
    sst_rig_blend(&a, &b, 0, &out); CHECK(diff(out.joints[0][4], a.joints[0][4]) == 0);
    sst_rig_blend(&a, &b, 1, &out); CHECK(diff(out.joints[0][4], b.joints[0][4]) == 0);
    sst_rig_blend(&a, &b, .5f, &out);
    CHECK(out.classes == 0xf);
    for (unsigned i = 0; i < 35; i++) {
        const float *m = out.joints[0][i];
        float d0 = m[0] * m[0] + m[4] * m[4] + m[8] * m[8];
        CHECK(fabsf(d0 - 1) < 1e-4f);
        CHECK(fabsf(m[3] - .5f * (a.joints[0][i][3] + b.joints[0][i][3])) < 1e-4f);
    }
    CHECK(diff(out.joints[0][3], a.joints[0][3]) > 1e-3f && diff(out.joints[0][3], b.joints[0][3]) > 1e-3f);

    // Remote ring: segments of one tick merge; stale/duplicate ticks are ignored. Without models, prepare is unavailable.
    sst_rig_remote_reset();
    sst_rig_remote_receive(5, 1, seg[0], n0, 100);
    sst_rig_remote_receive(5, 1, seg[1], n1, 101);
    sst_rig_remote_receive(5, 1, seg[0], n0, 102); // duplicate tick
    SstRigStats st = sst_rig_stats();
    CHECK(st.received == 1);
    sst_rig_remote_receive(0, 1, seg[0], n0, 103); // invalid id
    CHECK(sst_rig_stats().rejected >= 1);
    static SstRigPose pose;
    CHECK(!sst_rig_ready() && !sst_rig_remote_prepare(5, 1, 1000, 1000, 0, 110, &pose) && !pose.ready);
    sst_rig_remote_forget(5);
    remote_regressions();
    aux_consistency();
    // Loader rejects garbage.
    CHECK(!sst_rig_load_objectpack(seg[0], n0));
    CHECK(!sst_rig_load_brres(seg[0], n0));

    printf("rig_test: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
