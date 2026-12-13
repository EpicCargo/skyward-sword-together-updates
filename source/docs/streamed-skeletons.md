# Streamed skeletons (SKEL 0x12)

Last reviewed 2026-12-13 (protocol 47).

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
  Coverage is judged per display window, not wall clock: every remote presence shown in the
  client's area for 150 consecutive ticks must have presented a tagged skeleton (idle, dead
  or tainted sources excused). The event-free tail keeps a live peer in the client's area, and
  if ground truth says a peer was stable there for 150 ticks, at least one judged window must
  exist, so any run length (10 s and up) catches a skeleton streaming regression.
  The per-tick liveness check excuses a newest stored frame that is any restarted-counter or
  stale-tick fault sent in this presence (the latest one may still be in flight or dropped).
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

## Events: what a teammate sees (audit 2026-12-13)

The sender emits POSE (30 Hz) and SKEL (about 15 Hz) only while `sst_game_read_local` can read Link
(`sst_frame`), and SCENE on every area change and on a new player instance (death reload, Continue,
same-area respawn). A viewer drops a peer's body **and name tag** 1 s after its last pose
(`sst_remote_sample`), and a SCENE gives the peer a new presence generation, which discards its pose
history and streamed skeletons. A streamed skeleton is used only while it is fresh: received within
`SST_RIG_FRESH_MS` (600 ms) **and** no more than `SST_RIG_FRESH_TICKS` (18 ticks) behind the displayed pose
tick. Otherwise the renderer falls back to the older replay of the viewer's own cached draws, which shows
only the meshes it has a matching clip for. The name tag follows the body actually drawn: every skinned
peer body draw in a visible Link pass, the first-person world replay or a forced (source74) draw while the viewer is in first person (`exec.c`, engine patches 0121 and 0128, `sst_remote_body_receipt`; not natural depth-only or the viewer's own first-person passes) calls `sst_remote_body_drawn`, and `sst_overlay_draw` skips a
peer whose last receipt for its presence is older than `SST_REMOTE_TAG_GRACE_MS` (250 ms), so a frame
without a body does not flicker the tag. With avatars hidden (`show_avatars` off) tags follow the
sampled pose as before. Rigid pieces alone (hands, sword) are not a body.

| Event (teammate) | Sender emits | Viewer sees | CPU test |
| --- | --- | --- | --- |
| Cutscene, Link drawn | POSE with flag 0x40, SKEL | Streamed body throughout; hidden only with the opt-in local hide | `avatar_events_test` cutscene |
| Cutscene or camera that leaves Link undrawn | POSE only | Last skeleton for at most 600 ms, then replay fallback; never frozen. No replay clip: no body, tag gone 250 ms later | `avatar_events_test` skeleton stops, tag follows body |
| Death animation (health 0) | POSE, SKEL | Streamed death animation, red empty health bar | `avatar_events_test` death |
| Game Over, Continue, load | nothing | Held up to 1 s, then body and tag gone | `avatar_events_test` death |
| Respawn (new instance) | SCENE, then POSE/SKEL | Appears at the respawn point with no slide; the pre-death skeleton the renderer publishes late is refused (fixed) | `avatar_events_test` death, quick reload |
| Void-out (if the player instance is kept, no SCENE) | POSE jump | A jump over 400 units snaps; a shorter one slides over a few ticks | `avatar_events_test` void-out |
| Loading zone mid-animation | nothing, then SCENE | Held up to 1 s, then gone; never drawn in the old room again | `avatar_events_test` loading zone |
| Hands (or head/face/parts) no longer streamed | SKEL without that class | Kept for up to `SST_RIG_AUX_TICKS` (30 ticks, about 1 s), then that piece is not drawn instead of floating (fixed). Both ends of an interpolation step use the newer frame's pieces, and the newest frame keeps the streaming pieces until its own second segment lands (only when the frame before it got its own), so nothing flickers on expiry or after a long gap | `avatar_events_test` stale hands, `rig_test` aux_consistency |
| Swim, climb, Loftwing, first person | POSE, SKEL while Link is drawn | Same as normal play; untested live | none (needs live) |

Fixed in this audit (client only, no engine patch, no protocol change; `SOURCE-SHA256.json` not regenerated):

- The renderer publishes a frame's skeleton at the *next* Link draw, so the last frame before a death or
  load reached peers after the SCENE. The fresh receipt kept it "fresh", and the respawned body showed the
  pre-death pose until the next skeleton. `sst_frame` now records the pose tick of each SCENE and never
  sends an older skeleton packet (`sst_rig_packet_since`), whatever the length of the gap. As a second
  guard, `sst_rig_remote_frame` refuses a skeleton more than 18 ticks behind the displayed pose.
- Each body frame inherited the previous head/face/hands/parts until its own segment 1 arrived, with no
  age limit. A class the sender stopped streaming stayed on the moving body indefinitely. Inherited pieces
  now expire after 30 ticks.

Fixed (engine 0121 plus client): a name tag used to follow the sampled pose, not the body draw, so with a
stale skeleton and no replay clip it stayed over an invisible body for as long as poses kept coming. It now
needs a body draw receipt within 250 ms (`remote_frame_test` body receipts, `overlay_test` tag follows
body, `avatar_events_test` tag follows body). The `exec.c` call site has no CPU test. Tags are also hidden
during the viewer's own cutscene, dialogue, menu and death (`sst_overlay_suppressed`).

### Event words: cutscene or dialogue? (trace 2026-12-13)

The opt-in hide (`SST_HIDE_PEERS_IN_EVENTS`) is on while the event word `e+0x248` is not 0. With
`SST_TRACE` the engine logs `[sst-event] e+0x240: w0 w1 [state] w3 w4 w5 w6 w7` each time that word
changes. One two-client run recorded the opening scenes, a first-person look, a hall reload and a
first walk outside.

Answer: **no reliable cutscene-only signal yet, so no cutscene-only option was built.** Evidence
quality: weak. The run contains no NPC conversation at all (the harness cannot walk to an NPC), so
there is no dialogue row to compare against.

| Value | Seen with | Count | Meaning, as far as seen |
| --- | --- | --- | --- |
| state 0 | normal play, first-person view | every event ends in it | No event. |
| state 2 | from the start of every event to just before its end | 6 host, 8 guest | Event running. Covers scripted scenes, area arrivals and the first-time camera sweep outside. |
| state 7 | the tick before 0 | 5 host, 6 guest | Ending. Not logged for 1 host event and 2 guest events. |
| state 4 | once, host only, end of the first scene | 1 | Passing value; the guest missed it in the same scene. Unknown. |
| w4 = `ffff00NN` at state 2 | the four opening scenes: NN = 16, 11, 12, 13, same on both clients | 4 per client | A scene number for scripted scenes. |
| w4 = `ffffffff` at state 2 | arrival after a dev warp (about 3 s; once on the host, twice on the guest), a one-tick event when the last opening scene hands over to play (both clients), and the letterboxed sweep over Skyloft on the guest's first arrival outside (about 17 s with the load, `event-guest-outside.png`) | 2 host, 4 guest | No scene number. |

Limits of each candidate signal:

- **w4 scene number.** It separates the four opening scenes from area arrivals. It does not mean
  "cutscene": the Skyloft sweep is a cutscene to the eye and has no number. Whether dialogue has a
  number is unknown.
- **w3, w5, w7 and the state 7 row.** Not stable. For the same scene the host logged
  `[7] 00010004 00120012` and the guest `[7] 00010000 ffff0012`. These rows are single-tick samples.
- **Mid-event changes.** A line is written only when the state word changes, so a w3 or w4 change
  during state 2 is not recorded.
- **Player action.** 123 was reported in two of the four opening scenes and 0 in the other two, so
  it does not mark cutscenes either.

Side effect now known: the event word was 2 for about 3 s after each of the three dev-warp
arrivals recorded, so the opt-in hide also hides teammates then. Walking through a door was not
recorded. Read from the values; not yet watched on screen.

How a cutscene-only option could work, if a later capture supports it: hide only while the state is
not 0 and the low half of w4 (`e+0x250`) is not `ffff`, read every tick, not only on a state
change. It would stay opt-in, and it would knowingly skip unnumbered camera scenes. It needs first:

1. One trace of talking to an ordinary NPC and one of a story NPC. If either shows a scene number,
   this signal is dead.
2. One trace of a scene outside the opening (item get, boss intro, a door or chest).
3. The trace extended to log w3-w7 changes during an event (a small engine change).

<!-- Sources: live-queue-results/20261213T163518/15-event_trace (host-stderr.log and
guest-stderr.log "[sst-event]" lines with the "[sst]" status lines around them;
guest-shots/event-guest-outside.png; summary.json item 15 evidence, which states NPC dialogue is
not automated); engine-patches/0112 (event_known_active, event_trace logs on state change only);
run-windows-pair.py event_trace. -->

### Live checklist

Two clients, same room, streamed skeletons on. For each step, watch the teammate from the other client
and write down what you see. Note any frozen pose that lasts more than 1 s, any slide, missing or floating
hands or sword, or a name tag without a body for more than a moment (250 ms grace).

1. Teammate triggers a cutscene with you nearby (for example talking to a story NPC). Is the body drawn,
   animated, and where the cutscene puts it? Try once with `SST_HIDE_PEERS_IN_EVENTS=1` on the viewer.
2. Teammate dies (`kill` dev request, or enemies). Does the death animation play? Is the body gone within
   about 1 s of Game Over? After Continue, does it appear at the respawn point with no slide and in its
   current pose?
3. Teammate voids out (falls off a ledge in Skyloft or Faron). Does it snap back to the entrance? With
   `SST_TRACE=1`, does the sender log a SCENE (new player instance) or not?
4. Teammate walks through a loading zone while running or swinging. Is the body held for at most 1 s at
   the door and then gone?
5. Teammate swims, climbs a vine or ladder, and hangs from a ledge: are arms and legs streamed (not idle)?
6. Teammate jumps off Skyloft and rides the Loftwing while you stay on Skyloft or follow: is the rider
   drawn, and does it vanish cleanly when it changes area?
7. Teammate enters the first-person view: is the body still drawn and streamed (`[sst-avatar]`
   trace shows `rig` counts rising)?
8. Teammate draws and sheathes the sword and changes hand shapes: no hand or sword left floating after
   about 1 s, and no head or hands missing (a head/face/hands class whose solve keeps failing is now
   dropped after about 1 s instead of drawn frozen; `SST_TRACE=1` logs `[sst-rig] solve-fail`).
