// SPDX-License-Identifier: MIT
// Streamed skeletons: the sender recovers its own model joint worlds from a
// genuine canonical skinning palette; receivers rebuild exact palettes from the
// same owned MDL0. Replaces viewer-cache replay for remote bodies.
#pragma once
#include "sst_resource_model.h"
#ifdef __cplusplus
extern "C" {
#endif

#define SST_SKEL_MAX_JOINTS 64u
#define SST_SKEL_POS_SCALE 32.0f // int16 translation units per game unit (+-1024 range)

typedef struct {
    int16_t q[4]; // x,y,z,w * 32767
    int16_t t[3]; // canonical translation * SST_SKEL_POS_SCALE
} SstSkelJoint;   // 14 bytes on the wire (little-endian)

typedef struct {
    SstMdl0 model;
    SstMdl0Slot slots[SST_MDL0_MAX_MATRICES];
    float forward[SST_SKEL_MAX_JOINTS][12], inverse[SST_SKEL_MAX_JOINTS][12];
    int16_t parent[SST_SKEL_MAX_JOINTS];
    int16_t direct[SST_SKEL_MAX_JOINTS]; // visible direct slot or -1
    bool ready;
} SstSkelModel;

// Borrowed immutable MDL0 bytes must outlive the model.
bool sst_skeleton_model(const void *data, size_t bytes, size_t offset, SstSkelModel *out);
// palette: view_matrices canonical position matrices. Writes model.nodes rigid joint worlds.
// Returns the max absolute palette reconstruction error through *error when non-NULL.
bool sst_skeleton_solve(const SstSkelModel *m, const float (*palette)[12], unsigned count,
                        float (*joints)[12], float *error);
bool sst_skeleton_pack(const float (*joints)[12], unsigned count, SstSkelJoint *out);
bool sst_skeleton_unpack(const SstSkelJoint *in, unsigned count, float (*joints)[12]);
// Rebuild positions/normals palettes (view_matrices each) from joint worlds.
bool sst_skeleton_palettes(const SstSkelModel *m, const float (*joints)[12],
                           float (*positions)[12], float (*normals)[12], unsigned capacity);

#ifdef __cplusplus
}
#endif
