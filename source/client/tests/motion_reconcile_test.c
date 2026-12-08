// SPDX-License-Identifier: MIT
// Follower enemy reconciliation: native animation is kept unless the owner diverges.
#include "../src/sst_enemy_motion.h"
#include <math.h>
#include <stdio.h>
static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; fprintf(stderr, "FAIL %d %s\n", __LINE__, #x); } } while (0)
static float dist(const float a[3], const float b[3]) { float s = 0; for (int i = 0; i < 3; i++) s += (a[i]-b[i])*(a[i]-b[i]); return sqrtf(s); }
int main(void) {
    float native[3] = {100, 0, 100}, out[3];
    float near[3] = {130, 0, 100}, mid[3] = {300, 0, 100}, far[3] = {1000, 0, 100}, nan3[3] = {NAN, 0, 0};
    CHECK(sst_motion_reconcile(native, near, out) == SST_MOTION_KEEP && dist(out, native) == 0);
    CHECK(sst_motion_reconcile(native, mid, out) == SST_MOTION_NUDGE);
    CHECK(dist(out, mid) < dist(native, mid) && dist(out, native) < 50);
    CHECK(sst_motion_reconcile(native, far, out) == SST_MOTION_SNAP && dist(out, far) == 0);
    CHECK(sst_motion_reconcile(native, nan3, out) == SST_MOTION_SNAP);
    // Repeated nudges converge to the dead-zone edge without overshoot or oscillation.
    float p[3] = {100, 0, 100}, prev = dist(p, mid);
    for (int t = 0; t < 400; t++) {
        float next[3]; SstMotionReconcile m = sst_motion_reconcile(p, mid, next);
        for (int i = 0; i < 3; i++) p[i] = next[i];
        float d = dist(p, mid);
        CHECK(d <= prev + 1e-3f); prev = d;
        if (m == SST_MOTION_KEEP) break;
    }
    CHECK(prev <= SST_MOTION_DEADZONE + 1.0f && prev >= SST_MOTION_DEADZONE - 1.0f);
    printf("motion_reconcile_test: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
