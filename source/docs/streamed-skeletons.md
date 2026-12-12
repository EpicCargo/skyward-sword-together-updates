# Streamed skeletons (SKEL 0x12)

Last reviewed 2026-12-11 (protocol 47).

Remote Links used to be drawn by replaying skinning palettes that the *viewer's* own
client had captured from its own Link (`sst_animation.c`). That design could only show
animations the viewer had already performed, which caused the reported bugs:

- a vase floating above a player who carries it, because the viewer never carried one;
- sword swings, hand shapes and other unseen clips missing or stiff;
- head nodding, because the viewer's own head/gaze correction was baked into the replay;
- remote players vanishing in first person, because replay piggybacks on the viewer's own draws.

## Design

Each client recovers **its own genuine skeleton** from the palettes it already draws and
streams it. Viewers rebuild the remote palettes with their own copy of the same model.

1. **Sender** (`sst_rig_local_draw`, render thread). For every verified Link draw, the
   view-space palette is converted to the canonical actor frame. When a palette's matrix
   count equals a loaded Link model (`pl_body`/`al` 35 joints, `pl_head`/`al_head` 10,
   `al_face` 5, hands 3), `sst_skeleton_solve` recovers all joint worlds: directly mapped
   slots are copied and orthonormalized; joints that only appear in envelope (weighted)
   matrices are solved by regularized linear least squares using the model's NodeMix
   weights and inverse binds. Model-only pieces (hand shapes, sword pieces) send their
   canonical model matrix.
2. **Wire**. Two optional TCP frames per update at about 15 Hz, each at most 510 bytes so
   every protocol-45-or-newer host accepts them: segment 0 is the body (497 bytes), segment 1 the
   head/face/hands and up to 15 model-only parts. Quaternions and translations are int16
   (`1/32767`, `1/32` unit). Hosts and the Node relay forward SKEL like POSE (same
   stage/room/layer) and drop it under backpressure. Older relays ignore the unknown type.
   SKEL itself did not change the protocol number when it was added (protocol 45); later
   bumps to 46 and 47 were for other reasons. Hosts and `server/relay.js` reject any other
   HELLO protocol (`Update the mod: protocol mismatch`), so all players run the same build.
3. **Viewer**. Frames are kept per player and presence generation, interpolated by the
   same pose ticks the body placement uses (`SstRemote.tick_a/tick_c/tick_t`), and
   rebuilt with `sst_mdl0_palettes` for the model the local mesh belongs to. The mesh to
   model association is learned from the viewer's own draws (palette prefixes). Skeletons
   are interchangeable across outfits because the joint names and hierarchy match.
4. **Resources**. Link's models are loaded once at runtime from the player's own romfs
   (`Object/NX/ObjectPack.arc.LZ` → LZ11 → U8 `oarc/Alink.arc` → `g3d/model.brres`). No
   game data is included in the source or sent over the network.

## Cost

The sender works on the render thread, so it does as little as the stream needs:

- With no remote player in the session (`sst_net` publishes the count to an atomic that
  `sst_rig_set_remote_players` sets), a local draw only updates the mesh bookkeeping that
  remote drawing reads. Nothing is solved or streamed. The exception is a newly drawn mesh
  that has not learned its model yet: it is still solved, on up to 8 frames, so a peer who
  joins later can be drawn at once.
- Rendering runs at about 60 fps and pose ticks at 30 Hz. Each model is solved once per pose
  tick; later render frames of that tick reuse the joints and publish nothing. A tick's packet
  therefore holds its first render frame (joints and model-only parts together), not the
  newest. `solved` counts solver runs and `solve_reused` counts these reuses.
- Everything in the solve that does not depend on the palette is built once at model load:
  the unknown joints, their bind-relative locals, the envelope slots that constrain them and
  the Cholesky factor of the normal equations, which never changes.
- Palettes are rebuilt from the influences decoded at load instead of re-interpreting the
  MDL0 programs. The output is bit-identical to `sst_mdl0_palettes`, including which joint
  sets it rejects. The sender keeps the palette from its error check and does not rebuild it
  a second time.

`client/tests/rig_bench_test.c` checks this work bit for bit against the previous solver,
which is kept verbatim in the test, and prints per-call costs. Use `make build/rig_bench` for
unsanitized timings.

## First person

In first person the game does not draw the local Link, so there is no source draw for
remote puppets. The renderer now caches each verified Link draw's state and copies of its
uniform buffers in third person. In a frame without a local Link draw, before the main
pass ends, it re-issues those draws with the native draw hidden and only streamed-skeleton
peers attached. The cache is dropped on any stage/room/layer or player-instance change.

## Evidence

- Offline, against 480 genuine native records (`native-results/20261115T172619`, private):
  all 7 Link models load through the real romfs path; 224 body/head/face draws are rebuilt
  with zero denials; maximum palette error 0.084 game units, normals 0.0007.
- `client/tests/rig_test.c`: synthetic codec, malformed-segment, blend and ring checks
  under address/undefined sanitizers.
- `client/tests/lifecycle_soak_test.c`: seeded SKEL traffic and faults through the real host
  and client during reconnects, scene changes and rejoins, plus a model-checked fuzz of the
  remote table (presence isolation, departures, restarted/wrapping ticks, ID churn).
- `client/tests/skel_host_test.c`: host scoping (stage/room/layer, nothing before the first
  pose), size limits, and backpressure that drops skeletons but keeps reliable frames, on both
  the host and the client sender.
- Live acceptance is recorded separately in the validation folder when available.

## Limits

- A remote hand shape the viewer's Link is not currently drawing is shown using the
  viewer's current shape on the same side at the remote's hand transform.
- The remote's sword uses the viewer's own sword meshes.
- Enemy animation is unchanged by this feature.

## Solve acceptance (2026-12-09)

The sender keeps a rigid least-squares solve only if its rebuilt palette matches the game's palette
within a residual limit. Sword swings scale and stretch body bones, so those frames fit at about 4 to 12
units. The body class accepts residuals up to `SST_RIG_SOLVE_MAX_ERROR` (16). Hand models share palette
sizes, so they keep the strict 2.0 limit that picks the right model. With the old 2.0 body limit, the
swinger stopped streaming during attacks and peers saw it standing idle. `SST_TRACE=1` logs
`[sst-rig] solve-fail model= class= count= error=` (rate limited) when a solve is still rejected.
