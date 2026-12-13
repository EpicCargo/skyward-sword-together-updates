// SPDX-License-Identifier: MIT
// Streamed Link rigs. Each client recovers its OWN genuine joint worlds from the
// skinning palettes it draws and streams them (SKEL 0x12). Viewers rebuild the
// remote's palettes with their own copy of the same owned model, so remote
// bodies show the sender's real pose (head, sword, carry arms, hands) instead of
// a pose the viewer happened to cache. No game data goes on the wire.
#pragma once
#include <stddef.h>
#include "sst_net.h"
#include "sst_skeleton.h"
#ifdef __cplusplus
extern "C" {
#endif

#define SST_RIG_SEGMENT_MAX 510u // fits the 512-byte frames of every protocol-45 host
#define SST_RIG_MAX_PARTS 16u
#define SST_RIG_MODELS 7u
#define SST_RIG_FRESH_MS 600u
// A skeleton also counts as stale when the displayed pose tick is this far past its tick (same 30 Hz
// sender counter): an old frame delivered late (the pre-death/pre-load frame published at the next
// Link draw) must not be shown on a body that has moved on. 18 ticks = SST_RIG_FRESH_MS at 30 Hz.
#define SST_RIG_FRESH_TICKS 18
// Head/face/hands joints and model-only parts are carried forward from older segment-1 data until a
// newer one replaces them, but never from data older than this many ticks (about 1 s): a class the
// sender stopped streaming is dropped instead of being drawn frozen on a moving body. Exception: the
// newest frame keeps them while its own segment 1 is still due (the previous frame got its own).
#define SST_RIG_AUX_TICKS 30
#define SST_RIG_PALETTE 400u
enum { SST_RIG_BODY, SST_RIG_HEAD, SST_RIG_FACE, SST_RIG_HANDS, SST_RIG_CLASSES };

// ---- Resources. ObjectPack bytes may be LZ11-compressed (as stored in romfs).
// Copies only the Link model container; the input may be freed afterwards.
bool sst_rig_load_objectpack(const uint8_t *data, size_t bytes);
bool sst_rig_load_brres(const uint8_t *data, size_t bytes);
bool sst_rig_ready(void);
void sst_rig_unload(void);
// Index of a loaded model by name (pl_body, al, pl_head, al_head, al_face, pl_hands, al_hands), or -1.
int sst_rig_model_index(const char *name);
const SstSkelModel *sst_rig_model(int index);
int sst_rig_model_class(int index);

// ---- Local capture (render thread). Call frame() before the frame's draws.
// Number of remote players currently in the session (sst_net keeps it current; lock-free read).
// With none, local draws only keep the mesh bookkeeping remote drawing needs: no skeleton is
// solved or streamed unless a newly drawn mesh still has to learn its model.
void sst_rig_set_remote_players(unsigned count);
void sst_rig_local_frame(uint64_t frame);
// view: camera view matrix; model: the draw's view-space model matrix (uniform+16 floats).
void sst_rig_local_draw(uint16_t mesh, const SstPose *local, const float view[12], const float model[12],
                        const void *positions, size_t position_bytes);
// Any thread (sst_frame calls it on the render thread): copy the newest completed local segments once;
// returns segment count (0 when nothing new).
unsigned sst_rig_local_packets(uint8_t out[2][SST_RIG_SEGMENT_MAX], size_t sizes[2]);
// Sender gate for sst_frame: true when an encoded segment's tick is at or after floor (the pose tick of
// the last SCENE). The renderer publishes a frame's skeleton at its next Link draw, so the last frame
// before a death, reload or area change would otherwise go out after that SCENE.
bool sst_rig_packet_since(const uint8_t *segment, size_t bytes, uint32_t floor);
// Learned local mesh -> model association (-1 unknown). For diagnostics/tests.
int sst_rig_mesh_model(uint16_t mesh);

// ---- Packet codec (pure).
typedef struct {
    uint32_t tick;
    uint8_t classes; // bit per SST_RIG_* class present
    float joints[SST_RIG_CLASSES][SST_SKEL_MAX_JOINTS][12];
    uint8_t joint_count[SST_RIG_CLASSES];
    uint8_t part_count;
    uint16_t part_mesh[SST_RIG_MAX_PARTS];
    float part[SST_RIG_MAX_PARTS][12]; // canonical model matrix of model-only parts (hands, sword)
} SstRigFrame;
size_t sst_rig_encode(const SstRigFrame *frame, unsigned segment, uint8_t *out, size_t capacity);
bool sst_rig_decode(const uint8_t *in, size_t bytes, SstRigFrame *out, unsigned *segment);
// Joint-wise slerp/lerp of two frames. Head/face/hands and parts follow c (the newer frame): present in
// both, blended; only in c, taken from c; only in a, dropped. The body blends when in both.
void sst_rig_blend(const SstRigFrame *a, const SstRigFrame *c, float t, SstRigFrame *out);

// ---- Remote (network thread receives, render thread prepares).
void sst_rig_remote_receive(uint16_t id, uint32_t presence, const uint8_t *body, size_t bytes, uint64_t now_ms);
void sst_rig_remote_forget(uint16_t id);
void sst_rig_remote_reset(void);
typedef struct {
    bool ready;
    SstRigFrame frame;
    bool built[SST_RIG_MODELS];
    float positions[SST_RIG_MODELS][SST_RIG_PALETTE][12]; // canonical palettes, lazily built
    float normals[SST_RIG_MODELS][SST_RIG_PALETTE][12];
    // Last view-space palette per buffer (3 positions, 4 normals) and the exact model matrix bits it was
    // made with: the body's meshes share one palette, so later draws copy it instead of transforming again.
    struct { bool valid; int8_t model; unsigned count; float mv[12]; } placed[2];
    float placed_palette[2][SST_RIG_PALETTE][12];
} SstRigPose;
// Skeleton frame shown at the displayed pose tick tick_a + t * (tick_c - tick_a): the received
// frames on either side of it are blended; outside the history the nearest end is held.
// Needs no models (prepare adds them); false when nothing fresh is held for this presence.
bool sst_rig_remote_frame(uint16_t id, uint32_t presence, uint32_t tick_a, uint32_t tick_c, float t,
                          uint64_t now_ms, SstRigFrame *out);
// Diagnostics/tests: tick of the newest stored frame of this presence, ignoring every freshness rule.
bool sst_rig_remote_newest(uint16_t id, uint32_t presence, uint32_t *tick);
// Interpolates the received frames bracketing the displayed pose ticks.
bool sst_rig_remote_prepare(uint16_t id, uint32_t presence, uint32_t tick_a, uint32_t tick_c, float t,
                            uint64_t now_ms, SstRigPose *out);
// Overrides buffer 0 (model matrix at +64), 3 (positions) or 4 (normals) of a uniform copy.
// false: the remote cannot show this mesh (caller skips the draw).
bool sst_rig_uniform(SstRigPose *pose, uint16_t mesh, const SstPose *remote, const float view[12],
                     unsigned buffer, void *uniform, size_t size);
// Buffers 3/4 only: the size bytes sst_rig_uniform would write, borrowed from pose's cached view-space
// palette (same checks and stats; NULL when denied) so a caller can upload them without a bounce
// copy. The uniform's previous contents never matter for these buffers. Read before the next call on pose.
const void *sst_rig_uniform_palette(SstRigPose *pose, uint16_t mesh, const SstPose *remote, const float view[12],
                                    unsigned buffer, size_t size);
// solved counts solver runs; solve_reused counts draws served by the solve of the same pose tick.
typedef struct { uint64_t solved, solve_failed, packets, received, rejected, prepared, uniform_ok, uniform_denied, solve_reused; } SstRigStats;
SstRigStats sst_rig_stats(void);

#ifdef __cplusplus
}
#endif
