// SPDX-License-Identifier: MIT
#include "sst_rig.h"
#include <math.h>
#include <stdio.h>
#include <time.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------- matrices
static void mul(const float a[12], const float b[12], float out[12]) {
    float t[12];
    for (unsigned r = 0; r < 3; r++)
        for (unsigned c = 0; c < 4; c++) {
            float x = c == 3 ? a[4 * r + 3] : 0;
            for (unsigned k = 0; k < 3; k++) x += a[4 * r + k] * b[4 * k + c];
            t[4 * r + c] = x;
        }
    memcpy(out, t, sizeof t);
}
static void inverse(const float m[12], float out[12]) {
    float t[12];
    for (unsigned i = 0; i < 3; i++) {
        for (unsigned j = 0; j < 3; j++) t[i * 4 + j] = m[j * 4 + i];
        t[i * 4 + 3] = 0;
        for (unsigned j = 0; j < 3; j++) t[i * 4 + 3] -= m[j * 4 + i] * m[j * 4 + 3];
    }
    memcpy(out, t, sizeof t);
}
static bool finite_n(const float *a, unsigned n) {
    for (unsigned i = 0; i < n; i++) if (!isfinite(a[i]) || fabsf(a[i]) > 1e6f) return false;
    return true;
}
// Same placement as the animation service: view * translate(pos) * rotateY(yaw).
static bool model_view(const SstPose *p, const float view[12], float out[12]) {
    if (!p || !view || !finite_n(view, 12) || !finite_n(p->pos, 3)) return false;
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
static void transform_palette(float (*dst)[12], const float (*src)[12], unsigned count, const float t[12], bool normal) {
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
static void quat_of(const float m[12], float q[4]) {
    float tr = m[0] + m[5] + m[10];
    if (tr > 0) { float s = sqrtf(tr + 1) * 2; q[3] = .25f * s; q[0] = (m[9] - m[6]) / s; q[1] = (m[2] - m[8]) / s; q[2] = (m[4] - m[1]) / s; }
    else if (m[0] > m[5] && m[0] > m[10]) { float s = sqrtf(1 + m[0] - m[5] - m[10]) * 2; q[3] = (m[9] - m[6]) / s; q[0] = .25f * s; q[1] = (m[1] + m[4]) / s; q[2] = (m[2] + m[8]) / s; }
    else if (m[5] > m[10]) { float s = sqrtf(1 + m[5] - m[0] - m[10]) * 2; q[3] = (m[2] - m[8]) / s; q[0] = (m[1] + m[4]) / s; q[1] = .25f * s; q[2] = (m[6] + m[9]) / s; }
    else { float s = sqrtf(1 + m[10] - m[0] - m[5]) * 2; q[3] = (m[4] - m[1]) / s; q[0] = (m[2] + m[8]) / s; q[1] = (m[6] + m[9]) / s; q[2] = .25f * s; }
}
static void mat_of(const float q[4], float m[12]) {
    float x = q[0], y = q[1], z = q[2], w = q[3];
    m[0] = 1 - 2 * (y * y + z * z); m[1] = 2 * (x * y - z * w); m[2] = 2 * (x * z + y * w);
    m[4] = 2 * (x * y + z * w); m[5] = 1 - 2 * (x * x + z * z); m[6] = 2 * (y * z - x * w);
    m[8] = 2 * (x * z - y * w); m[9] = 2 * (y * z + x * w); m[10] = 1 - 2 * (x * x + y * y);
}
static void blend_matrix(const float a[12], const float c[12], float t, float out[12]) {
    float qa[4], qc[4], q[4];
    quat_of(a, qa); quat_of(c, qc);
    float dot = qa[0] * qc[0] + qa[1] * qc[1] + qa[2] * qc[2] + qa[3] * qc[3];
    if (dot < 0) { for (unsigned k = 0; k < 4; k++) qc[k] = -qc[k]; dot = -dot; }
    float n = 0;
    for (unsigned k = 0; k < 4; k++) { q[k] = qa[k] + (qc[k] - qa[k]) * t; n += q[k] * q[k]; } // nlerp
    n = sqrtf(n);
    if (!(n > 1e-6f)) { memcpy(out, a, 48); return; }
    for (unsigned k = 0; k < 4; k++) q[k] /= n;
    mat_of(q, out);
    for (unsigned r = 0; r < 3; r++) out[4 * r + 3] = a[4 * r + 3] + (c[4 * r + 3] - a[4 * r + 3]) * t;
}

// ---------------------------------------------------------------- resources
static const char *const model_names[SST_RIG_MODELS] = {"pl_body", "al", "pl_head", "al_head", "al_face", "pl_hands", "al_hands"};
static const int model_classes[SST_RIG_MODELS] = {SST_RIG_BODY, SST_RIG_BODY, SST_RIG_HEAD, SST_RIG_HEAD, SST_RIG_FACE, SST_RIG_HANDS, SST_RIG_HANDS};
static const uint8_t class_joints[SST_RIG_CLASSES] = {35, 10, 5, 3};
static uint8_t *brres;
static size_t brres_bytes;
static SstSkelModel *models; // SST_RIG_MODELS entries, heap (each ~100 KiB)
static bool model_ok[SST_RIG_MODELS];
static atomic_bool ready;
static uint32_t load_generation; // bumped per load/unload; keys the local solve cache

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

static uint8_t *lz11(const uint8_t *in, size_t n, size_t *out_n) {
    if (n < 4 || in[0] != 0x11) return NULL;
    size_t size = in[1] | (size_t)in[2] << 8 | (size_t)in[3] << 16, at = 4;
    if (!size) { if (n < 8) return NULL; size = in[4] | (size_t)in[5] << 8 | (size_t)in[6] << 16 | (size_t)in[7] << 24; at = 8; }
    if (!size || size > (256u << 20)) return NULL;
    uint8_t *out = malloc(size);
    if (!out) return NULL;
    size_t o = 0;
    while (o < size) {
        if (at >= n) goto bad;
        unsigned flags = in[at++];
        for (int bit = 7; bit >= 0 && o < size; bit--) {
            if (at >= n) goto bad;
            if (!(flags & (1u << bit))) { out[o++] = in[at++]; continue; }
            unsigned first = in[at++], high = first >> 4;
            size_t length, distance;
            if (high == 0) {
                if (at + 2 > n) goto bad;
                unsigned b2 = in[at], b3 = in[at + 1]; at += 2;
                length = (((first & 15) << 4) | (b2 >> 4)) + 0x11; distance = (((b2 & 15) << 8) | b3) + 1;
            } else if (high == 1) {
                if (at + 3 > n) goto bad;
                unsigned b2 = in[at], b3 = in[at + 1], b4 = in[at + 2]; at += 3;
                length = (((first & 15) << 12) | (b2 << 4) | (b3 >> 4)) + 0x111; distance = (((b3 & 15) << 8) | b4) + 1;
            } else {
                if (at + 1 > n) goto bad;
                unsigned b2 = in[at++];
                length = high + 1; distance = (((first & 15) << 8) | b2) + 1;
            }
            if (distance > o || length > size - o) goto bad;
            for (size_t i = 0; i < length; i++, o++) out[o] = out[o - distance];
        }
    }
    *out_n = size;
    return out;
bad:
    free(out);
    return NULL;
}

// Find a file in a U8 archive by path ("dir/name"). Returns a pointer into data.
static const uint8_t *u8_find(const uint8_t *d, size_t n, const char *path, size_t *size) {
    if (n < 32 || be32(d) != 0x55aa382du) return NULL;
    size_t root = be32(d + 4);
    if (root + 12 > n) return NULL;
    uint32_t count = be32(d + root + 8);
    if (!count || count > 100000 || root + (size_t)count * 12 > n) return NULL;
    size_t names = root + (size_t)count * 12;
    struct { char name[128]; uint32_t end; } stack[16];
    unsigned depth = 0;
    for (uint32_t i = 1; i < count; i++) {
        while (depth && i >= stack[depth - 1].end) depth--;
        const uint8_t *e = d + root + (size_t)i * 12;
        uint32_t tag = be32(e), off = be32(e + 4), sz = be32(e + 8);
        size_t start = names + (tag & 0xffffff);
        if (start >= n) return NULL;
        const char *name = (const char *)d + start;
        size_t len = strnlen(name, n - start < 128 ? n - start : 127);
        char full[512] = {0};
        size_t at = 0;
        // snprintf returns the untruncated length: stop at the buffer end (deep or long
        // directory names) instead of letting `at` run past `full`. A cut path never matches.
        for (unsigned k = 0; k < depth && at < sizeof full; k++) {
            int w = snprintf(full + at, sizeof full - at, "%s/", stack[k].name);
            at = w < 0 ? sizeof full : at + (size_t)w;
        }
        bool cut = at >= sizeof full;
        if (!cut) cut = snprintf(full + at, sizeof full - at, "%.*s", (int)len, name) >= (int)(sizeof full - at);
        if (tag >> 24) {
            if (depth == 16) return NULL;
            snprintf(stack[depth].name, sizeof stack[depth].name, "%.*s", (int)len, name);
            stack[depth++].end = sz;
        } else if (!cut && !strcmp(full, path)) {
            if (off > n || sz > n - off) return NULL;
            *size = sz;
            return d + off;
        }
    }
    return NULL;
}

// BRRES: root dictionary -> folder dictionary -> named resource offset (absolute).
static bool dict_find(const uint8_t *d, size_t n, size_t dict, const char *name, size_t *out) {
    if (dict + 8 > n) return false;
    uint32_t count = be32(d + dict + 4);
    if (count > 4096 || dict + 8 + ((size_t)count + 1) * 16 > n) return false;
    for (uint32_t i = 1; i <= count; i++) {
        const uint8_t *e = d + dict + 8 + (size_t)i * 16;
        uint32_t name_off = be32(e + 8), data_off = be32(e + 12);
        size_t s = dict + name_off, target = dict + data_off;
        if (!name_off || s >= n || target >= n) continue;
        size_t len = strnlen((const char *)d + s, n - s);
        if (len == strlen(name) && !memcmp(d + s, name, len)) { *out = target; return true; }
    }
    return false;
}

bool sst_rig_load_brres(const uint8_t *data, size_t n) {
    if (atomic_load(&ready)) return true;
    if (!data || n < 0x20 || memcmp(data, "bres", 4) || n > SST_CHR0_MAX_BYTES) return false;
    uint8_t *copy = malloc(n);
    SstSkelModel *m = calloc(SST_RIG_MODELS, sizeof *m);
    if (!copy || !m) { free(copy); free(m); return false; }
    memcpy(copy, data, n);
    size_t root = be16(copy + 12), folder;
    bool any_body = false;
    bool ok[SST_RIG_MODELS] = {0};
    if (root + 8 < n && !memcmp(copy + root, "root", 4) && dict_find(copy, n, root + 8, "3DModels(NW4R)", &folder))
        for (unsigned i = 0; i < SST_RIG_MODELS; i++) {
            size_t at;
            if (dict_find(copy, n, folder, model_names[i], &at) && sst_skeleton_model(copy, n, at, &m[i]) &&
                m[i].model.nodes == class_joints[model_classes[i]] && m[i].model.view_matrices <= SST_RIG_PALETTE) {
                ok[i] = true;
                if (model_classes[i] == SST_RIG_BODY) any_body = true;
            }
        }
    if (!any_body) { free(copy); free(m); return false; }
    brres = copy; brres_bytes = n; models = m;
    memcpy(model_ok, ok, sizeof ok);
    load_generation++;
    atomic_store(&ready, true);
    return true;
}

bool sst_rig_load_objectpack(const uint8_t *data, size_t n) {
    if (atomic_load(&ready)) return true;
    if (!data) return false;
    size_t plain_n = n;
    uint8_t *plain = NULL;
    const uint8_t *pack = data;
    if (n >= 4 && data[0] == 0x11) {
        plain = lz11(data, n, &plain_n);
        if (!plain) return false;
        pack = plain;
    }
    size_t arc_n = 0, brres_n = 0;
    const uint8_t *arc = u8_find(pack, plain_n, "oarc/Alink.arc", &arc_n);
    const uint8_t *res = arc ? u8_find(arc, arc_n, "g3d/model.brres", &brres_n) : NULL;
    bool ok = res && sst_rig_load_brres(res, brres_n);
    free(plain);
    return ok;
}
bool sst_rig_ready(void) { return atomic_load(&ready); }
void sst_rig_unload(void) {
    atomic_store(&ready, false);
    free(brres); free(models); brres = NULL; models = NULL; brres_bytes = 0;
    load_generation++;
    memset(model_ok, 0, sizeof model_ok);
}
int sst_rig_model_index(const char *name) {
    for (unsigned i = 0; i < SST_RIG_MODELS; i++) if (!strcmp(name, model_names[i])) return model_ok[i] ? (int)i : -1;
    return -1;
}
const SstSkelModel *sst_rig_model(int i) { return ready && i >= 0 && i < (int)SST_RIG_MODELS && model_ok[i] ? &models[i] : NULL; }
int sst_rig_model_class(int i) { return i >= 0 && i < (int)SST_RIG_MODELS ? model_classes[i] : -1; }

// ---------------------------------------------------------------- codec
// Counters are bumped from the render and network threads and read by the render thread.
static struct {
    _Atomic uint64_t solved, solve_failed, packets, received, rejected, prepared, uniform_ok, uniform_denied, solve_reused;
} stats;
// Rigid-solve residual (model units) still streamed: sword swings scale/stretch body bones and
// fit to ~4-12 units; rejecting them froze peers on the idle pose. Body class only: hand models share
// palette sizes and still need the strict 2.0 residual to pick the right model.
#define SST_RIG_SOLVE_MAX_ERROR 16.0f
#define STAT(field) atomic_fetch_add_explicit(&stats.field, 1, memory_order_relaxed)
#define STAT_LOAD(field) atomic_load_explicit(&stats.field, memory_order_relaxed)
SstRigStats sst_rig_stats(void) {
    return (SstRigStats){STAT_LOAD(solved), STAT_LOAD(solve_failed), STAT_LOAD(packets), STAT_LOAD(received),
                         STAT_LOAD(rejected), STAT_LOAD(prepared), STAT_LOAD(uniform_ok), STAT_LOAD(uniform_denied),
                         STAT_LOAD(solve_reused)};
}

static bool put_joint(uint8_t *out, const SstSkelJoint *j) {
    for (unsigned k = 0; k < 4; k++) { out[2 * k] = (uint8_t)j->q[k]; out[2 * k + 1] = (uint8_t)((uint16_t)j->q[k] >> 8); }
    for (unsigned k = 0; k < 3; k++) { out[8 + 2 * k] = (uint8_t)j->t[k]; out[9 + 2 * k] = (uint8_t)((uint16_t)j->t[k] >> 8); }
    return true;
}
static void get_joint(const uint8_t *in, SstSkelJoint *j) {
    for (unsigned k = 0; k < 4; k++) j->q[k] = (int16_t)(in[2 * k] | in[2 * k + 1] << 8);
    for (unsigned k = 0; k < 3; k++) j->t[k] = (int16_t)(in[8 + 2 * k] | in[9 + 2 * k] << 8);
}
// Segment 0: body. Segment 1: head/face/hands classes and model-only parts.
// Each segment stays <= SST_RIG_SEGMENT_MAX so hosts with 512-byte frames accept it.
size_t sst_rig_encode(const SstRigFrame *f, unsigned segment, uint8_t *out, size_t cap) {
    if (!f || !out || segment > 1 || cap < SST_RIG_SEGMENT_MAX) return 0;
    size_t at = 0;
    out[at++] = 2; out[at++] = (uint8_t)f->tick; out[at++] = (uint8_t)(f->tick >> 8);
    out[at++] = (uint8_t)(f->tick >> 16); out[at++] = (uint8_t)(f->tick >> 24); out[at++] = (uint8_t)segment;
    uint8_t mask = segment ? (uint8_t)(f->classes & ~(1u << SST_RIG_BODY)) : (uint8_t)(f->classes & (1u << SST_RIG_BODY));
    if (!segment && !mask) return 0;
    out[at++] = mask;
    for (unsigned c = 0; c < SST_RIG_CLASSES; c++) {
        if (!(mask & (1u << c))) continue;
        unsigned count = f->joint_count[c];
        SstSkelJoint j[SST_SKEL_MAX_JOINTS];
        if (count != class_joints[c] || !sst_skeleton_pack((const float (*)[12])f->joints[c], count, j)) return 0;
        for (unsigned i = 0; i < count; i++, at += 14) put_joint(out + at, &j[i]);
    }
    if (segment) {
        size_t count_at = at++;
        unsigned parts = 0;
        for (unsigned i = 0; i < f->part_count && at + 16 <= SST_RIG_SEGMENT_MAX; i++) {
            SstSkelJoint j;
            if (!sst_skeleton_pack((const float (*)[12])f->part[i], 1, &j)) continue;
            out[at] = (uint8_t)f->part_mesh[i]; out[at + 1] = (uint8_t)(f->part_mesh[i] >> 8);
            put_joint(out + at + 2, &j); at += 16; parts++;
        }
        out[count_at] = (uint8_t)parts;
        if (!mask && !parts) return 0;
    }
    return at;
}

bool sst_rig_decode(const uint8_t *in, size_t n, SstRigFrame *f, unsigned *segment) {
    if (!in || !f || !segment || n < 7 || n > SST_RIG_SEGMENT_MAX || in[0] != 2 || in[5] > 1) return false;
    memset(f, 0, sizeof *f);
    f->tick = in[1] | (uint32_t)in[2] << 8 | (uint32_t)in[3] << 16 | (uint32_t)in[4] << 24;
    *segment = in[5];
    uint8_t mask = in[6];
    size_t at = 7;
    if (mask & ~((1u << SST_RIG_CLASSES) - 1)) return false;
    if (*segment == 0 ? mask != (1u << SST_RIG_BODY) : (mask & (1u << SST_RIG_BODY)) != 0) return false;
    for (unsigned c = 0; c < SST_RIG_CLASSES; c++) {
        if (!(mask & (1u << c))) continue;
        unsigned count = class_joints[c];
        if (n - at < (size_t)count * 14) return false;
        SstSkelJoint j[SST_SKEL_MAX_JOINTS];
        for (unsigned i = 0; i < count; i++, at += 14) get_joint(in + at, &j[i]);
        if (!sst_skeleton_unpack(j, count, f->joints[c])) return false;
        f->joint_count[c] = (uint8_t)count;
    }
    f->classes = mask;
    if (*segment == 0) return at == n;
    if (at >= n) return false;
    unsigned parts = in[at++];
    if (parts > SST_RIG_MAX_PARTS || n - at != (size_t)parts * 16) return false;
    for (unsigned i = 0; i < parts; i++, at += 16) {
        SstSkelJoint j;
        f->part_mesh[i] = (uint16_t)(in[at] | in[at + 1] << 8);
        get_joint(in + at + 2, &j);
        if (!sst_skeleton_unpack(&j, 1, &f->part[i])) return false;
    }
    f->part_count = (uint8_t)parts;
    return true;
}

void sst_rig_blend(const SstRigFrame *a, const SstRigFrame *c, float t, SstRigFrame *out) {
    if (!(t > 0)) { *out = *a; return; }
    if (t >= 1) { *out = *c; return; }
    const SstRigFrame *near = t < .5f ? a : c;
    out->tick = near->tick;
    out->classes = 0;
    for (unsigned k = 0; k < SST_RIG_CLASSES; k++) {
        const SstRigFrame *src = NULL;
        // Head/face/hands follow the newer endpoint: one the newer frame dropped (expired) is not
        // drawn from the older one for part of the step.
        if (k != SST_RIG_BODY && !(c->classes & (1u << k))) continue;
        if ((a->classes & c->classes) & (1u << k)) {
            for (unsigned i = 0; i < a->joint_count[k]; i++) blend_matrix(a->joints[k][i], c->joints[k][i], t, out->joints[k][i]);
            out->joint_count[k] = a->joint_count[k];
            out->classes |= (uint8_t)(1u << k);
            continue;
        }
        if (near->classes & (1u << k)) src = near;
        else if ((a->classes | c->classes) & (1u << k)) src = (a->classes & (1u << k)) ? a : c;
        if (src) { memcpy(out->joints[k], src->joints[k], sizeof out->joints[k]); out->joint_count[k] = src->joint_count[k]; out->classes |= (uint8_t)(1u << k); }
    }
    // Parts: the newer frame's set, same rule as the classes; parts also in the older one blend by mesh.
    out->part_count = c->part_count;
    memcpy(out->part_mesh, c->part_mesh, sizeof out->part_mesh);
    for (unsigned i = 0; i < c->part_count; i++) {
        memcpy(out->part[i], c->part[i], 48);
        for (unsigned j = 0; j < a->part_count; j++)
            if (a->part_mesh[j] == c->part_mesh[i]) { blend_matrix(a->part[j], c->part[i], t, out->part[i]); break; }
    }
}

// ---------------------------------------------------------------- local capture
typedef struct {
    int8_t model;      // associated model index, -1 unknown
    uint8_t attempts;  // frames solved for this unassociated mesh while no remote player was present
    uint16_t count;    // palette matrices observed (0: model-only)
    uint64_t frame;
    float first[12], last[12]; // canonical slot 0 / count-1 this frame (association evidence)
    float model_c[12];         // canonical model matrix of the latest local draw
    bool have_model;
} MeshInfo;
#define MESHES 64
// While alone, a mesh that has not learned its model is retried on this many solved frames, so a
// peer that joins later (even while this client is in first person) can be drawn at once.
#define ALONE_ASSOCIATION_ATTEMPTS 8u
// A cached solve serves later render frames of the same pose tick, but never across a gap this large.
#define REUSE_MAX_FRAMES 16u
static MeshInfo meshes[MESHES];
static bool meshes_init;
static uint64_t local_frame = UINT64_MAX;
static SstRigFrame building;
static bool building_any;
static float solved[SST_RIG_MODELS][SST_RIG_PALETTE][12]; // rebuilt canonical palettes of the latest solve per model
static bool solved_model[SST_RIG_MODELS]; // building holds this model's joints this frame (solved or reused)
static bool fresh_model[SST_RIG_MODELS];  // solved[] was solved from this frame's palette
static struct {
    bool valid;
    uint32_t tick, generation;
    uint64_t frame;
    float joints[SST_SKEL_MAX_JOINTS][12];
} reuse[SST_RIG_MODELS]; // last successful solve per model; solved[model] holds its palette
static atomic_uint remote_players;
static bool frame_peers;        // remote players were present when this frame started
static bool frame_capture;      // this frame solves skeletons
static bool association_pending = true;
static bool any_fresh;
static pthread_mutex_t packet_mu = PTHREAD_MUTEX_INITIALIZER;
static uint8_t packet[2][SST_RIG_SEGMENT_MAX];
static size_t packet_n[2];
static uint64_t packet_seq, packet_taken;

void sst_rig_set_remote_players(unsigned count) { atomic_store_explicit(&remote_players, count, memory_order_relaxed); }

static void init_meshes(void) {
    if (meshes_init) return;
    for (unsigned i = 0; i < MESHES; i++) meshes[i].model = -1;
    meshes_init = true;
}
int sst_rig_mesh_model(uint16_t mesh) { init_meshes(); return mesh < MESHES ? meshes[mesh].model : -1; }

static bool close12(const float a[12], const float b[12], float tolerance) {
    for (unsigned k = 0; k < 12; k++) if (fabsf(a[k] - b[k]) > tolerance) return false;
    return true;
}
static void associate_frame(void) {
    for (unsigned mesh = 0; mesh < MESHES; mesh++) {
        MeshInfo *m = &meshes[mesh];
        if (m->frame != local_frame || !m->count || m->model >= 0) continue;
        for (unsigned i = 0; i < SST_RIG_MODELS; i++) {
            // Only a palette solved from this frame's draws is evidence for this frame's meshes.
            if (!solved_model[i] || !fresh_model[i] || models[i].model.view_matrices < m->count) continue;
            if (close12(solved[i][0], m->first, .25f) && close12(solved[i][m->count - 1], m->last, .25f)) { m->model = (int8_t)i; break; }
        }
    }
}
static void finish_frame(void) {
    if (local_frame == UINT64_MAX || !building_any) return;
    associate_frame();
    if (!(building.classes & (1u << SST_RIG_BODY))) return; // a frame without the body is not streamed
    if (!frame_peers) return; // solved only to learn mesh models: nobody to stream to
    // Only the first render frame of a pose tick is streamed: later frames reuse its joints, and
    // republishing them with this frame's model-only parts would mix two frames in one packet.
    bool fresh_body = false;
    for (unsigned i = 0; i < SST_RIG_MODELS; i++) if (model_classes[i] == SST_RIG_BODY && fresh_model[i]) fresh_body = true;
    if (!fresh_body) return;
    uint8_t buffer[2][SST_RIG_SEGMENT_MAX];
    size_t n0 = sst_rig_encode(&building, 0, buffer[0], sizeof buffer[0]);
    size_t n1 = sst_rig_encode(&building, 1, buffer[1], sizeof buffer[1]);
    if (!n0) return;
    pthread_mutex_lock(&packet_mu);
    memcpy(packet[0], buffer[0], n0); packet_n[0] = n0;
    if (n1) memcpy(packet[1], buffer[1], n1);
    packet_n[1] = n1;
    packet_seq++;
    pthread_mutex_unlock(&packet_mu);
    STAT(packets);
}
void sst_rig_local_frame(uint64_t frame) {
    init_meshes();
    if (frame == local_frame) return;
    finish_frame();
    if (local_frame != UINT64_MAX) {
        bool pending = false;
        for (unsigned mesh = 0; mesh < MESHES; mesh++) {
            MeshInfo *m = &meshes[mesh];
            if (m->frame != local_frame || !m->count || m->model >= 0) continue;
            if (any_fresh && !frame_peers && m->attempts < ALONE_ASSOCIATION_ATTEMPTS) m->attempts++;
            if (m->attempts < ALONE_ASSOCIATION_ATTEMPTS) pending = true;
        }
        association_pending = pending;
    }
    local_frame = frame;
    memset(&building, 0, sizeof building);
    memset(solved_model, 0, sizeof solved_model);
    memset(fresh_model, 0, sizeof fresh_model);
    building_any = false;
    any_fresh = false;
    frame_peers = atomic_load_explicit(&remote_players, memory_order_relaxed) > 0;
    frame_capture = frame_peers || association_pending;
    if (!frame_capture) for (unsigned i = 0; i < SST_RIG_MODELS; i++) reuse[i].valid = false;
}
unsigned sst_rig_local_packets(uint8_t out[2][SST_RIG_SEGMENT_MAX], size_t sizes[2]) {
    unsigned n = 0;
    pthread_mutex_lock(&packet_mu);
    if (packet_seq != packet_taken) {
        for (unsigned i = 0; i < 2; i++) if (packet_n[i]) { memcpy(out[n], packet[i], packet_n[i]); sizes[n++] = packet_n[i]; }
        packet_taken = packet_seq;
    }
    pthread_mutex_unlock(&packet_mu);
    return n;
}

bool sst_rig_packet_since(const uint8_t *in, size_t n, uint32_t floor) {
    if (!in || n < 7 || in[0] != 2) return false;
    uint32_t tick = in[1] | (uint32_t)in[2] << 8 | (uint32_t)in[3] << 16 | (uint32_t)in[4] << 24;
    return (int32_t)(tick - floor) >= 0;
}

void sst_rig_local_draw(uint16_t mesh, const SstPose *local, const float view[12], const float model[12],
                        const void *positions, size_t pn) {
    init_meshes();
    if (!atomic_load(&ready) || mesh >= MESHES || !local || !model || pn % 48 || pn > SST_RIG_PALETTE * 48 || (pn && !positions)) return;
    float mv[12], inv[12];
    if (!model_view(local, view, mv) || !finite_n(model, 12)) return;
    inverse(mv, inv);
    if (!building_any) { building.tick = local->tick; building_any = true; }
    MeshInfo *info = &meshes[mesh];
    info->frame = local_frame;
    info->count = (uint16_t)(pn / 48);
    mul(inv, model, info->model_c);
    info->have_model = finite_n(info->model_c, 12);
    if (!pn) {
        if (building.part_count < SST_RIG_MAX_PARTS) {
            for (unsigned i = 0; i < building.part_count; i++) if (building.part_mesh[i] == mesh) return;
            float c[12];
            mul(inv, model, c);
            if (!finite_n(c, 12)) return;
            building.part_mesh[building.part_count] = mesh;
            memcpy(building.part[building.part_count++], c, 48);
        }
        return;
    }
    static float canonical[SST_RIG_PALETTE][12];
    unsigned count = (unsigned)(pn / 48);
    const float *p = positions;
    mul(inv, p, info->first);
    mul(inv, p + 12 * (count - 1), info->last);
    if (!frame_capture) return; // nobody to stream to and every drawn mesh knows its model
    for (unsigned i = 0; i < SST_RIG_MODELS; i++) {
        if (!model_ok[i] || models[i].model.view_matrices != count) continue;
        int cls = model_classes[i];
        if (building.classes & (1u << cls)) { if (solved_model[i]) info->model = (int8_t)i; return; }
        // Render frames repeat a pose tick (about 60 fps vs 30 Hz): the tick's first solve serves the rest.
        // A mesh still learning its model is solved from its own palette instead.
        // building.tick latches the tick of the frame's first draw, so all classes take the same path.
        if (reuse[i].valid && reuse[i].tick == building.tick && reuse[i].generation == load_generation &&
            local_frame - reuse[i].frame <= REUSE_MAX_FRAMES && info->model >= 0) {
            memcpy(building.joints[cls], reuse[i].joints, sizeof reuse[i].joints);
            solved_model[i] = true;
            building.joint_count[cls] = class_joints[cls];
            building.classes |= (uint8_t)(1u << cls);
            info->model = (int8_t)i;
            STAT(solve_reused);
            return;
        }
        for (unsigned s = 0; s < count; s++) mul(inv, p + 12 * s, canonical[s]);
        float error = 0;
        static float normals[SST_RIG_PALETTE][12];
        // One solve also yields the rebuilt palette (association evidence), instead of rebuilding it twice.
        if (!sst_skeleton_solve_palettes(&models[i], (const float (*)[12])canonical, count, building.joints[cls], &error,
                                         solved[i], normals, SST_RIG_PALETTE) || error > (cls == SST_RIG_BODY ? SST_RIG_SOLVE_MAX_ERROR : 2.0f)) {
            reuse[i].valid = false;
            STAT(solve_failed);
            {   // diagnostics: which model fails and how badly (rate limited)
                static uint64_t fail_log_at; uint64_t now_ms = (uint64_t)clock() * 1000u / CLOCKS_PER_SEC;
                if (getenv("SST_TRACE") && now_ms - fail_log_at >= 250) {
                    fail_log_at = now_ms;
                    fprintf(stderr, "[sst-rig] solve-fail model=%u class=%d count=%u error=%.3f\n", i, cls, count, error);
                }
            }
            continue; // e.g. hands models share a size with each other only
        }
        reuse[i].valid = true;
        reuse[i].tick = building.tick;
        reuse[i].generation = load_generation;
        reuse[i].frame = local_frame;
        memcpy(reuse[i].joints, building.joints[cls], sizeof reuse[i].joints);
        solved_model[i] = true;
        fresh_model[i] = true;
        any_fresh = true;
        building.joint_count[cls] = class_joints[cls];
        building.classes |= (uint8_t)(1u << cls);
        info->model = (int8_t)i;
        STAT(solved);
        return;
    }
}

// ---------------------------------------------------------------- remote
#define RING 8
typedef struct {
    bool used;
    uint16_t id;
    uint32_t presence;
    unsigned head, count;
    SstRigFrame frames[RING];
    uint64_t received[RING];
    uint32_t aux_tick[RING][SST_RIG_CLASSES + 1]; // tick of the segment 1 each non-body class (last: parts) came from
} Remote;
static Remote remotes[SST_MAX_PLAYERS];
static pthread_mutex_t remote_mu = PTHREAD_MUTEX_INITIALIZER;

// Milliseconds since the newest frame. A frame stamped after the caller read its clock is age 0.
static uint64_t remote_age(const Remote *r, uint64_t now) {
    if (!r->count) return UINT64_MAX;
    uint64_t at = r->received[r->head];
    return now > at ? now - at : 0;
}
static void remote_start(Remote *r, uint16_t id, uint32_t presence) {
    memset(r, 0, sizeof *r);
    r->used = true; r->id = id; r->presence = presence;
}

void sst_rig_remote_receive(uint16_t id, uint32_t presence, const uint8_t *body, size_t n, uint64_t now) {
    SstRigFrame f; // decoded before taking remote_mu: the render thread never waits on the decode
    unsigned segment = 0;
    if (!id) { STAT(rejected); return; }
    if (!sst_rig_decode(body, n, &f, &segment)) { STAT(rejected); return; }
    pthread_mutex_lock(&remote_mu);
    Remote *r = NULL, *free_slot = NULL, *stale = NULL;
    for (unsigned i = 0; i < SST_MAX_PLAYERS; i++) {
        if (remotes[i].used && remotes[i].id == id) { r = &remotes[i]; break; }
        if (!remotes[i].used) { if (!free_slot) free_slot = &remotes[i]; }
        else if (!stale || remote_age(&remotes[i], now) > remote_age(stale, now)) stale = &remotes[i];
    }
    // Departures without a LEAVE (our own reconnect, a lost session) must not exhaust the table.
    if (!r && !free_slot && stale && remote_age(stale, now) > SST_RIG_FRESH_MS) free_slot = stale;
    if (r && r->presence != presence) remote_start(r, id, presence);
    if (!r && free_slot) { r = free_slot; remote_start(r, id, presence); }
    if (r && segment == 0) {
        int32_t ahead = r->count ? (int32_t)(f.tick - r->frames[r->head].tick) : 1;
        if (ahead < -300) { r->count = 0; r->head = 0; ahead = 1; } // restarted counter: older history is another timeline
        if (ahead > 0) {
            SstRigFrame *prev = r->count ? &r->frames[r->head] : NULL;
            unsigned next = (r->head + 1) % RING;
            SstRigFrame *slot = &r->frames[next];
            // Keep the previous head/face/hands/parts until this tick's second segment arrives;
            // remote_resolved() drops the ones too old for this body when it is drawn.
            if (prev) {
                *slot = *prev;
                memcpy(r->aux_tick[next], r->aux_tick[r->head], sizeof r->aux_tick[next]);
            } else { memset(slot, 0, sizeof *slot); memset(r->aux_tick[next], 0, sizeof r->aux_tick[next]); }
            slot->tick = f.tick;
            memcpy(slot->joints[SST_RIG_BODY], f.joints[SST_RIG_BODY], sizeof slot->joints[SST_RIG_BODY]);
            slot->joint_count[SST_RIG_BODY] = f.joint_count[SST_RIG_BODY];
            slot->classes |= (uint8_t)(1u << SST_RIG_BODY);
            r->head = next;
            r->received[next] = now;
            if (r->count < RING) r->count++;
            STAT(received);
        }
    } else if (r && r->count) {
        for (unsigned k = 0; k < r->count; k++) {
            unsigned index = (r->head + RING - k) % RING;
            SstRigFrame *slot = &r->frames[index];
            if (slot->tick != f.tick) continue;
            for (unsigned c = 0; c < SST_RIG_CLASSES; c++)
                if (f.classes & (1u << c)) {
                    memcpy(slot->joints[c], f.joints[c], sizeof slot->joints[c]);
                    slot->joint_count[c] = f.joint_count[c];
                    slot->classes |= (uint8_t)(1u << c);
                    r->aux_tick[index][c] = f.tick;
                }
            r->aux_tick[index][SST_RIG_CLASSES] = f.tick;
            slot->part_count = f.part_count;
            memcpy(slot->part_mesh, f.part_mesh, sizeof f.part_mesh);
            memcpy(slot->part, f.part, sizeof f.part);
            break;
        }
    }
    pthread_mutex_unlock(&remote_mu);
}
void sst_rig_remote_forget(uint16_t id) {
    pthread_mutex_lock(&remote_mu);
    for (unsigned i = 0; i < SST_MAX_PLAYERS; i++) if (remotes[i].used && remotes[i].id == id) memset(&remotes[i], 0, sizeof remotes[i]);
    pthread_mutex_unlock(&remote_mu);
}
void sst_rig_remote_reset(void) {
    pthread_mutex_lock(&remote_mu);
    memset(remotes, 0, sizeof remotes);
    pthread_mutex_unlock(&remote_mu);
}

// Frame i as drawn: head/face/hands/parts from a segment 1 more than SST_RIG_AUX_TICKS older than the
// body are dropped (the sender stopped streaming them), except on the newest frame while its own
// segment 1 is still on its way and the frame before it got its own: classes that segment 1 carried
// stay until the new one lands, so a long gap never shows a body without head or hands for a frame.
// A sender whose segment 1 stopped arriving gets no such grace.
static void remote_resolved(const Remote *r, unsigned i, SstRigFrame *out) {
    *out = r->frames[i];
    const uint32_t *aux = r->aux_tick[i];
    unsigned before = (r->head + RING - 1) % RING;
    bool pending = i == r->head && r->count > 1 && aux[SST_RIG_CLASSES] != out->tick &&
        aux[SST_RIG_CLASSES] == r->frames[before].tick;
    for (unsigned c = 0; c <= SST_RIG_CLASSES; c++) {
        if (c == SST_RIG_BODY || (int32_t)(out->tick - aux[c]) <= SST_RIG_AUX_TICKS) continue;
        if (pending && aux[c] == aux[SST_RIG_CLASSES]) continue;
        if (c == SST_RIG_CLASSES) out->part_count = 0;
        else { out->classes &= (uint8_t)~(1u << c); out->joint_count[c] = 0; }
    }
}

bool sst_rig_remote_frame(uint16_t id, uint32_t presence, uint32_t tick_a, uint32_t tick_c, float t,
                          uint64_t now, SstRigFrame *out) {
    bool ok = false;
    pthread_mutex_lock(&remote_mu);
    Remote *r = NULL;
    for (unsigned i = 0; i < SST_MAX_PLAYERS; i++) if (remotes[i].used && remotes[i].id == id && remotes[i].presence == presence) r = &remotes[i];
    if (r && r->count && remote_age(r, now) <= SST_RIG_FRESH_MS) {
        // The displayed pose sits at tick_a + t * (tick_c - tick_a). Skeletons arrive at about half the
        // pose rate, so bracket that tick with the skeleton frames on either side of it.
        if (!(t >= 0)) t = 0; // also NaN
        if (t > 1) t = 1;
        int32_t span = (int32_t)(tick_c - tick_a);
        double target = span > 0 ? (double)t * span : 0;
        // Displayed tick far past the newest skeleton: that skeleton belongs to an earlier moment
        // (published late across a death, load or undrawn stretch). Not ready, like a stale receipt.
        if (target - (double)(int32_t)(r->frames[r->head].tick - tick_a) > SST_RIG_FRESH_TICKS) goto done;
        int a = -1, c = -1;
        double oa = 0, oc = 0;
        for (unsigned k = 0; k < r->count; k++) {
            unsigned i = (r->head + RING - k) % RING;
            double o = (double)(int32_t)(r->frames[i].tick - tick_a);
            if (o <= target) { if (a < 0 || o > oa) { a = (int)i; oa = o; } }
            else if (c < 0 || o < oc) { c = (int)i; oc = o; }
        }
        if (a < 0) remote_resolved(r, (unsigned)c, out);      // displayed tick older than history: oldest
        else if (c < 0) remote_resolved(r, (unsigned)a, out); // at or after the newest: hold
        else {
            static SstRigFrame fa, fc; // remote_mu held: one caller at a time
            remote_resolved(r, (unsigned)a, &fa); remote_resolved(r, (unsigned)c, &fc);
            sst_rig_blend(&fa, &fc, (float)((target - oa) / (oc - oa)), out);
        }
        ok = (out->classes & (1u << SST_RIG_BODY)) != 0;
    }
done:
    pthread_mutex_unlock(&remote_mu);
    return ok;
}

bool sst_rig_remote_newest(uint16_t id, uint32_t presence, uint32_t *tick) {
    bool ok = false;
    pthread_mutex_lock(&remote_mu);
    for (unsigned i = 0; i < SST_MAX_PLAYERS; i++)
        if (remotes[i].used && remotes[i].id == id && remotes[i].presence == presence && remotes[i].count &&
            (remotes[i].frames[remotes[i].head].classes & (1u << SST_RIG_BODY))) {
            if (tick) *tick = remotes[i].frames[remotes[i].head].tick;
            ok = true;
        }
    pthread_mutex_unlock(&remote_mu);
    return ok;
}

bool sst_rig_remote_prepare(uint16_t id, uint32_t presence, uint32_t tick_a, uint32_t tick_c, float t,
                            uint64_t now, SstRigPose *out) {
    out->ready = false;
    memset(out->built, 0, sizeof out->built);
    memset(out->placed, 0, sizeof out->placed);
    if (!atomic_load(&ready)) return false;
    out->ready = sst_rig_remote_frame(id, presence, tick_a, tick_c, t, now, &out->frame);
    if (out->ready) STAT(prepared);
    return out->ready;
}

static bool build_model(SstRigPose *pose, int model) {
    if (model < 0 || model >= (int)SST_RIG_MODELS || !model_ok[model]) return false;
    if (pose->built[model]) return true;
    int cls = model_classes[model];
    if (!(pose->frame.classes & (1u << cls))) return false;
    if (!sst_skeleton_palettes(&models[model], (const float (*)[12])pose->frame.joints[cls],
                               pose->positions[model], pose->normals[model], SST_RIG_PALETTE)) return false;
    pose->built[model] = true;
    return true;
}

static bool hand_mesh(uint16_t mesh) { return mesh >= 46 && mesh <= 54; }

// View-space palette for buffer 3 (positions) or 4 (normals): size / 48 matrices of pose's cached
// placement, or NULL when the remote cannot show this mesh. Valid until the next call on pose or prepare.
static const void *placed_palette(SstRigPose *pose, MeshInfo *info, const float mv[12], unsigned buffer, size_t size) {
    if (buffer != 3 && buffer != 4) return NULL;
    if (!info->count || info->model < 0 || !build_model(pose, info->model) || !size || size % 48 ||
        size > (size_t)models[info->model].model.view_matrices * 48) return NULL;
    unsigned count = (unsigned)(size / 48), b = buffer - 3;
    // transform_palette is a pure per-matrix function of (palette, mv): a cached result made from the same
    // built palette and bit-identical mv is exactly what this draw would compute. prepare() clears the cache.
    if (!pose->placed[b].valid || pose->placed[b].model != info->model || pose->placed[b].count < count ||
        memcmp(pose->placed[b].mv, mv, sizeof pose->placed[b].mv)) {
        unsigned all = models[info->model].model.view_matrices;
        transform_palette(pose->placed_palette[b], buffer == 3 ? (const float (*)[12])pose->positions[info->model]
                                                               : (const float (*)[12])pose->normals[info->model],
                          all, mv, buffer == 4);
        pose->placed[b].valid = true; pose->placed[b].model = info->model; pose->placed[b].count = all;
        memcpy(pose->placed[b].mv, mv, sizeof pose->placed[b].mv);
    }
    return pose->placed_palette[b];
}
bool sst_rig_uniform(SstRigPose *pose, uint16_t mesh, const SstPose *remote, const float view[12],
                     unsigned buffer, void *uniform, size_t size) {
    float mv[12];
    if (!pose || !pose->ready || !uniform || mesh >= MESHES || !model_view(remote, view, mv)) goto deny;
    MeshInfo *info = &meshes[mesh];
    if (buffer == 0) {
        if (size < 112) goto deny;
        float *m = (float *)((uint8_t *)uniform + 64), c[12];
        if (!info->count) {
            // Model-only part: the sender's own canonical placement of the same mesh.
            int found = -1;
            for (unsigned i = 0; i < pose->frame.part_count; i++) if (pose->frame.part_mesh[i] == mesh) found = (int)i;
            if (found < 0 && hand_mesh(mesh)) {
                // The remote shows a different hand shape: put this shape where the remote's hand on the same side is.
                float best = 1e30f;
                for (unsigned i = 0; i < pose->frame.part_count; i++) {
                    if (!hand_mesh(pose->frame.part_mesh[i])) continue;
                    // Side by mesh parity of the census table: odd ids 47,49,51,53 right; 46,48,52 left; 50,54 right.
                    bool want_left = mesh == 46 || mesh == 48 || mesh == 52;
                    uint16_t pm = pose->frame.part_mesh[i];
                    bool left = pm == 46 || pm == 48 || pm == 52;
                    float score = left == want_left ? 0 : 1;
                    if (score < best) { best = score; found = (int)i; }
                }
                if (best > 0) found = -1;
            }
            if (found < 0) goto deny;
            memcpy(c, pose->frame.part[found], 48);
        } else {
            // Skinned meshes: same canonical model relation as the local draw; the palette places the body.
            if (info->model < 0 || !info->have_model) goto deny;
            memcpy(c, info->model_c, 48);
        }
        mul(mv, c, m);
        if (!finite_n(m, 12)) goto deny;
        STAT(uniform_ok);
        return true;
    }
    const void *palette = placed_palette(pose, info, mv, buffer, size);
    if (!palette) goto deny;
    memcpy(uniform, palette, size); // size == count * 48
    STAT(uniform_ok);
    return true;
deny:
    STAT(uniform_denied);
    return false;
}
const void *sst_rig_uniform_palette(SstRigPose *pose, uint16_t mesh, const SstPose *remote, const float view[12],
                                    unsigned buffer, size_t size) {
    float mv[12];
    const void *palette = NULL;
    if (pose && pose->ready && mesh < MESHES && model_view(remote, view, mv))
        palette = placed_palette(pose, &meshes[mesh], mv, buffer, size);
    if (palette) STAT(uniform_ok);
    else STAT(uniform_denied);
    return palette;
}
