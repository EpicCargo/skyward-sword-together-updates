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

bool sst_skeleton_model(const void *data, size_t bytes, size_t offset, SstSkelModel *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    if (!sst_mdl0_open(data, bytes, offset, &out->model) || out->model.nodes > SST_SKEL_MAX_JOINTS ||
        !sst_mdl0_influences(&out->model, out->slots, SST_MDL0_MAX_MATRICES)) return false;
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
    out->ready = true;
    return true;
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

bool sst_skeleton_palettes(const SstSkelModel *m, const float (*joints)[12], float (*p)[12], float (*n)[12], unsigned cap) {
    return m && m->ready && sst_mdl0_palettes(&m->model, joints, m->model.nodes, p, n, cap);
}

bool sst_skeleton_solve(const SstSkelModel *m, const float (*palette)[12], unsigned count, float (*joints)[12], float *error) {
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
        if (!sst_skeleton_palettes(m, joints, p, n, SST_MDL0_MAX_MATRICES)) return false;
        float worst = 0;
        for (unsigned s = 0; s < count; s++)
            for (unsigned e = 0; e < 12; e++) { float d = fabsf(p[s][e] - palette[s][e]); if (d > worst) worst = d; }
        *error = worst;
    }
    return true;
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
