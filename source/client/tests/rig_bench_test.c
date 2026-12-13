// SPDX-License-Identifier: MIT
// Streamed-skeleton CPU cost and equivalence. Synthetic MDL0/BRRES built here: no game data.
// Checks that the precomputed solver, the decoded-influence palette rebuild, the per-tick solve
// reuse and the no-peer gate give bit-identical joints, palettes and packets to the previous
// implementation (kept verbatim below as the reference), and prints per-call costs.
// Timings are only meaningful from an unsanitized build (make build/rig_bench).
#include "../src/sst_rig.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static unsigned failures, checks;
#define CHECK(x) do { checks++; if (!(x)) { failures++; fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }
static uint32_t seed = 0x5eed1234u;
static uint32_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static float frand(float lo, float hi) { return lo + (hi - lo) * (float)(rnd() & 0xffffff) / (float)0xffffff; }

// ------------------------------------------------------------------ synthetic BRRES with MDL0 models
#define BRRES_BYTES (1u << 18)
static uint8_t brres_data[BRRES_BYTES];
static unsigned cursor;
static void w16(unsigned at, unsigned n) { brres_data[at] = (uint8_t)(n >> 8); brres_data[at + 1] = (uint8_t)n; }
static void w32(unsigned at, uint32_t n) { for (unsigned i = 0; i < 4; i++) brres_data[at + i] = (uint8_t)(n >> (24 - 8 * i)); }
static void wf(unsigned at, float f) { uint32_t u; memcpy(&u, &f, 4); w32(at, u); }
static unsigned take(unsigned n) { unsigned at = cursor; cursor = (cursor + n + 3u) & ~3u; return at; }
static unsigned label(const char *s) { size_t n = strlen(s) + 1; unsigned at = take((unsigned)n); memcpy(brres_data + at, s, n); return at; }
// MDL0 dictionaries: entry i at +24+16*i (name and payload relative to the dictionary).
static void dic(unsigned at, unsigned n) { w32(at, 24 + 16 * n); w32(at + 4, n); }
static void ent(unsigned at, unsigned index, const char *name, unsigned payload) {
    unsigned e = at + 24 + 16 * index;
    w32(e + 8, label(name) - at); w32(e + 12, payload - at);
}

typedef struct { unsigned nodes, views, unknowns; } Shape;
// A Link-like model: a joint tree whose every unknown_every-th joint has only a hidden (non-view)
// matrix, so it is recovered by least squares from the 2-3 influence envelope slots that fill the
// remaining view matrices. A few view slots duplicate a joint matrix (NodeTree op 6).
static Shape build_mdl0(unsigned M, const char *name, unsigned nodes, unsigned views, unsigned unknown_every) {
    unsigned slot_of[64], known = 0, unknown_list[64], un = 0;
    int parent[64];
    float local[64][3], world[64][3];
    for (unsigned i = 0; i < nodes; i++) {
        parent[i] = i ? (int)(rnd() % i) : -1;
        for (unsigned a = 0; a < 3; a++) local[i][a] = i ? frand(-12, 12) : 0;
        for (unsigned a = 0; a < 3; a++) world[i][a] = local[i][a] + (i ? world[parent[i]][a] : 0);
        if (i && i % unknown_every == unknown_every - 1) unknown_list[un++] = i;
        else slot_of[i] = known++;
    }
    const unsigned copies = 3, worlds = views + un;
    for (unsigned u = 0; u < un; u++) slot_of[unknown_list[u]] = views + u;
    // Header and info block.
    cursor = M + 0x100;
    unsigned graph = take(24 + 16 * 3), draw = take(4), table = take(4 + 4 * worlds), bones = take(24 + 16 * nodes);
    unsigned bone_at[64];
    for (unsigned i = 0; i < nodes; i++) bone_at[i] = take(0xd0);
    unsigned tree = take(5 * (nodes + copies) + 1);
    unsigned envelopes = views - known - copies;
    unsigned mix = take(5 * nodes + envelopes * (4 + 6 * 3) + 1);
    memcpy(brres_data + M, "MDL0", 4); w32(M + 8, 11);
    w32(M + 16, graph - M); w32(M + 20, bones - M); w32(M + 0x48, label(name) - M);
    unsigned info = M + 0x4c;
    w32(info, 0x40); w32(info + 4, (uint32_t)(M - info)); w32(info + 8, 2); w32(info + 28, views); brres_data[info + 32] = 1;
    w32(info + 36, table - info);
    dic(graph, 3); ent(graph, 0, "NodeTree", tree); ent(graph, 1, "NodeMix", mix); ent(graph, 2, "DrawOpa", draw); brres_data[draw] = 1;
    // Matrix table: joint and copy slots map to their joint; envelope slots are unmapped.
    w32(table, worlds);
    for (unsigned s = 0; s < worlds; s++) w32(table + 4 + 4 * s, UINT32_MAX);
    for (unsigned i = 0; i < nodes; i++) w32(table + 4 + 4 * slot_of[i], i);
    unsigned copy_node[3];
    for (unsigned c = 0; c < copies; c++) {
        do copy_node[c] = rnd() % nodes; while (slot_of[copy_node[c]] >= views);
        w32(table + 4 + 4 * (known + c), copy_node[c]);
    }
    dic(bones, nodes);
    for (unsigned i = 0; i < nodes; i++) {
        char bone_name[16]; snprintf(bone_name, sizeof bone_name, "j%02u", i);
        unsigned at = bone_at[i];
        ent(bones, i, bone_name, at);
        w32(at, 0xd0); w32(at + 4, (uint32_t)(M - at)); w32(at + 8, label(bone_name) - at); w32(at + 12, i); w32(at + 16, slot_of[i]);
        for (unsigned a = 0; a < 3; a++) { wf(at + 0x20 + 4 * a, 1); wf(at + 0x38 + 4 * a, local[i][a]); }
        w32(at + 0x5c, parent[i] < 0 ? 0 : (uint32_t)(bone_at[parent[i]] - at));
        static const float id[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        for (unsigned k = 0; k < 12; k++) { wf(at + 0x70 + 4 * k, id[k]); wf(at + 0xa0 + 4 * k, id[k]); }
        for (unsigned a = 0; a < 3; a++) { wf(at + 0x70 + 16 * a + 12, world[i][a]); wf(at + 0xa0 + 16 * a + 12, -world[i][a]); }
    }
    // NodeTree: every joint under its parent's matrix, then the view copies.
    unsigned at = tree;
    for (unsigned i = 0; i < nodes; i++) {
        brres_data[at] = 2; w16(at + 1, i); w16(at + 3, parent[i] < 0 ? 0 : slot_of[parent[i]]); at += 5;
    }
    for (unsigned c = 0; c < copies; c++) { brres_data[at] = 6; w16(at + 1, known + c); w16(at + 3, slot_of[copy_node[c]]); at += 5; }
    brres_data[at] = 1;
    // NodeMix: envelope every joint, then weighted blends. Each blend reads one hidden joint so all are observed.
    at = mix;
    for (unsigned i = 0; i < nodes; i++) { brres_data[at] = 5; w16(at + 1, slot_of[i]); w16(at + 3, i); at += 5; }
    static const float weights[][3] = {{.5f, .25f, .25f}, {.625f, .375f, 0}, {.75f, .125f, .125f}, {.375f, .5f, .125f}, {.875f, .0625f, .0625f}};
    for (unsigned e = 0; e < envelopes; e++) {
        const float *w = weights[rnd() % 5];
        unsigned count = w[2] > 0 ? 3 : 2, src[3];
        src[0] = un ? unknown_list[e % un] : rnd() % nodes;
        src[1] = parent[src[0]] >= 0 ? (unsigned)parent[src[0]] : 1;
        do src[2] = rnd() % nodes; while (src[2] == src[0] || src[2] == src[1]);
        brres_data[at] = 3; w16(at + 1, known + copies + e); brres_data[at + 3] = (uint8_t)count; at += 4;
        for (unsigned k = 0; k < count; k++) { w16(at, slot_of[src[k]]); wf(at + 2, w[k]); at += 6; }
    }
    brres_data[at] = 1;
    unsigned end = cursor;
    w32(M + 4, end - M);
    return (Shape){nodes, views, un};
}

static unsigned brres_size;
static unsigned mdl0_body, mdl0_head;
// "bres" root dictionary -> "3DModels(NW4R)" -> pl_body (35 joints, 368 view matrices like Link's body)
// and pl_head (10 joints, 24 view matrices).
static void build_brres(void) {
    memset(brres_data, 0, sizeof brres_data);
    memcpy(brres_data, "bres", 4); w16(12, 0x10);
    unsigned root = 0x10;
    memcpy(brres_data + root, "root", 4);
    unsigned rdict = root + 8, folder = 0x100;
    w32(rdict + 4, 1);
    cursor = 0x200;
    mdl0_body = 0x1000;
    Shape body = build_mdl0(mdl0_body, "pl_body", 35, 368, 4);
    mdl0_head = (cursor + 0xfff) & ~0xfffu;
    Shape head = build_mdl0(mdl0_head, "pl_head", 10, 24, 3);
    unsigned strings = cursor;
    cursor = strings;
    unsigned e = rdict + 8 + 16;
    w32(e + 8, label("3DModels(NW4R)") - rdict); w32(e + 12, folder - rdict);
    w32(folder + 4, 2);
    e = folder + 8 + 16; w32(e + 8, label("pl_body") - folder); w32(e + 12, mdl0_body - folder);
    e = folder + 8 + 32; w32(e + 8, label("pl_head") - folder); w32(e + 12, mdl0_head - folder);
    brres_size = cursor;
    CHECK(body.unknowns == 8 && head.unknowns == 3);
    CHECK(brres_size < BRRES_BYTES);
}

// ------------------------------------------------------------------ poses
static void mul12(const float a[12], const float b[12], float out[12]) {
    float t[12];
    for (unsigned r = 0; r < 3; r++)
        for (unsigned c = 0; c < 4; c++) {
            float x = c == 3 ? a[4 * r + 3] : 0;
            for (unsigned k = 0; k < 3; k++) x += a[4 * r + k] * b[4 * k + c];
            t[4 * r + c] = x;
        }
    memcpy(out, t, sizeof t);
}
// Joint worlds: bind locals with random rotations of up to `spread` radians per joint.
static void random_pose(const SstSkelModel *m, float spread, float (*joints)[12]) {
    for (unsigned i = 0; i < m->model.nodes; i++) {
        float ax = frand(-spread, spread), ay = frand(-spread, spread), az = frand(-spread, spread);
        float cx = cosf(ax), sx = sinf(ax), cy = cosf(ay), sy = sinf(ay), cz = cosf(az), sz = sinf(az);
        float local[12] = {cy * cz, sx * sy * cz - cx * sz, cx * sy * cz + sx * sz, 0,
                           cy * sz, sx * sy * sz + cx * cz, cx * sy * sz - sx * cz, 0,
                           -sy, sx * cy, cx * cy, 0};
        int p = m->parent[i];
        float bind_local[3];
        for (unsigned a = 0; a < 3; a++) bind_local[a] = m->forward[i][4 * a + 3] - (p >= 0 ? m->forward[p][4 * a + 3] : 0);
        for (unsigned a = 0; a < 3; a++) local[4 * a + 3] = bind_local[a];
        if (p < 0) { memcpy(joints[i], local, 48); joints[i][3] += frand(-50, 50); joints[i][11] += frand(-50, 50); }
        else mul12(joints[p], local, joints[i]);
    }
}
// Genuine-like input: the model's own palette of a pose, optionally with draw noise.
static bool pose_palette(const SstSkelModel *m, float spread, float noise, float (*palette)[12]) {
    static float joints[SST_SKEL_MAX_JOINTS][12], normals[SST_RIG_PALETTE][12];
    random_pose(m, spread, joints);
    if (!sst_mdl0_palettes(&m->model, (const float (*)[12])joints, m->model.nodes, palette, normals, SST_RIG_PALETTE)) return false;
    for (unsigned s = 0; s < m->model.view_matrices; s++)
        for (unsigned k = 0; k < 12; k++) palette[s][k] += frand(-noise, noise);
    return true;
}

// ------------------------------------------------------------------ previous implementation (reference)
// Verbatim copy of sst_skeleton.c before the precomputation (palette rebuild via sst_mdl0_palettes).
static void mul(const float a[12], const float b[12], float out[12]) {
    float t[12];
    for (unsigned r = 0; r < 3; r++)
        for (unsigned c = 0; c < 4; c++) {
            double x = c == 3 ? a[4 * r + 3] : 0;
            for (unsigned k = 0; k < 3; k++) x += (double)a[4 * r + k] * b[4 * k + c];
            t[4 * r + c] = (float)x;
        }
    memcpy(out, t, sizeof t);
}
static void invert_rigid(const float a[12], float out[12]) {
    float t[12];
    for (unsigned r = 0; r < 3; r++)
        for (unsigned c = 0; c < 3; c++) t[4 * r + c] = a[4 * c + r];
    for (unsigned r = 0; r < 3; r++)
        t[4 * r + 3] = -(t[4 * r] * a[3] + t[4 * r + 1] * a[7] + t[4 * r + 2] * a[11]);
    memcpy(out, t, sizeof t);
}
static bool finite12(const float a[12]) {
    for (unsigned k = 0; k < 12; k++) if (!isfinite(a[k]) || fabsf(a[k]) > 1e6f) return false;
    return true;
}
static void to_quat(const float m[12], double q[4]) {
    double tr = m[0] + m[5] + m[10];
    if (tr > 0) {
        double s = sqrt(tr + 1) * 2;
        q[3] = .25 * s; q[0] = (m[9] - m[6]) / s; q[1] = (m[2] - m[8]) / s; q[2] = (m[4] - m[1]) / s;
    } else if (m[0] > m[5] && m[0] > m[10]) {
        double s = sqrt(1 + m[0] - m[5] - m[10]) * 2;
        q[3] = (m[9] - m[6]) / s; q[0] = .25 * s; q[1] = (m[1] + m[4]) / s; q[2] = (m[2] + m[8]) / s;
    } else if (m[5] > m[10]) {
        double s = sqrt(1 + m[5] - m[0] - m[10]) * 2;
        q[3] = (m[2] - m[8]) / s; q[0] = (m[1] + m[4]) / s; q[1] = .25 * s; q[2] = (m[6] + m[9]) / s;
    } else {
        double s = sqrt(1 + m[10] - m[0] - m[5]) * 2;
        q[3] = (m[4] - m[1]) / s; q[0] = (m[2] + m[8]) / s; q[1] = (m[6] + m[9]) / s; q[2] = .25 * s;
    }
    double n = sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (!(n > 1e-12)) { q[0] = q[1] = q[2] = 0; q[3] = 1; return; }
    for (unsigned i = 0; i < 4; i++) q[i] /= n;
}
static void from_quat(const double q[4], float m[12]) {
    double x = q[0], y = q[1], z = q[2], w = q[3];
    m[0] = (float)(1 - 2 * (y * y + z * z)); m[1] = (float)(2 * (x * y - z * w)); m[2] = (float)(2 * (x * z + y * w));
    m[4] = (float)(2 * (x * y + z * w)); m[5] = (float)(1 - 2 * (x * x + z * z)); m[6] = (float)(2 * (y * z - x * w));
    m[8] = (float)(2 * (x * z - y * w)); m[9] = (float)(2 * (y * z + x * w)); m[10] = (float)(1 - 2 * (x * x + y * y));
}
// Nearest rotation via a few Newton polar iterations, then quaternion re-projection.
static void orthonormalize(float m[12]) {
    double a[9];
    for (unsigned r = 0; r < 3; r++) for (unsigned c = 0; c < 3; c++) a[3 * r + c] = m[4 * r + c];
    for (unsigned it = 0; it < 8; it++) {
        double det = a[0] * (a[4] * a[8] - a[5] * a[7]) - a[1] * (a[3] * a[8] - a[5] * a[6]) + a[2] * (a[3] * a[7] - a[4] * a[6]);
        if (!(fabs(det) > 1e-12)) break;
        double inv[9] = {(a[4] * a[8] - a[5] * a[7]) / det, (a[2] * a[7] - a[1] * a[8]) / det, (a[1] * a[5] - a[2] * a[4]) / det,
                         (a[5] * a[6] - a[3] * a[8]) / det, (a[0] * a[8] - a[2] * a[6]) / det, (a[2] * a[3] - a[0] * a[5]) / det,
                         (a[3] * a[7] - a[4] * a[6]) / det, (a[1] * a[6] - a[0] * a[7]) / det, (a[0] * a[4] - a[1] * a[3]) / det};
        for (unsigned r = 0; r < 3; r++) for (unsigned c = 0; c < 3; c++) a[3 * r + c] = .5 * (a[3 * r + c] + inv[3 * c + r]);
    }
    float t[12];
    for (unsigned r = 0; r < 3; r++) for (unsigned c = 0; c < 3; c++) t[4 * r + c] = (float)a[3 * r + c];
    double q[4]; to_quat(t, q); from_quat(q, t);
    for (unsigned r = 0; r < 3; r++) for (unsigned c = 0; c < 3; c++) m[4 * r + c] = t[4 * r + c];
}

// Solve U x U symmetric positive definite system in place (Cholesky). b is U x 12.
static bool cholesky(double *a, unsigned n, double (*b)[12]) {
    for (unsigned j = 0; j < n; j++) {
        double d = a[j * n + j];
        for (unsigned k = 0; k < j; k++) d -= a[j * n + k] * a[j * n + k];
        if (!(d > 1e-15)) return false;
        d = sqrt(d); a[j * n + j] = d;
        for (unsigned i = j + 1; i < n; i++) {
            double s = a[i * n + j];
            for (unsigned k = 0; k < j; k++) s -= a[i * n + k] * a[j * n + k];
            a[i * n + j] = s / d;
        }
    }
    for (unsigned e = 0; e < 12; e++) {
        for (unsigned i = 0; i < n; i++) {
            double s = b[i][e];
            for (unsigned k = 0; k < i; k++) s -= a[i * n + k] * b[k][e];
            b[i][e] = s / a[i * n + i];
        }
        for (int i = (int)n - 1; i >= 0; i--) {
            double s = b[i][e];
            for (unsigned k = (unsigned)i + 1; k < n; k++) s -= a[k * n + (unsigned)i] * b[k][e];
            b[i][e] = s / a[(unsigned)i * n + (unsigned)i];
        }
    }
    return true;
}

static bool ref_palettes(const SstSkelModel *m, const float (*joints)[12], float (*p)[12], float (*n)[12], unsigned cap) {
    return m && m->ready && sst_mdl0_palettes(&m->model, joints, m->model.nodes, p, n, cap);
}

static bool ref_solve(const SstSkelModel *m, const float (*palette)[12], unsigned count, float (*joints)[12], float *error) {
    if (!m || !m->ready || !palette || !joints || count != m->model.view_matrices) return false;
    unsigned nodes = m->model.nodes;
    for (unsigned s = 0; s < count; s++) if (!finite12(palette[s])) return false;
    int unknown_index[SST_SKEL_MAX_JOINTS];
    unsigned unknown[SST_SKEL_MAX_JOINTS], un = 0;
    for (unsigned i = 0; i < nodes; i++) {
        if (m->direct[i] >= 0) {
            memcpy(joints[i], palette[m->direct[i]], 48);
            orthonormalize(joints[i]);
            unknown_index[i] = -1;
        } else { unknown_index[i] = (int)un; unknown[un++] = i; }
    }
    // Prior for unknown nodes: parent world composed with the bind-relative local transform.
    for (unsigned pass = 0; pass < 2 && un; pass++) {
        float prior[SST_SKEL_MAX_JOINTS][12];
        for (unsigned i = 0; i < nodes; i++) {
            if (unknown_index[i] < 0) continue;
            int parent = m->parent[i];
            float local[12];
            if (parent < 0) memcpy(local, m->forward[i], 48);
            else { float pinv[12]; invert_rigid(m->forward[parent], pinv); mul(pinv, m->forward[i], local); }
            if (pass == 0 && parent >= 0 && unknown_index[parent] >= 0) {
                // Parent not solved yet in this pass; tree order guarantees parent < i.
            }
            if (parent < 0) memcpy(prior[i], local, 48);
            else mul(joints[parent], local, prior[i]);
            if (pass == 0) memcpy(joints[i], prior[i], 48); // children of unknowns see a usable parent
        }
        double ata[SST_SKEL_MAX_JOINTS * SST_SKEL_MAX_JOINTS] = {0};
        double atb[SST_SKEL_MAX_JOINTS][12] = {{0}};
        const double lambda = 1e-3;
        for (unsigned u = 0; u < un; u++) {
            float x0[12]; mul(prior[unknown[u]], m->inverse[unknown[u]], x0);
            ata[u * un + u] += lambda;
            for (unsigned e = 0; e < 12; e++) atb[u][e] += lambda * x0[e];
        }
        for (unsigned s = 0; s < count; s++) {
            const SstMdl0Slot *slot = &m->slots[s];
            if (slot->direct) continue;
            double a[SST_MDL0_MAX_INFLUENCES]; unsigned ai[SST_MDL0_MAX_INFLUENCES], an = 0;
            double rhs[12];
            for (unsigned e = 0; e < 12; e++) rhs[e] = palette[s][e];
            for (unsigned k = 0; k < slot->count; k++) {
                unsigned node = slot->node[k];
                if (unknown_index[node] >= 0) { a[an] = slot->weight[k]; ai[an++] = (unsigned)unknown_index[node]; }
                else {
                    float x[12]; mul(joints[node], m->inverse[node], x);
                    for (unsigned e = 0; e < 12; e++) rhs[e] -= slot->weight[k] * x[e];
                }
            }
            for (unsigned i = 0; i < an; i++) {
                for (unsigned j = 0; j < an; j++) ata[ai[i] * un + ai[j]] += a[i] * a[j];
                for (unsigned e = 0; e < 12; e++) atb[ai[i]][e] += a[i] * rhs[e];
            }
        }
        if (!cholesky(ata, un, atb)) return false;
        for (unsigned u = 0; u < un; u++) {
            float x[12];
            for (unsigned e = 0; e < 12; e++) x[e] = (float)atb[u][e];
            mul(x, m->forward[unknown[u]], joints[unknown[u]]);
            orthonormalize(joints[unknown[u]]);
            if (!finite12(joints[unknown[u]])) return false;
        }
    }
    if (error) {
        static float p[SST_MDL0_MAX_MATRICES][12], n[SST_MDL0_MAX_MATRICES][12];
        *error = INFINITY;
        if (!ref_palettes(m, joints, p, n, SST_MDL0_MAX_MATRICES)) return false;
        float worst = 0;
        for (unsigned s = 0; s < count; s++)
            for (unsigned e = 0; e < 12; e++) { float d = fabsf(p[s][e] - palette[s][e]); if (d > worst) worst = d; }
        *error = worst;
    }
    return true;
}

// ------------------------------------------------------------------ checks and costs
static bool same_bits(const void *a, const void *b, size_t n) { return !memcmp(a, b, n); }

// Solver: new == reference, bit for bit (joints, error, success), over clean, noisy and hostile inputs.
static void solver_equivalence(const SstSkelModel *m, const char *name, unsigned rounds) {
    static float palette[SST_RIG_PALETTE][12], a[SST_SKEL_MAX_JOINTS][12], b[SST_SKEL_MAX_JOINTS][12];
    static float rp[SST_MDL0_MAX_MATRICES][12], rn[SST_MDL0_MAX_MATRICES][12], fp[SST_MDL0_MAX_MATRICES][12], fn[SST_MDL0_MAX_MATRICES][12];
    unsigned identical = 0, palettes_identical = 0, solved = 0, worst_case = 0, overflow_checked = 0, overflow_rejected = 0;
    float worst = 0;
    CHECK(m->unknowns > 0 && m->solve_slots > 0 && m->factor_ok);
    for (unsigned r = 0; r < rounds; r++) {
        float spread = r % 4 == 3 ? 1.5f : .4f, noise = r % 3 == 0 ? 0 : (r % 3 == 1 ? 1e-3f : .05f);
        CHECK(pose_palette(m, spread, noise, palette));
        if (r % 17 == 5) palette[rnd() % m->model.view_matrices][rnd() % 12] = NAN; // rejected input
        if (r % 23 == 7) palette[rnd() % m->model.view_matrices][3] = 2e6f;     // out-of-range input
        memset(a, 0x55, sizeof a); memset(b, 0x55, sizeof b);
        float ea = -1, eb = -1;
        bool oka = ref_solve(m, (const float (*)[12])palette, m->model.view_matrices, a, &ea);
        bool okb = sst_skeleton_solve(m, (const float (*)[12])palette, m->model.view_matrices, b, &eb);
        if (oka == okb && same_bits(a, b, sizeof a) && same_bits(&ea, &eb, sizeof ea)) identical++;
        if (oka) { solved++; if (ea > worst) worst = ea; }
        // Palette rebuild: decoded influences == MDL0 program interpreter, outputs and rejections.
        if (r % 5 == 4) { b[rnd() % m->model.nodes][0] += .5f; }                     // not rigid: both reject
        if (r % 7 == 6) { // rigid joint whose world*inverse_bind leaves the 1e6 range: both reject
            unsigned node = 0;
            for (unsigned i = 0; i < m->model.nodes; i++) if (m->envelope_node[i] && fabsf(m->inverse[i][3]) > 1) node = i;
            static const float id[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
            memcpy(b[node], id, sizeof id);
            for (unsigned k = 0; k < 3; k++) b[node][4 * k + 3] = copysignf(1e6f, m->inverse[node][4 * k + 3]);
            worst_case++;
        }
        unsigned cap = r % 2 ? SST_RIG_PALETTE : SST_MDL0_MAX_MATRICES;
        memset(rp, 0x33, sizeof rp); memset(rn, 0x33, sizeof rn); memset(fp, 0x33, sizeof fp); memset(fn, 0x33, sizeof fn);
        bool pa = sst_mdl0_palettes(&m->model, (const float (*)[12])b, m->model.nodes, rp, rn, cap);
        bool pb = sst_skeleton_palettes(m, (const float (*)[12])b, fp, fn, cap);
        if (pa == pb && same_bits(rp, fp, sizeof rp) && same_bits(rn, fn, sizeof rn)) palettes_identical++;
        if (r % 7 == 6 && r % 5 != 4 && oka) { overflow_checked++; if (!pa && !pb) overflow_rejected++; }
    }
    CHECK(identical == rounds);
    CHECK(palettes_identical == rounds);
    CHECK(solved > rounds / 2 && worst < 2.0f);
    CHECK(overflow_checked > 0 && overflow_rejected == overflow_checked);
    // The combined solve+palettes call matches solve followed by a rebuild.
    CHECK(pose_palette(m, .4f, 1e-3f, palette));
    float e1, e2;
    CHECK(ref_solve(m, (const float (*)[12])palette, m->model.view_matrices, a, &e1));
    CHECK(sst_skeleton_solve_palettes(m, (const float (*)[12])palette, m->model.view_matrices, b, &e2, fp, fn, SST_RIG_PALETTE));
    CHECK(ref_palettes(m, (const float (*)[12])a, rp, rn, SST_RIG_PALETTE));
    CHECK(same_bits(a, b, sizeof a) && same_bits(&e1, &e2, 4) && same_bits(rp, fp, SST_RIG_PALETTE * 48) && same_bits(rn, fn, SST_RIG_PALETTE * 48));
    printf("rig_bench: %s joints=%u unknown=%u solve_slots=%u views=%u: %u/%u solves and %u/%u palettes bit-identical"
           " (%u solved, worst palette error %.4f, %u overflow cases)\n",
           name, m->model.nodes, m->unknowns, m->solve_slots, m->model.view_matrices, identical, rounds, palettes_identical, rounds,
           solved, worst, worst_case);
}

static void solver_costs(const SstSkelModel *m, const char *name) {
    static float palette[SST_RIG_PALETTE][12], joints[SST_SKEL_MAX_JOINTS][12], p[SST_RIG_PALETTE][12], n[SST_RIG_PALETTE][12];
    CHECK(pose_palette(m, .4f, 1e-3f, palette));
    const unsigned reps = 400;
    float error;
    double t = now_s();
    for (unsigned r = 0; r < reps; r++) ref_solve(m, (const float (*)[12])palette, m->model.view_matrices, joints, &error);
    double old_solve = (now_s() - t) / reps;
    t = now_s();
    for (unsigned r = 0; r < reps; r++) ref_palettes(m, (const float (*)[12])joints, p, n, SST_RIG_PALETTE);
    double old_palettes = (now_s() - t) / reps;
    t = now_s();
    for (unsigned r = 0; r < reps; r++)
        sst_skeleton_solve_palettes(m, (const float (*)[12])palette, m->model.view_matrices, joints, &error, p, n, SST_RIG_PALETTE);
    double new_solve = (now_s() - t) / reps;
    t = now_s();
    for (unsigned r = 0; r < reps; r++) sst_skeleton_palettes(m, (const float (*)[12])joints, p, n, SST_RIG_PALETTE);
    double new_palettes = (now_s() - t) / reps;
    printf("rig_bench: %s per call: sender solve+error+palette %.1f us -> %.1f us; receiver palette rebuild %.1f us -> %.1f us\n",
           name, (old_solve + old_palettes) * 1e6, new_solve * 1e6, old_palettes * 1e6, new_palettes * 1e6);
}

// ------------------------------------------------------------------ sender path (sst_rig_local_*)
enum { BODY_MESH = 6, HEAD_MESH = 15, SWORD_MESH = 30, TICKS = 24 };
static const float view_identity[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
static float tick_palette[TICKS][2][SST_RIG_PALETTE][12];

// One render frame drawing the body and head (identity camera, actor at the origin: view == canonical).
static float sword[12] = {1, 0, 0, 3, 0, 1, 0, 40, 0, 0, 1, 2};
// The head draw may carry a later tick than the body (the game thread advances it concurrently).
static void draw_frame_ticks(uint64_t frame, uint32_t tick, uint32_t head_tick, unsigned which) {
    SstPose pose = {0};
    pose.tick = tick;
    sst_rig_local_frame(frame);
    sst_rig_local_draw(BODY_MESH, &pose, view_identity, view_identity, tick_palette[which][0], 368 * 48);
    sst_rig_local_draw(SWORD_MESH, &pose, view_identity, sword, NULL, 0); // model-only part
    pose.tick = head_tick;
    sst_rig_local_draw(HEAD_MESH, &pose, view_identity, view_identity, tick_palette[which][1], 24 * 48);
}
static void draw_frame(uint64_t frame, uint32_t tick, unsigned which) { draw_frame_ticks(frame, tick, tick, which); }
static unsigned take_packets(uint8_t seg[2][SST_RIG_SEGMENT_MAX], size_t sizes[2]) { return sst_rig_local_packets(seg, sizes); }

static void sender_path(void) {
    CHECK(sst_rig_load_brres(brres_data, brres_size));
    const SstSkelModel *body = sst_rig_model(sst_rig_model_index("pl_body")), *head = sst_rig_model(sst_rig_model_index("pl_head"));
    CHECK(body && head);
    if (!body || !head) return;
    for (unsigned t = 0; t < TICKS; t++) {
        CHECK(pose_palette(body, .4f, 1e-3f, tick_palette[t][0]));
        CHECK(pose_palette(head, .4f, 1e-3f, tick_palette[t][1]));
    }
    uint8_t seg[2][SST_RIG_SEGMENT_MAX], again[2][SST_RIG_SEGMENT_MAX];
    size_t sizes[2], again_sizes[2];
    uint64_t frame = 100;
    sst_rig_set_remote_players(1);
    // Mesh models are learned on the first frame.
    draw_frame(frame++, 1, 0);
    sst_rig_local_frame(frame++);
    take_packets(seg, sizes);
    CHECK(sst_rig_mesh_model(BODY_MESH) == sst_rig_model_index("pl_body") && sst_rig_mesh_model(HEAD_MESH) == sst_rig_model_index("pl_head"));

    // Packets equal the reference solve of the same palette. Repeated frames of a tick reuse that solve
    // and publish nothing, so a packet never mixes joints and parts of two frames.
    unsigned exact = 0;
    SstRigStats before = sst_rig_stats();
    for (unsigned t = 0; t < TICKS; t++) {
        uint32_t tick = 1000 + t;
        draw_frame(frame++, tick, t);
        sst_rig_local_frame(frame++);
        unsigned n = take_packets(seg, sizes);
        sword[3] += 1; // the part moves between the two render frames of the tick
        draw_frame(frame++, tick, t); // a second render frame of the same pose tick
        sst_rig_local_frame(frame++);
        sword[3] -= 1;
        unsigned m = take_packets(again, again_sizes);
        static SstRigFrame want;
        memset(&want, 0, sizeof want);
        want.tick = tick;
        want.classes = (1u << SST_RIG_BODY) | (1u << SST_RIG_HEAD);
        want.joint_count[SST_RIG_BODY] = 35; want.joint_count[SST_RIG_HEAD] = 10;
        want.part_count = 1; want.part_mesh[0] = SWORD_MESH; memcpy(want.part[0], sword, sizeof sword);
        float e;
        CHECK(ref_solve(body, (const float (*)[12])tick_palette[t][0], 368, want.joints[SST_RIG_BODY], &e));
        CHECK(ref_solve(head, (const float (*)[12])tick_palette[t][1], 24, want.joints[SST_RIG_HEAD], &e));
        uint8_t w[2][SST_RIG_SEGMENT_MAX];
        size_t w0 = sst_rig_encode(&want, 0, w[0], sizeof w[0]), w1 = sst_rig_encode(&want, 1, w[1], sizeof w[1]);
        if (n == 2 && m == 0 && sizes[0] == w0 && sizes[1] == w1 && same_bits(seg[0], w[0], w0) && same_bits(seg[1], w[1], w1))
            exact++;
    }
    SstRigStats after = sst_rig_stats();
    CHECK(exact == TICKS);
    CHECK(after.solved - before.solved == 2u * TICKS);       // body + head, once per tick
    CHECK(after.solve_reused - before.solve_reused == 2u * TICKS);
    CHECK(after.packets - before.packets == TICKS);

    // A different palette within the same tick keeps the tick's first solve and publishes nothing new.
    draw_frame(frame++, 5000, 0);
    sst_rig_local_frame(frame++);
    CHECK(take_packets(seg, sizes) == 2);
    before = sst_rig_stats();
    draw_frame(frame++, 5000, 1);
    sst_rig_local_frame(frame++);
    CHECK(take_packets(again, again_sizes) == 0);
    // A head draw that already sees the next tick still follows the frame's first draw: both reuse.
    draw_frame_ticks(frame++, 5000, 5001, 1);
    sst_rig_local_frame(frame++);
    after = sst_rig_stats();
    CHECK(after.solved == before.solved && after.solve_reused - before.solve_reused == 4 && take_packets(again, again_sizes) == 0);
    // ... but never across a long gap of render frames, nor after a reload.
    before = sst_rig_stats();
    frame += 100;
    draw_frame(frame++, 5000, 1);
    sst_rig_local_frame(frame++);
    CHECK(sst_rig_stats().solved - before.solved == 2);

    // No remote players: nothing is solved or streamed, mesh bookkeeping stays current.
    sst_rig_set_remote_players(0);
    draw_frame(frame++, 6000, 2); // the frame that notices the departure
    sst_rig_local_frame(frame++);
    take_packets(seg, sizes);
    before = sst_rig_stats();
    for (unsigned t = 0; t < TICKS; t++) { draw_frame(frame++, 6001 + t, t); draw_frame(frame++, 6001 + t, t); }
    sst_rig_local_frame(frame++);
    after = sst_rig_stats();
    CHECK(after.solved == before.solved && after.solve_reused == before.solve_reused && after.packets == before.packets);
    CHECK(take_packets(seg, sizes) == 0);
    CHECK(sst_rig_mesh_model(BODY_MESH) >= 0);
    // A peer joins: the next frame streams the exact skeleton again.
    sst_rig_set_remote_players(1);
    draw_frame(frame++, 7000, 3);
    sst_rig_local_frame(frame++);
    CHECK(take_packets(seg, sizes) == 2);

    // Costs per render frame (body + head), 60 fps rendering of 30 Hz pose ticks.
    const unsigned reps = 300;
    double t0 = now_s();
    for (unsigned r = 0; r < reps; r++) { draw_frame(frame++, 10000 + r, r % TICKS); }
    double first = (now_s() - t0) / reps;
    t0 = now_s();
    for (unsigned r = 0; r < reps; r++) { draw_frame(frame++, 10000 + reps - 1, r % TICKS); }
    double repeat = (now_s() - t0) / reps;
    sst_rig_set_remote_players(0);
    draw_frame(frame++, 20000, 0);
    t0 = now_s();
    for (unsigned r = 0; r < reps; r++) { draw_frame(frame++, 20001 + r / 2, r % TICKS); }
    double alone = (now_s() - t0) / reps;
    // Previous sender cost per frame: two reference solves (with error) and two palette rebuilds.
    float scratch[SST_SKEL_MAX_JOINTS][12], e;
    static float p[SST_RIG_PALETTE][12], nrm[SST_RIG_PALETTE][12];
    t0 = now_s();
    for (unsigned r = 0; r < reps; r++) {
        ref_solve(body, (const float (*)[12])tick_palette[r % TICKS][0], 368, scratch, &e);
        ref_palettes(body, (const float (*)[12])scratch, p, nrm, SST_RIG_PALETTE);
        ref_solve(head, (const float (*)[12])tick_palette[r % TICKS][1], 24, scratch, &e);
        ref_palettes(head, (const float (*)[12])scratch, p, nrm, SST_RIG_PALETTE);
    }
    double old = (now_s() - t0) / reps;
    printf("rig_bench: sender per render frame (body+head): previous %.1f us every frame; now %.1f us on a new pose tick, "
           "%.1f us on a repeated tick, %.1f us with no remote players\n", old * 1e6, first * 1e6, repeat * 1e6, alone * 1e6);
    sst_rig_set_remote_players(0);
    sst_rig_unload();
}

// ------------------------------------------------------------------ receiver path (sst_rig_remote_* / sst_rig_uniform)
// Verbatim copies of the sst_rig.c placement and palette transform: the golden reference for every uniform.
static bool ref_finite_n(const float *a, unsigned n) {
    for (unsigned i = 0; i < n; i++) if (!isfinite(a[i]) || fabsf(a[i]) > 1e6f) return false;
    return true;
}
static bool ref_model_view(const SstPose *p, const float view[12], float out[12]) {
    if (!p || !view || !ref_finite_n(view, 12) || !ref_finite_n(p->pos, 3)) return false;
    float angle = p->rot[1] * (6.2831853071795864769f / 65536.0f);
    float c = cosf(angle), s = sinf(angle);
    for (unsigned i = 0; i < 3; i++) {
        out[i * 4] = view[i * 4] * c - view[i * 4 + 2] * s;
        out[i * 4 + 1] = view[i * 4 + 1];
        out[i * 4 + 2] = view[i * 4] * s + view[i * 4 + 2] * c;
        out[i * 4 + 3] = view[i * 4 + 3];
        for (unsigned j = 0; j < 3; j++) out[i * 4 + 3] += view[i * 4 + j] * p->pos[j];
    }
    return true;
}
static void ref_transform_palette(float (*dst)[12], const float (*src)[12], unsigned count, const float t[12], bool normal) {
    for (unsigned i = 0; i < count; i++) {
        float m[12];
        for (unsigned r = 0; r < 3; r++)
            for (unsigned c = 0; c < 4; c++) {
                float x = (c == 3 && !normal) ? t[4 * r + 3] : 0;
                for (unsigned k = 0; k < 3; k++) x += t[4 * r + k] * src[i][4 * k + c];
                m[4 * r + c] = (normal && c == 3) ? 0 : x;
            }
        memcpy(dst[i], m, sizeof m);
    }
}
static uint64_t fnv(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001b3ull; }
    return h;
}

// 4-player session seen from one client: 3 remote peers, 60 fps rendering of 30 Hz pose ticks.
// Per peer and frame: SKEL receive (2 segments on every other frame), prepare (bracket + blend), then the
// draws of the body (meshes 6/9/12 share the 368-matrix palette), the head and a model-only sword,
// buffers 0/3/4 for skinned meshes as the Vulkan uniform hook issues them.
enum { PEERS = 3, RX_FRAMES = 600, BODY2_MESH = 9, BODY3_MESH = 12 };
static void replay_uniform_path(SstRigPose *pose, unsigned peers, uint32_t tick, uint64_t now);
static void receiver_path(void) {
    sst_rig_remote_reset();
    CHECK(sst_rig_load_brres(brres_data, brres_size));
    const SstSkelModel *body = sst_rig_model(sst_rig_model_index("pl_body")), *head = sst_rig_model(sst_rig_model_index("pl_head"));
    CHECK(body && head);
    if (!body || !head) return;
    // Learn the mesh -> model association the way the client does: from its own draws.
    sst_rig_set_remote_players(1);
    SstPose me = {0};
    me.tick = 1;
    uint64_t frame = 50000;
    sst_rig_local_frame(frame++);
    sst_rig_local_draw(BODY_MESH, &me, view_identity, view_identity, tick_palette[0][0], 368 * 48);
    sst_rig_local_draw(BODY2_MESH, &me, view_identity, view_identity, tick_palette[0][0], 368 * 48);
    sst_rig_local_draw(BODY3_MESH, &me, view_identity, view_identity, tick_palette[0][0], 368 * 48);
    sst_rig_local_draw(SWORD_MESH, &me, view_identity, sword, NULL, 0);
    sst_rig_local_draw(HEAD_MESH, &me, view_identity, view_identity, tick_palette[0][1], 24 * 48);
    sst_rig_local_frame(frame++);
    CHECK(sst_rig_mesh_model(BODY2_MESH) == sst_rig_model_index("pl_body") && sst_rig_mesh_model(BODY3_MESH) == sst_rig_model_index("pl_body"));
    sst_rig_set_remote_players(0);

    // Encoded skeleton segments per peer and tick (the sender's genuine solves of the tick palettes).
    static uint8_t seg[PEERS][TICKS][2][SST_RIG_SEGMENT_MAX];
    static size_t seg_n[PEERS][TICKS][2];
    for (unsigned p = 0; p < PEERS; p++)
        for (unsigned t = 0; t < TICKS; t++) {
            static SstRigFrame f;
            memset(&f, 0, sizeof f);
            f.classes = (1u << SST_RIG_BODY) | (1u << SST_RIG_HEAD);
            f.joint_count[SST_RIG_BODY] = 35; f.joint_count[SST_RIG_HEAD] = 10;
            f.part_count = 1; f.part_mesh[0] = SWORD_MESH; memcpy(f.part[0], sword, sizeof sword);
            float e;
            unsigned which = (t + 5 * p) % TICKS;
            CHECK(ref_solve(body, (const float (*)[12])tick_palette[which][0], 368, f.joints[SST_RIG_BODY], &e));
            CHECK(ref_solve(head, (const float (*)[12])tick_palette[which][1], 24, f.joints[SST_RIG_HEAD], &e));
            f.tick = t; // rewritten per use below
            seg_n[p][t][0] = sst_rig_encode(&f, 0, seg[p][t][0], SST_RIG_SEGMENT_MAX);
            seg_n[p][t][1] = sst_rig_encode(&f, 1, seg[p][t][1], SST_RIG_SEGMENT_MAX);
            CHECK(seg_n[p][t][0] && seg_n[p][t][1]);
        }
    static SstRigPose pose[PEERS];
    static float uniform[368 * 12 + 32], want[368][12];
    static float pal_p[SST_RIG_PALETTE][12], pal_n[SST_RIG_PALETTE][12];
    float view[12] = {0.8f, 0, -0.6f, 10, 0, 1, 0, -120, 0.6f, 0, 0.8f, -300};
    const uint16_t skinned[] = {BODY_MESH, BODY2_MESH, BODY3_MESH, HEAD_MESH};
    double t_rx = 0, t_prepare = 0, t_uniform = 0;
    uint64_t hash = 0xcbf29ce484222325ull;
    unsigned golden = 0, golden_total = 0, drawn = 0;
    for (unsigned f = 0; f < RX_FRAMES; f++) {
        uint32_t tick = 100 + f / 2;
        uint64_t now = 1000000 + f * 16;
        double t0 = now_s();
        if (!(f & 1))
            for (unsigned p = 0; p < PEERS; p++)
                for (unsigned s = 0; s < 2; s++) {
                    uint8_t b[SST_RIG_SEGMENT_MAX];
                    memcpy(b, seg[p][tick % TICKS][s], seg_n[p][tick % TICKS][s]);
                    b[1] = (uint8_t)tick; b[2] = (uint8_t)(tick >> 8); b[3] = (uint8_t)(tick >> 16); b[4] = (uint8_t)(tick >> 24);
                    sst_rig_remote_receive((uint16_t)(2 + p), 7, b, seg_n[p][tick % TICKS][s], now);
                }
        double t1 = now_s();
        for (unsigned p = 0; p < PEERS; p++)
            sst_rig_remote_prepare((uint16_t)(2 + p), 7, tick - 3, tick - 2, (f & 1) ? .75f : .25f, now, &pose[p]);
        double t2 = now_s();
        t_rx += t1 - t0; t_prepare += t2 - t1;
        // Only the uniform calls are timed; hashing their output is not.
        for (unsigned p = 0; p < PEERS; p++) {
            SstPose remote = {0};
            remote.pos[0] = 100.0f * p; remote.pos[2] = 40.0f + f; remote.rot[1] = (int16_t)(3000 * p + 17 * f);
            for (unsigned m = 0; m < sizeof skinned / sizeof *skinned; m++) {
                unsigned count = skinned[m] == HEAD_MESH ? 24 : 368;
                double u = now_s();
                bool ok = sst_rig_uniform(&pose[p], skinned[m], &remote, view, 0, uniform, 112 + 64);
                t_uniform += now_s() - u;
                CHECK(ok);
                hash = fnv(hash, uniform, 112 + 64);
                for (unsigned buffer = 3; buffer <= 4; buffer++) {
                    u = now_s();
                    ok = sst_rig_uniform(&pose[p], skinned[m], &remote, view, buffer, uniform, count * 48);
                    t_uniform += now_s() - u;
                    CHECK(ok);
                    hash = fnv(hash, uniform, count * 48);
                    drawn++;
                }
            }
            double u = now_s();
            bool ok = sst_rig_uniform(&pose[p], SWORD_MESH, &remote, view, 0, uniform, 112 + 64);
            t_uniform += now_s() - u;
            CHECK(ok);
            hash = fnv(hash, uniform, 112 + 64);
        }
        // Golden (untimed): every 7th frame, rebuild one peer's last body/head uniforms from the reference path.
        if (f % 7 == 0) {
            unsigned p = f % PEERS;
            SstPose remote = {0};
            remote.pos[0] = 100.0f * p; remote.pos[2] = 40.0f + f; remote.rot[1] = (int16_t)(3000 * p + 17 * f);
            // A second camera (shadow/other pass) and the main one again: cached view-space palettes must follow.
            const float shadow[12] = {1, 0, 0, -40, 0, 0.6f, -0.8f, 20, 0, 0.8f, 0.6f, -500};
            for (unsigned pass = 0; pass < 3; pass++) {
            const float *cam = pass == 1 ? shadow : view;
            float mv[12];
            CHECK(ref_model_view(&remote, cam, mv));
            for (unsigned m = 0; m < sizeof skinned / sizeof *skinned; m++) {
                const SstSkelModel *model = skinned[m] == HEAD_MESH ? head : body;
                int cls = skinned[m] == HEAD_MESH ? SST_RIG_HEAD : SST_RIG_BODY;
                unsigned count = model->model.view_matrices;
                CHECK(sst_skeleton_palettes(model, (const float (*)[12])pose[p].frame.joints[cls], pal_p, pal_n, SST_RIG_PALETTE));
                for (unsigned buffer = 3; buffer <= 4; buffer++) {
                    ref_transform_palette(want, buffer == 3 ? (const float (*)[12])pal_p : (const float (*)[12])pal_n, count, mv, buffer == 4);
                    golden_total++;
                    if (sst_rig_uniform(&pose[p], skinned[m], &remote, cam, buffer, uniform, count * 48) &&
                        same_bits(uniform, want, count * 48)) golden++;
                }
            }
            }
        }
    }
    CHECK(golden == golden_total && golden_total > 0);
    printf("rig_bench: receiver golden %u/%u palette uniforms bit-identical to the reference; output hash %016llx (%u palette draws)\n",
           golden, golden_total, (unsigned long long)hash, drawn);
    printf("rig_bench: receiver per render frame, %u peers: SKEL receive+decode %.2f us, prepare (bracket+blend) %.2f us, "
           "uniforms (palette build + transforms) %.2f us, total %.2f us\n", PEERS,
           t_rx / RX_FRAMES * 1e6, t_prepare / RX_FRAMES * 1e6, t_uniform / RX_FRAMES * 1e6,
           (t_rx + t_prepare + t_uniform) / RX_FRAMES * 1e6);
    replay_uniform_path(pose, PEERS, 100 + (RX_FRAMES - 1) / 2, 1000000 + (uint64_t)(RX_FRAMES - 1) * 16);
    sst_rig_remote_reset();
    sst_rig_unload();
}

// ------------------------------------------------------------------ replay uniform hook (engine exec.c cbuf_info)
// CPU replica of the Vulkan replay uniform hook for streamed remotes. old_hook is the previous engine code
// verbatim (guest -> 64 KB stack copy -> sst_rig_uniform -> transient upload); new_hook borrows the placed
// palette for buffers 3/4 (sst_rig_uniform_palette) and keeps the stack copy for buffer 0, where guest bytes
// outside the model matrix survive. The "transient ring" is ordinary memory here, so the timings show the
// copies saved, not the write-combined upload cost of a real GPU mapping.
enum { RING_BYTES = 8u << 20 };
static uint8_t *ring;
static size_t ring_used;
static const uint8_t *transient_copy(const void *data, size_t size) {
    size_t off = (ring_used + 255) & ~(size_t)255;
    if (off + size > RING_BYTES) off = 0;
    ring_used = off + size;
    memcpy(ring + off, data, size);
    return ring + off;
}
static const uint8_t hook_zeros[0x10000];
static bool hook_failed;
static const uint8_t *old_hook(SstRigPose *rig, uint16_t mesh, const SstPose *pose, const float *view, int idx,
                               const void *guest, size_t size) {
    float m[0x10000 / sizeof(float)];
    memcpy(m, guest, size);
    if (rig && sst_rig_uniform(rig, mesh, pose, view, idx, m, size)) return transient_copy(m, size);
    hook_failed = true;
    return transient_copy(hook_zeros, size);
}
static const uint8_t *new_hook(SstRigPose *rig, uint16_t mesh, const SstPose *pose, const float *view, int idx,
                               const void *guest, size_t size) {
    if (rig && idx != 0) {
        const void *palette = sst_rig_uniform_palette(rig, mesh, pose, view, idx, size);
        if (palette) return transient_copy(palette, size);
        hook_failed = true;
        return transient_copy(hook_zeros, size);
    }
    float m[0x10000 / sizeof(float)];
    memcpy(m, guest, size);
    if (rig && sst_rig_uniform(rig, mesh, pose, view, idx, m, size)) return transient_copy(m, size);
    hook_failed = true;
    return transient_copy(hook_zeros, size);
}
typedef const uint8_t *(*Hook)(SstRigPose *, uint16_t, const SstPose *, const float *, int, const void *, size_t);
typedef struct { uint16_t mesh; int idx; size_t size; } HookDraw;
// One replay draw through a hook; returns its observable result: upload bytes, failure flag, stat deltas.
static uint64_t hook_result(Hook hook, SstRigPose *rig, const HookDraw *d, const SstPose *remote, const float *view,
                            const uint8_t *guest, uint64_t h) {
    SstRigStats before = sst_rig_stats();
    hook_failed = false;
    const uint8_t *out = hook(rig, d->mesh, remote, view, d->idx, guest, d->size);
    SstRigStats after = sst_rig_stats();
    uint64_t ok = after.uniform_ok - before.uniform_ok, denied = after.uniform_denied - before.uniform_denied;
    h = fnv(h, out, d->size);
    h = fnv(h, &hook_failed, sizeof hook_failed);
    h = fnv(h, &ok, sizeof ok); h = fnv(h, &denied, sizeof denied);
    return h;
}
static void replay_uniform_path(SstRigPose *pose, unsigned peers, uint32_t tick, uint64_t now) {
    ring = malloc(RING_BYTES);
    CHECK(ring != NULL);
    if (!ring) return;
    static uint8_t guest[0x10000], guest_b[0x10000], guest_keep[0x10000];
    for (unsigned i = 0; i < sizeof guest; i++) { guest[i] = (uint8_t)(i * 37 + 11); guest_b[i] = (uint8_t)~guest[i]; }
    memcpy(guest_keep, guest, sizeof guest);
    float view[12] = {0.8f, 0, -0.6f, 10, 0, 1, 0, -120, 0.6f, 0, 0.8f, -300};
    float bad_view[12]; memcpy(bad_view, view, sizeof view); bad_view[3] = NAN;
    // The replay's draws (buffer 0 = model matrix in cbuf 3, 3/4 = palettes) and every deny path.
    const HookDraw draws[] = {
        {BODY_MESH, 0, 176}, {BODY_MESH, 3, 368 * 48}, {BODY_MESH, 4, 368 * 48},
        {9, 0, 176}, {9, 3, 368 * 48}, {9, 4, 368 * 48}, {12, 3, 368 * 48}, {12, 4, 368 * 48},
        {HEAD_MESH, 0, 176}, {HEAD_MESH, 3, 24 * 48}, {HEAD_MESH, 4, 24 * 48}, {SWORD_MESH, 0, 176},
        {BODY_MESH, 3, 100 * 48}, {HEAD_MESH, 4, 7 * 48},                   // shorter ranges: prefix of the cache
        {BODY_MESH, 3, 369 * 48}, {HEAD_MESH, 4, 25 * 48},                  // past the model's view matrices
        {BODY_MESH, 3, 368 * 48 - 4}, {BODY_MESH, 4, 16}, {BODY_MESH, 0, 96}, // not whole matrices / too short
        {SWORD_MESH, 3, 48}, {SWORD_MESH, 4, 96}, {40, 3, 48}, {63, 4, 96}, // no skinning for this mesh
        {64, 3, 48}, {0xffff, 4, 48}, {64, 0, 176},                         // outside the mesh table
        {BODY_MESH, 3, 0x10000 - 0x10000 % 48},
    };
    enum { DRAWS = sizeof draws / sizeof *draws };
    SstRigPose idle; memset(&idle, 0, sizeof idle); // a peer without a ready skeleton
    uint64_t h_old = 0xcbf29ce484222325ull, h_new = h_old, h_new_b = h_old;
    unsigned cases = 0;
    for (unsigned round = 0; round < 40; round++) {
        float t = (float)(round % 8) / 8.0f;
        for (unsigned p = 0; p < peers; p++) {
            SstPose remote = {0};
            remote.pos[0] = 100.0f * p + round; remote.pos[2] = 40.0f; remote.rot[1] = (int16_t)(2500 * p + 311 * round);
            for (unsigned v = 0; v < 3; v++) {
                const float *cam = v == 2 ? bad_view : view;
                for (unsigned k = 0; k < DRAWS; k++)
                    for (unsigned which = 0; which < 3; which++) { // ready peer, idle peer, no rig at all
                        SstRigPose *rig = which == 0 ? &pose[p] : which == 1 ? &idle : NULL;
                        // Each hook sees the same rig cache state: both start from a fresh prepare.
                        sst_rig_remote_prepare((uint16_t)(2 + p), 7, tick - 3, tick - 2, t, now, &pose[p]);
                        h_old = hook_result(old_hook, rig, &draws[k], &remote, cam, guest, h_old);
                        sst_rig_remote_prepare((uint16_t)(2 + p), 7, tick - 3, tick - 2, t, now, &pose[p]);
                        h_new = hook_result(new_hook, rig, &draws[k], &remote, cam, guest, h_new);
                        // Different guest contents: palettes ignore them, buffer 0 keeps them outside +64..+112.
                        sst_rig_remote_prepare((uint16_t)(2 + p), 7, tick - 3, tick - 2, t, now, &pose[p]);
                        uint64_t a = hook_result(old_hook, rig, &draws[k], &remote, cam, guest_b, 0);
                        sst_rig_remote_prepare((uint16_t)(2 + p), 7, tick - 3, tick - 2, t, now, &pose[p]);
                        uint64_t b = hook_result(new_hook, rig, &draws[k], &remote, cam, guest_b, 0);
                        CHECK(a == b);
                        h_new_b = fnv(h_new_b, &b, sizeof b);
                        cases++;
                    }
            }
            // Cached draws in sequence (no prepare between): the palette cache serves later meshes.
            uint64_t seq_old = 0, seq_new = 0;
            sst_rig_remote_prepare((uint16_t)(2 + p), 7, tick - 3, tick - 2, t, now, &pose[p]);
            for (unsigned k = 0; k < DRAWS; k++) seq_old = hook_result(old_hook, &pose[p], &draws[k], &remote, view, guest, seq_old);
            sst_rig_remote_prepare((uint16_t)(2 + p), 7, tick - 3, tick - 2, t, now, &pose[p]);
            for (unsigned k = 0; k < DRAWS; k++) seq_new = hook_result(new_hook, &pose[p], &draws[k], &remote, view, guest, seq_new);
            CHECK(seq_old == seq_new);
        }
    }
    CHECK(h_old == h_new);
    CHECK(!memcmp(guest, guest_keep, sizeof guest)); // guest memory is only ever read
    printf("rig_bench: replay hook old/new %u draws (%u kinds incl. every deny path, 3 rig states, 2 guest fills): "
           "uploads, failure flags and stats %s (hash %016llx)\n", cases, (unsigned)DRAWS,
           h_old == h_new ? "identical" : "DIFFER", (unsigned long long)h_new);

    // Timing: a peer's body (3 meshes) and head per render frame, buffers 0/3/4, as the Vulkan hook sees them.
    const HookDraw frame[] = {{BODY_MESH, 0, 176}, {BODY_MESH, 3, 368 * 48}, {BODY_MESH, 4, 368 * 48},
                              {9, 0, 176}, {9, 3, 368 * 48}, {9, 4, 368 * 48},
                              {12, 0, 176}, {12, 3, 368 * 48}, {12, 4, 368 * 48},
                              {HEAD_MESH, 0, 176}, {HEAD_MESH, 3, 24 * 48}, {HEAD_MESH, 4, 24 * 48}};
    enum { FRAME_DRAWS = sizeof frame / sizeof *frame, REPEAT = 400 };
    // cold: a new pose every frame (palette build + transforms dominate); warm: the same pose and camera drawn
    // again (another pass), served from the placed-palette cache, so only the hook's own copies remain.
    double t_hook[2][2] = {{0, 0}, {0, 0}};
    volatile uint8_t sink = 0;
    for (unsigned warm = 0; warm < 2; warm++)
    for (unsigned r = 0; r < REPEAT; r++)
        for (unsigned which = 0; which < 2; which++) {
            Hook hook = which ? new_hook : old_hook;
            if (!warm || !r)
                for (unsigned p = 0; p < peers; p++)
                    sst_rig_remote_prepare((uint16_t)(2 + p), 7, tick - 3, tick - 2, (r & 1) ? .75f : .25f, now, &pose[p]);
            unsigned at = warm ? 0 : r;
            double t0 = now_s();
            for (unsigned p = 0; p < peers; p++) {
                SstPose remote = {0};
                remote.pos[0] = 100.0f * p; remote.pos[2] = 40.0f + at; remote.rot[1] = (int16_t)(3000 * p + 17 * at);
                for (unsigned k = 0; k < FRAME_DRAWS; k++)
                    sink ^= hook(&pose[p], frame[k].mesh, &remote, view, frame[k].idx, guest, frame[k].size)[frame[k].size - 1];
            }
            t_hook[warm][which] += now_s() - t0;
        }
    (void)sink;
    printf("rig_bench: replay hook per render frame, %u peers x %u draws: new pose old %.2f us -> new %.2f us; "
           "cached pose (hook copies only) old %.2f us -> new %.2f us\n", peers, (unsigned)FRAME_DRAWS,
           t_hook[0][0] / REPEAT * 1e6, t_hook[0][1] / REPEAT * 1e6, t_hook[1][0] / REPEAT * 1e6, t_hook[1][1] / REPEAT * 1e6);
    free(ring); ring = NULL;
}

// Rig aux expiry: 3 peers send the body segment every tick, but their head/parts segment lags
// (peer 2: every tick, peer 3: every 20 ticks, peer 4: every 45 ticks, beyond SST_RIG_AUX_TICKS).
// Times SKEL receive with the expiry pass live, and hashes what the blend shows (classes, counts).
static void aux_expiry_path(void) {
    sst_rig_remote_reset();
    static SstRigFrame f;
    memset(&f, 0, sizeof f);
    f.classes = (1u << SST_RIG_BODY) | (1u << SST_RIG_HEAD);
    f.joint_count[SST_RIG_BODY] = 35; f.joint_count[SST_RIG_HEAD] = 10;
    for (unsigned c = 0; c < 2; c++) for (unsigned j = 0; j < f.joint_count[c]; j++) { f.joints[c][j][0] = 1; f.joints[c][j][5] = 1; f.joints[c][j][10] = 1; f.joints[c][j][3] = (float)j; }
    f.part_count = 1; f.part_mesh[0] = SWORD_MESH; f.part[0][0] = f.part[0][5] = f.part[0][10] = 1;
    static uint8_t seg[2][SST_RIG_SEGMENT_MAX]; size_t seg_n[2];
    seg_n[0] = sst_rig_encode(&f, 0, seg[0], SST_RIG_SEGMENT_MAX); seg_n[1] = sst_rig_encode(&f, 1, seg[1], SST_RIG_SEGMENT_MAX);
    CHECK(seg_n[0] && seg_n[1]);
    static const unsigned every[3] = {1, 20, 45};
    uint64_t hash = 0xcbf29ce484222325ull; double t_rx = 0; unsigned with_head = 0, without_head = 0;
    for (unsigned k = 0; k < 600; k++) {
        uint32_t tick = 100 + k; uint64_t now = 2000000 + k * 33;
        double t0 = now_s();
        for (unsigned p = 0; p < 3; p++)
            for (unsigned s2 = 0; s2 < 2; s2++) {
                if (s2 == 1 && tick % every[p]) continue;
                uint8_t b[SST_RIG_SEGMENT_MAX];
                memcpy(b, seg[s2], seg_n[s2]);
                b[1] = (uint8_t)tick; b[2] = (uint8_t)(tick >> 8); b[3] = (uint8_t)(tick >> 16); b[4] = (uint8_t)(tick >> 24);
                sst_rig_remote_receive((uint16_t)(2 + p), 7, b, seg_n[s2], now);
            }
        t_rx += now_s() - t0;
        for (unsigned p = 0; p < 3; p++) {
            static SstRigFrame out;
            bool ok = sst_rig_remote_frame((uint16_t)(2 + p), 7, tick - 1, tick, 0.5f, now, &out);
            hash = fnv(hash, &ok, 1);
            if (!ok) continue;
            hash = fnv(hash, &out.tick, 4); hash = fnv(hash, &out.classes, 1); hash = fnv(hash, out.joint_count, sizeof out.joint_count);
            hash = fnv(hash, &out.part_count, 1);
            if (out.classes & (1u << SST_RIG_HEAD)) with_head++; else without_head++;
        }
    }
    CHECK(with_head > 600 && without_head > 100); // the lagging peers really lose their stale head
    printf("rig_bench: aux expiry, 3 peers with lagging head segments: SKEL receive %.2f us per 30 Hz tick, "
           "%u/%u shown frames without a stale head, hash %016llx\n", t_rx / 600 * 1e6, without_head, with_head + without_head,
           (unsigned long long)hash);
    sst_rig_remote_reset();
}

int main(int argc, char **argv) {
    unsigned rounds = argc > 1 ? (unsigned)atoi(argv[1]) : 200;
    build_brres();
    static SstSkelModel body, head;
    CHECK(sst_skeleton_model(brres_data, brres_size, mdl0_body, &body));
    CHECK(sst_skeleton_model(brres_data, brres_size, mdl0_head, &head));
    if (body.ready && head.ready) {
        solver_equivalence(&body, "body", rounds);
        solver_equivalence(&head, "head", rounds);
        solver_costs(&body, "body");
        solver_costs(&head, "head");
    }
    sender_path();
    receiver_path();
    aux_expiry_path();
    printf("rig_bench_test: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
