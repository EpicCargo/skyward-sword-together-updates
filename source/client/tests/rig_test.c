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

int main(void) {
    SstRigFrame a, b, out;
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
    // Loader rejects garbage.
    CHECK(!sst_rig_load_objectpack(seg[0], n0));
    CHECK(!sst_rig_load_brres(seg[0], n0));

    printf("rig_test: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
