// SPDX-License-Identifier: MIT
#include "sst_skeleton.h"
#include <math.h>
#include <string.h>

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

static const double solve_lambda = 1e-3;

// Factor a U x U symmetric positive definite matrix in place (Cholesky, lower triangle).
static bool cholesky_factor(double *a, unsigned n) {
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
    return true;
}
// Solve L L^T x = b in place for each of the 12 columns of b (U x 12).
static void cholesky_substitute(const double *a, unsigned n, double (*b)[12]) {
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
}

bool sst_skeleton_model(const void *data, size_t bytes, size_t offset, SstSkelModel *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    if (!sst_mdl0_open(data, bytes, offset, &out->model) || out->model.nodes > SST_SKEL_MAX_JOINTS ||
        !sst_mdl0_influences(&out->model, out->slots, SST_MDL0_MAX_MATRICES) ||
        !sst_mdl0_envelope_nodes(&out->model, out->envelope_node, SST_SKEL_MAX_JOINTS)) return false;
    for (unsigned i = 0; i < out->model.nodes; i++) {
        SstModelNode n;
        if (!sst_mdl0_node(&out->model, i, &n)) return false;
        memcpy(out->forward[i], n.forward_bind, 48);
        memcpy(out->inverse[i], n.inverse_bind, 48);
        out->parent[i] = n.parent;
        out->direct[i] = -1;
    }
    for (unsigned s = 0; s < out->model.view_matrices; s++)
        if (out->slots[s].direct && out->slots[s].count == 1 && out->direct[out->slots[s].node[0]] < 0)
            out->direct[out->slots[s].node[0]] = (int16_t)s;
    // Everything below depends only on the model: which joints are unknown, their bind-relative
    // locals, which visible envelope slots constrain them, and the normal-equation matrix
    // lambda*I + sum(a a^T), whose Cholesky factor every solve and both passes share.
    unsigned un = 0;
    for (unsigned i = 0; i < out->model.nodes; i++) {
        if (out->direct[i] >= 0) { out->unknown_index[i] = -1; continue; }
        out->unknown_index[i] = (int8_t)un;
        out->unknown[un++] = (uint8_t)i;
        int parent = out->parent[i];
        if (parent < 0) memcpy(out->local[i], out->forward[i], 48);
        else { float pinv[12]; invert_rigid(out->forward[parent], pinv); mul(pinv, out->forward[i], out->local[i]); }
    }
    out->unknowns = (uint8_t)un;
    static double ata[SST_SKEL_MAX_JOINTS * SST_SKEL_MAX_JOINTS]; // load is single-threaded
    memset(ata, 0, sizeof ata);
    for (unsigned u = 0; u < un; u++) ata[u * un + u] += solve_lambda;
    for (unsigned s = 0; s < out->model.view_matrices; s++) {
        const SstMdl0Slot *slot = &out->slots[s];
        if (slot->direct) continue;
        double a[SST_MDL0_MAX_INFLUENCES]; unsigned ai[SST_MDL0_MAX_INFLUENCES], an = 0;
        for (unsigned k = 0; k < slot->count; k++) {
            unsigned node = slot->node[k];
            if (node >= out->model.nodes) return false;
            if (out->unknown_index[node] >= 0) { a[an] = slot->weight[k]; ai[an++] = (unsigned)out->unknown_index[node]; }
        }
        if (!an) continue; // constrains no unknown joint
        for (unsigned k = 0; k < slot->count; k++)
            if (out->unknown_index[slot->node[k]] < 0) out->known_used[slot->node[k]] = true;
        out->solve_slot[out->solve_slots++] = (uint16_t)s;
        for (unsigned i = 0; i < an; i++)
            for (unsigned j = 0; j < an; j++) ata[ai[i] * un + ai[j]] += a[i] * a[j];
    }
    out->factor_ok = cholesky_factor(ata, un);
    memcpy(out->factor, ata, sizeof out->factor);
    out->ready = true;
    return true;
}

// Mirrors sst_resource_model.c rigid()/multiply() exactly so palettes stay bit-identical to
// sst_mdl0_palettes, including which joint sets it rejects.
static bool rigid(const float a[12]) {
    for (unsigned k = 0; k < 12; k++) if (!isfinite(a[k]) || fabsf(a[k]) > 1e6f) return false;
    for (unsigned i = 0; i < 3; i++) for (unsigned j = 0; j <= i; j++) {
        double d = 0;
        for (unsigned k = 0; k < 3; k++) d += (double)a[4 * i + k] * a[4 * j + k];
        if (fabs(d - (i == j ? 1 : 0)) > .005) return false;
    }
    double det = a[0] * ((double)a[5] * a[10] - (double)a[6] * a[9]) - a[1] * ((double)a[4] * a[10] - (double)a[6] * a[8]) +
                 a[2] * ((double)a[4] * a[9] - (double)a[5] * a[8]);
    return fabs(det - 1) < .01;
}
static bool multiply_checked(const float a[12], const float b[12], float out[12]) {
    float t[12];
    for (unsigned row = 0; row < 3; row++)
        for (unsigned col = 0; col < 4; col++) {
            double x = col == 3 ? a[4 * row + 3] : 0;
            for (unsigned k = 0; k < 3; k++) x += (double)a[4 * row + k] * b[4 * k + col];
            if (!isfinite(x) || fabs(x) > 1e6) return false;
            t[4 * row + col] = (float)x;
        }
    memcpy(out, t, sizeof t);
    return true;
}
static bool overlaps(const void *a, size_t an, const void *b, size_t bn) {
    uintptr_t x = (uintptr_t)a, y = (uintptr_t)b;
    if (an > UINTPTR_MAX - x || bn > UINTPTR_MAX - y) return true;
    return x < y + bn && y < x + an;
}

// Envelope slots: the fmaf chain over the slot's influences in program order. A slot fails as soon as
// any running element is non-finite or above 1e6 (the !(|x| <= 1e6) test is exactly that, NaN
// included); checking the 12 lanes after each influence instead of after each element fails on the
// same influence, so callers see the same result. fmaf is correctly rounded, so the FMA-instruction
// build below returns the same bits as the libm call it replaces.
#define ENVELOPE_SLOTS_BODY                                                                            \
    for (unsigned s = 0; s < worlds; s++) {                                                            \
        const SstMdl0Slot *slot = &m->slots[s];                                                        \
        float r[12] = {0};                                                                             \
        if (slot->direct) memcpy(r, joints[slot->node[0]], sizeof r);                                  \
        else                                                                                           \
            for (unsigned i = 0; i < slot->count; i++) {                                               \
                float w = slot->weight[i];                                                             \
                const float *x = envelope[slot->node[i]];                                              \
                bool bad = false;                                                                      \
                for (unsigned k = 0; k < 12; k++) {                                                    \
                    r[k] = FMAF(w, x[k], r[k]);                                                        \
                    bad |= !(fabsf(r[k]) <= 1e6f);                                                     \
                }                                                                                      \
                if (bad) return false;                                                                 \
            }                                                                                          \
        if (s >= views) continue;                                                                      \
        for (unsigned k = 0; k < 12; k++) { p[s][k] = r[k]; n[s][k] = k % 4 == 3 ? 0 : r[k]; }         \
    }                                                                                                  \
    return true;
#define FMAF fmaf
static bool envelope_slots(const SstSkelModel *m, const float (*joints)[12], const float (*envelope)[12],
                           float (*p)[12], float (*n)[12], unsigned worlds, unsigned views) {
    ENVELOPE_SLOTS_BODY
}
#undef FMAF
// SST_SKEL_NO_FMA_DISPATCH: always the libm path (the test suite checks both give the same bits).
#if (defined(__x86_64__) || defined(__i386__)) && (defined(__GNUC__) || defined(__clang__)) && !defined(SST_SKEL_NO_FMA_DISPATCH)
#include <cpuid.h>
#include <stdatomic.h>
#define FMAF __builtin_fmaf
__attribute__((target("fma"))) static bool envelope_slots_fma(const SstSkelModel *m, const float (*joints)[12],
                                                              const float (*envelope)[12], float (*p)[12],
                                                              float (*n)[12], unsigned worlds, unsigned views) {
    ENVELOPE_SLOTS_BODY
}
#undef FMAF
// FMA instructions need the CPU flag and the OS saving AVX state (OSXSAVE + XCR0 SSE|AVX).
static bool cpu_fma(void) {
    static atomic_int known; // 0 unknown, 1 no, 2 yes
    int k = atomic_load_explicit(&known, memory_order_relaxed);
    if (!k) {
        unsigned a, b, c, d;
        bool yes = false;
        if (__get_cpuid(1, &a, &b, &c, &d) && (c & (1u << 12)) && (c & (1u << 27))) {
            unsigned lo, hi;
            __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
            yes = (lo & 6u) == 6u;
        }
        k = yes ? 2 : 1;
        atomic_store_explicit(&known, k, memory_order_relaxed);
    }
    return k == 2;
}
#define ENVELOPE_SLOTS(...) (cpu_fma() ? envelope_slots_fma(__VA_ARGS__) : envelope_slots(__VA_ARGS__))
#else
#define ENVELOPE_SLOTS(...) envelope_slots(__VA_ARGS__)
#endif

// Same result as sst_mdl0_palettes(&m->model, ...) but from the influences decoded at load instead
// of re-interpreting the MDL0 programs: direct slots copy a joint world; envelope slots are the
// fmaf-chained weighted sum of world*inverse_bind in program order.
bool sst_skeleton_palettes(const SstSkelModel *m, const float (*joints)[12], float (*p)[12], float (*n)[12], unsigned cap) {
    if (!m || !m->ready || !p || !n || !cap || cap > SST_MDL0_MAX_MATRICES) return false;
    size_t size = (size_t)cap * sizeof *p;
    if (overlaps(p, size, n, size) || overlaps(p, size, m, sizeof *m) || overlaps(n, size, m, sizeof *m) ||
        overlaps(p, size, m->model.data, m->model.bytes) || overlaps(n, size, m->model.data, m->model.bytes)) return false;
    unsigned nodes = m->model.nodes, views = m->model.view_matrices;
    if (joints && (overlaps(p, size, joints, (size_t)nodes * sizeof *joints) || overlaps(n, size, joints, (size_t)nodes * sizeof *joints)))
        return false;
    // Every failure leaves both outputs zeroed; success writes rows [0, views) and zeroes the rest.
    if (!joints || cap < views) goto fail;
    for (unsigned i = 0; i < nodes; i++) if (!rigid(joints[i])) goto fail;
    float envelope[SST_SKEL_MAX_JOINTS][12];
    for (unsigned i = 0; i < nodes; i++)
        if (m->envelope_node[i] && !multiply_checked(joints[i], m->inverse[i], envelope[i])) goto fail;
    if (!ENVELOPE_SLOTS(m, joints, (const float (*)[12])envelope, p, n, m->model.world_matrices, views)) goto fail;
    // Rows the slots did not write (fewer world matrices than views, or past the views).
    unsigned written = m->model.world_matrices < views ? m->model.world_matrices : views;
    memset(p + written, 0, (size_t)(cap - written) * sizeof *p);
    memset(n + written, 0, (size_t)(cap - written) * sizeof *n);
    return true;
fail:
    memset(p, 0, size); memset(n, 0, size);
    return false;
}

bool sst_skeleton_solve_palettes(const SstSkelModel *m, const float (*palette)[12], unsigned count, float (*joints)[12],
                                 float *error, float (*positions)[12], float (*normals)[12], unsigned capacity) {
    if (!m || !m->ready || !palette || !joints || count != m->model.view_matrices) return false;
    unsigned nodes = m->model.nodes;
    for (unsigned s = 0; s < count; s++) if (!finite12(palette[s])) return false;
    for (unsigned i = 0; i < nodes; i++)
        if (m->direct[i] >= 0) {
            memcpy(joints[i], palette[m->direct[i]], 48);
            orthonormalize(joints[i]);
        }
    unsigned un = m->unknowns;
    // Envelopes of directly observed joints are fixed for both passes.
    float known[SST_SKEL_MAX_JOINTS][12];
    for (unsigned i = 0; i < nodes; i++) if (m->known_used[i]) mul(joints[i], m->inverse[i], known[i]);
    // Prior for unknown nodes: parent world composed with the bind-relative local transform.
    for (unsigned pass = 0; pass < 2 && un; pass++) {
        float prior[SST_SKEL_MAX_JOINTS][12];
        for (unsigned u = 0; u < un; u++) { // unknown[] ascends, and tree order guarantees parent < node
            unsigned i = m->unknown[u];
            int parent = m->parent[i];
            if (parent < 0) memcpy(prior[i], m->local[i], 48);
            else mul(joints[parent], m->local[i], prior[i]);
            if (pass == 0) memcpy(joints[i], prior[i], 48); // children of unknowns see a usable parent
        }
        double atb[SST_SKEL_MAX_JOINTS][12] = {{0}};
        for (unsigned u = 0; u < un; u++) {
            float x0[12]; mul(prior[m->unknown[u]], m->inverse[m->unknown[u]], x0);
            for (unsigned e = 0; e < 12; e++) atb[u][e] += solve_lambda * x0[e];
        }
        for (unsigned q = 0; q < m->solve_slots; q++) {
            unsigned s = m->solve_slot[q];
            const SstMdl0Slot *slot = &m->slots[s];
            double a[SST_MDL0_MAX_INFLUENCES]; unsigned ai[SST_MDL0_MAX_INFLUENCES], an = 0;
            double rhs[12];
            for (unsigned e = 0; e < 12; e++) rhs[e] = palette[s][e];
            for (unsigned k = 0; k < slot->count; k++) {
                unsigned node = slot->node[k];
                if (m->unknown_index[node] >= 0) { a[an] = slot->weight[k]; ai[an++] = (unsigned)m->unknown_index[node]; }
                else {
                    const float *x = known[node];
                    for (unsigned e = 0; e < 12; e++) rhs[e] -= slot->weight[k] * x[e];
                }
            }
            for (unsigned i = 0; i < an; i++)
                for (unsigned e = 0; e < 12; e++) atb[ai[i]][e] += a[i] * rhs[e];
        }
        if (!m->factor_ok) return false;
        cholesky_substitute(m->factor, un, atb);
        for (unsigned u = 0; u < un; u++) {
            float x[12];
            for (unsigned e = 0; e < 12; e++) x[e] = (float)atb[u][e];
            mul(x, m->forward[m->unknown[u]], joints[m->unknown[u]]);
            orthonormalize(joints[m->unknown[u]]);
            if (!finite12(joints[m->unknown[u]])) return false;
        }
    }
    if (error || positions) {
        static float scratch_p[SST_MDL0_MAX_MATRICES][12], scratch_n[SST_MDL0_MAX_MATRICES][12];
        float (*p)[12] = positions ? positions : scratch_p, (*n)[12] = positions ? normals : scratch_n;
        unsigned cap = positions ? capacity : count;
        if (error) *error = INFINITY;
        if (!sst_skeleton_palettes(m, (const float (*)[12])joints, p, n, cap)) return false;
        if (error) {
            float worst = 0;
            for (unsigned s = 0; s < count; s++)
                for (unsigned e = 0; e < 12; e++) { float d = fabsf(p[s][e] - palette[s][e]); if (d > worst) worst = d; }
            *error = worst;
        }
    }
    return true;
}

bool sst_skeleton_solve(const SstSkelModel *m, const float (*palette)[12], unsigned count, float (*joints)[12], float *error) {
    return sst_skeleton_solve_palettes(m, palette, count, joints, error, NULL, NULL, 0);
}

bool sst_skeleton_pack(const float (*joints)[12], unsigned count, SstSkelJoint *out) {
    if (!joints || !out || count > SST_SKEL_MAX_JOINTS) return false;
    for (unsigned i = 0; i < count; i++) {
        if (!finite12(joints[i])) return false;
        double q[4]; to_quat(joints[i], q);
        if (q[3] < 0) for (unsigned k = 0; k < 4; k++) q[k] = -q[k];
        for (unsigned k = 0; k < 4; k++) out[i].q[k] = (int16_t)lrint(q[k] * 32767.0);
        for (unsigned k = 0; k < 3; k++) {
            double t = joints[i][4 * k + 3] * SST_SKEL_POS_SCALE;
            if (t > 32767 || t < -32767) return false;
            out[i].t[k] = (int16_t)lrint(t);
        }
    }
    return true;
}

bool sst_skeleton_unpack(const SstSkelJoint *in, unsigned count, float (*joints)[12]) {
    if (!in || !joints || count > SST_SKEL_MAX_JOINTS) return false;
    for (unsigned i = 0; i < count; i++) {
        double q[4], n = 0;
        for (unsigned k = 0; k < 4; k++) { q[k] = in[i].q[k] / 32767.0; n += q[k] * q[k]; }
        if (!(n > .25)) return false;
        n = sqrt(n);
        for (unsigned k = 0; k < 4; k++) q[k] /= n;
        from_quat(q, joints[i]);
        for (unsigned k = 0; k < 3; k++) joints[i][4 * k + 3] = in[i].t[k] / SST_SKEL_POS_SCALE;
    }
    return true;
}
