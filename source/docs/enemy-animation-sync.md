# Enemy animation/action-state sync (ENEMY_ANIM 0x35)

Status: the client side is implemented and tested offline (wire codec, owner change detection,
follower ownership/ordering, steering policy, client queue, embedded host, Node relay). The
engine bridge that reads/writes native enemy fields is **not implemented yet**. This note gives
the fields, how to confirm them on a live run, and the engine patch to write once they are confirmed.

## Problem

The report: "Enemies die on both our screens but it looks really bad and animations are stiff."
One owner streams regular-enemy position/rotation/velocity (MOTION 0x31, about 10 Hz). Followers
reconcile the transform (patch 0053: dead zone 60, pull 0.15, snap 450), but **each client still
runs its own native AI and animation**. Each follower's AI chooses its own target, which is
usually the follower's local Link, so it picks its own states (Wait/Chase/Attack/Damage) and
clips. The transform is pulled toward the owner while the body plays a different animation: a
walking slide, attacks that hit nothing, guards and recoils out of step with what the owner sees.
Smoothing the transform cannot fix this. The follower must play the owner's state and clip.

## What the native game keeps (public decompilation)

Sources are the zeldaret/ss Wii decompilation at the pinned commit
[96f2dd5](https://github.com/zeldaret/ss/tree/96f2dd5497c4ceb595de76fd897fbb1542b27323), which
other project docs already cite. Wii offsets come from the headers. HD offsets are marked as
**verified** (already used live by this project), **inferred** (derived from a verified HD
anchor), or **UNVERIFIED** (derived only from the 64-bit layout rules: confirm before writing).

### Actor base anchors (verified, used by existing code)

| Field | Wii | HD (SkyRecomp 1.0.0) | Source |
| --- | --- | --- | --- |
| `dAcBase_c::mRotation` (`mAng3_c`) | 0xB8 | 0x13C | `include/d/a/d_a_base.h`; MOTION reader |
| `dAcBase_c::mPosition` | 0xC0 | 0x144 | same |
| `dAcObjBase_c::mVelocity` | 0x150 | 0x1E8 | `include/d/a/obj/d_a_obj_base.h` |
| `dAcEnBase_c::mHealth` (`u16`) | 0x342 | 0x42E | `include/d/a/e/d_a_en_base.h`; enemy health sync |

The Wii-to-HD shift grows from 0x84 to 0xEC as pointers widen, so **no fixed shift can be applied
to subclass fields**. Every enemy subclass places its state manager and model at its own offset,
and most decompiled headers still mark them `0x???` (`d_a_e_bc.h`, `d_a_e_oc.h`, `d_a_e_hb.h`, ...).
Only `dAcEKs_c` (Keese, 0x16D: `mMdl` 0x388, `mStateMgr` 0x988), `dAcEremly_c` (0x170:
`mStateMgr` 0x378, `mMdl` 0x3BC) and `dAcEsm_c` (`mMdl` 0x378, `mStateMgr` 0x9B0) have Wii
offsets. HD offsets must be found per profile. The signature scan below does this.

Profile IDs match the Wii `PROFILE_NAME_e` (`include/f/f_profile_name.h`): 0x14F E_AM,
0x16D E_KS, 0x16E E_HB, 0x17E E_BC (Bokoblin), 0x187 E_CHB, and so on. The supported list is
`sst_world_enemy_profile`.

### AI state: `STATE_MGR_DECLARE` → `sFStateMgr_c<T, sStateMethodUsr_FI_c>`

Each enemy's AI is a state machine (`STATE_FUNC_DECLARE(dAcEbc_c, Attack)` etc.). States are
static `sFStateID_c<T>` objects named by `STATE_DEFINE` as `"<class>::StateID_<name>"`
(`include/s/s_State.hpp`). The manager is composed of `sStateMgr_c` + `sStateIDChk_c` +
`sFStateFct_c` (holding an `sFState_c`) + `sStateMethodUsr_FI_c`
(`include/s/s_StateMgr.hpp`, `s_FStateFct.hpp`, `s_FState.hpp`, `s_StateMethod.hpp`):

| Member | Wii | HD (UNVERIFIED, LP64) |
| --- | --- | --- |
| manager vtable | +0x00 | +0x00 |
| `mCheck` vtable | +0x04 | +0x08 |
| `mFactory` vtable | +0x08 | +0x10 |
| `mFactory.mState` vtable | +0x0C | +0x18 |
| `mFactory.mState.mpOwner` (the actor) | +0x10 | +0x20 |
| `mFactory.mState.mpID` (current state ID) | +0x14 | +0x28 |
| `mMethod` vtable | +0x18 | +0x30 |
| `mMethod.mpStateChk`, `mpStateFct` | +0x1C, +0x20 | +0x38, +0x40 |
| five `bool` locks/flags | +0x24..0x28 | +0x48..0x4C |
| `mpNewStateID` | +0x2C | +0x50 |
| `mpOldStateID` | +0x30 | +0x58 |
| **`mpStateID` (current)** | **+0x34** | **+0x60** |
| `mpState` | +0x38 | +0x68 |
| size | 0x3C | 0x70 |

The Wii size checks out: `dAcEremly_c::mStateMgr` 0x378 is followed by `mShadow` at 0x3B4.

`sStateID_c` (`include/s/s_StateID.hpp`): vtable, `const char *mpName`, `unsigned mNumber`
(HD UNVERIFIED: +0x00, +0x08, +0x10). State IDs are **static objects in the game image**, so their
guest addresses are the same on every client running the same SkyRecomp build. Guest code starts
at 0x7000000000 (`sst_game.c`).

**State reference on the wire:** `state = address_of_sStateID − 0x7000000000` (u32, 0 = unknown).
The receiver checks that the address lies in the image, that `*(addr+8)` points to a string matching
`^dAc[A-Za-z0-9_]+::StateID_[A-Za-z0-9_]+$`, and that the class prefix equals the prefix of its own
actor's current state. A build mismatch therefore cannot drive an unrelated object.

Limitation: re-entering the *same* state (Attack → Attack) does not change `mpStateID`.
`state_serial` advances only on a pointer change. Repeated attacks are still caught by the clip
serial, because the one-shot clip restarts.

### Animation: `d3d::AnmMdlWrapper` → `m3d::mdlAnmChr` + `m3d::anmChr_c`

Enemies animate through `d3d::AnmMdlWrapper mMdl` (`include/toBeSorted/d_d3d.h`), a
`m3d::mdlAnmChr` (`include/m/m3d/m_anmmdl.h`) holding `ResFile mMdlFile, mAnmFile`, `mdl_c mMdl`
and `anmChr_c mAnm`. A state's `initializeState_X` calls `mMdl.setAnm("Name", mode, blend)`, then
`setRate`/`setFrame` (e.g. `dAcEKs_c::setAnim`, `src/REL/d/a/e/d_a_e_ks.cpp`).
`mdlAnmChr::setAnm(name, mode, blend)` looks up the CHR0 by name in `mAnmFile`, then `mMdlFile`.

`fanm_c` (`include/m/m3d/m_fanm.h`, `src/m/m3d/m_fanm.cpp`) keeps the playback fields:

| Field | Wii (`anmChr_c`, size 0x38) | HD (`anmChr_c`, size 0x58) |
| --- | --- | --- |
| `banm_c::mpAnmObj` | +0x04 | +0x08 (inferred) |
| `mEndFrame` ("length") | +0x28 | **+0x48 (inferred)** |
| `mStartFrame` | +0x2C | +0x4C (inferred) |
| `mCurrentFrame` | +0x30 | **+0x50 (inferred)** |
| `mPlayState` (`u8` play mode) | +0x34 | +0x54 (inferred) |

Evidence for the HD column: Link's `daPlBaseAnmChr_c mAnmChrs[6]` (`include/d/d_player_mdl.h`,
derived from `anmChr_c`, Wii stride 0x38) are read live by this project as six tracks with
**stride 0x58, frame +0x50, length +0x48** (`SST_LAYOUT_SSHD_100` in `client/src/sst_game.c`).
That is exactly the Wii layout shifted by 0x20 after `banm_c`'s widened pointers and allocator.
The enemy wrapper's `anmChr_c` has the same type, so its field offsets should match. Where the
wrapper places `mAnm` on HD is UNVERIFIED (Wii: +0x30 after `mdl_c`). Find it by scanning.

Play mode semantics (`fanm_c::play`, `isStop`): bit0 set = one-shot clamped at `mEndFrame-1`,
clear = loop wrapping at `mEndFrame`; bit1 = reverse. `fanm_c::play` reads the authoritative frame
from `mpAnmObj->GetFrame()` and copies it to `mCurrentFrame`. **Writing `mCurrentFrame` alone does
not move the animation.** Frame changes must go through `fanm_c::setFrame` (it sets both).

**Clip reference on the wire:** the CHR0 resource reached through `mpAnmObj`
(`nw4r::g3d::AnmObjChrRes`, whose `ResAnmChr` points to data beginning with the magic `"CHR0"`;
the offset inside `AnmObjChrRes` is UNVERIFIED). Send `clip = CHR0_address − mAnmFile_data`. This
offset is the same on every client because all of them load the same archive from their own romfs,
and no name parsing is needed. The follower resolves its own `mAnmFile + clip`, checks the
`"CHR0"` magic, and uses the CHR0's embedded name for its native `setAnm`. If the clip came from
`mMdlFile`, set bit 31 of `clip` and use `mMdlFile` as the base.

## Wire format: ENEMY_ANIM 0x35 (optional)

TCP frame, client → host/relay → same-team, same stage/room/layer clients. The host prefixes
`u16 sender_id`, the same as for MOTION.

```
str stage            (1..7 bytes, [DF][A-Za-z0-9_]*, not B*/F403/F406)
u8  room, layer
u64 key              (same placed-actor identity as ENEMY/MOTION)
u32 sequence         (per actor; a respawn restarts it)
u16 profile          (regular enemy; must equal key bits 16..31)
u32 state            (state reference, 0 = unknown)
u8  state_serial     (advances on each owner state change)
u32 clip             (clip reference, 0 = unknown; then frame/length/speed are 0)
u8  clip_serial      (advances on each clip change, mode change or one-shot restart)
u8  mode             (native play mode 0..4)
f32 frame            (0 <= frame <= length)
f32 length           (mEndFrame, 0 < length <= 65536)
f32 speed            (owner-measured frames per second, |speed| <= 600)
```

The suffix after stage/room/layer is 37 bytes. The whole body is at most 47 bytes, or 49 when
forwarded, far below the 512-byte limit.

**Why a new type instead of trailing MOTION fields:** current hosts call
`fail(p, "Invalid enemy movement")` and disconnect the sender unless the MOTION suffix is exactly
46 bytes. The Node relay throws `invalid enemy movement` and drops the socket. Old clients reject
`r.o != n`. Trailing fields would therefore disconnect mixed-version players. Unknown types are
ignored everywhere: the host's `default: break`, the relay's `default`, and the client's `on_frame`.
Like SKEL 0x12, mixed versions fall back to local animation and the protocol number stays 45.

Host and relay rules (implemented): same ownership election as MOTION (lowest eligible ID in
team+area, fresh living pose with flags `0x20`), the sample's area must equal the sender's,
forwarding only to the same team and exact area, dropped under backpressure (`tx_n >= TX_MAX/2`,
relay `writableLength >= 32768`). Malformed bodies are **ignored, never fatal**. ANIM never goes
over UDP, so state changes arrive in order. Refreshes cover loss.

## Client implementation (this change)

- `client/src/sst_enemy_anim.[ch]`: codec, validation, owner sender, follower state and steering.
- `client/src/sst_net.[ch]`: `sst_net_send_anim` (live TCP, never queued offline, skipped above
  32 KiB backlog) and `sst_net_poll_anim` (per sender/actor coalescing, presence generation).
- `client/src/sst_host.c`: `ANIM` forwarding. `server/relay.js`: `T.ANIM` forwarding.

Owner (`sst_anim_sender_observe`): sends on every state/clip/mode change or one-shot restart, at
most one extra packet with the first measured rate of a new clip, and an unchanged refresh every
250 ms. Speed is measured from consecutive native frames (loop-wrap aware, EMA 0.25), so 30/60 Hz
simulation and native `setRate` need no special handling.

Follower (`sst_anim_steer`), per actor per tick, returns a command:

| Situation | Command |
| --- | --- |
| no fresh owner data (600 ms) / wrong instance / invalid native read | `NONE`: native AI alone |
| policy STATES, states differ, owner state ≥ 100 ms old | `change_state` (at most once per 500 ms per state/serial); no clip forcing across states |
| clips differ (policy CLIPS/STATES) | `SET_CLIP` with predicted frame, blend 4; cooldown 200 ms unless the owner's serial changes |
| same clip, error ≤ 1.5 frames | `KEEP` |
| same clip, error ≤ 10 frames | `NUDGE`: pull 25% of the part outside the dead zone (no overshoot) |
| same clip, larger error or owner restart | `SET_FRAME` to the predicted frame |

The predicted frame is `frame + speed × (age + latency_ms)`. Loops wrap and one-shots clamp. Age is
capped at 400 ms. `latency_ms` should be RTT/2 from `sst_net_diagnostics` (capped at 150).
Errors wrap across a loop's seam. Policies: `FRAMES` re-phases only the clip native AI already
plays and never changes clips (safest first step). `CLIPS` forces clips regardless of AI state and
can fight local AI. `STATES` mirrors AI state first, then lets clips and frames converge (the intended end state).

Tests (`make enemy-anim-test`, also part of `make test`, ASan+UBSan):
`tests/enemy_anim_test.c` (codec/layout, validation, prediction, sender, ordering/handoff/reconnect,
steering, states, and a two-client playout with 60 ms latency and 15% loss: every owner clip change
reaches the follower in one command, with no thrash, about 64 ms of clip mismatch per change and a
steady-state frame error ≤ 2.4 frames), `tests/anim_net_test.c`, `tests/anim_host_test.c`,
`tests/relay_anim_test.js`.

## Proposed engine patch (not applied)

Add to `runtime/hle/sst_world.c`, next to `follow_frame` (patch 0053), behind
`SST_ENEMY_ANIM=1` until live verification is done, with `SST_ENEMY_ANIM_POLICY=frames|clips|states`
(default `frames`):

```c
// Per-profile layout discovered once per area load by enemy_anim_layout() (signature scan below).
typedef struct { bool known, ok; uint32_t state_mgr, anm; } AnimLayout; // offsets inside the actor
static AnimLayout anim_layout[0x200];
static SstAnimSender anim_tx;   // static: ~40 KiB
static SstAnimState anim_rx;    // static: ~60 KiB

static bool read_anim(const Actor *a, SstAnimNative *n) {
    const AnimLayout *L = &anim_layout[a->profile];
    if (!L->ok) return false;
    uint64_t mgr = a->address + L->state_mgr, anm = a->address + L->anm;
    uint64_t id = r64(mgr + 0x60);                       // mpStateID (HD, verify)
    *n = (SstAnimNative){0};
    if (id >= 0x7000000000ull && id < 0x7000000000ull + IMAGE_SIZE && state_name_ok(id))
        n->state = (uint32_t)(id - 0x7000000000ull);
    float end = rf(anm + 0x48), cur = rf(anm + 0x50);    // anmChr_c (HD, inferred)
    uint8_t mode = r8(anm + 0x54);
    uint32_t clip = clip_ref(a, anm);                     // CHR0 − mAnmFile, 0 if not provable
    if (clip && mode <= 4 && end > 0 && end <= 65536 && cur >= 0 && cur <= end) {
        n->clip = clip; n->mode = mode; n->frame = cur; n->length = end;
    }
    return true;
}
// Owner: after send_motion() for each followed actor.
//   SstEnemyAnim m; SstAnimNative n;
//   if (read_anim(a, &n) && sst_anim_sender_observe(&anim_tx, a->key, a->instance, a->profile, &n, now, &m))
//       sst_net_send_anim(&m);
// Follower: in follow_frame(), after the 0053 transform reconciliation:
//   sst_anim_begin_at(&anim_rx, &scene, load, owner, now); (same place as sst_motion_begin_at)
//   sst_net_poll_anim(receive_cb, &anim_rx) where receive_cb calls sst_anim_receive();
//   sst_anim_observe(&anim_rx, a->key, a->instance, a->profile);
//   SstAnimCommand c = sst_anim_steer(&anim_rx, a->key, a->instance, &n, now);
//   change_state → native_call(mgr vtable slot changeState, mgr, image_base + c.state)  [STATES]
//   SET_CLIP     → native_call(wrapper vtable slot setAnm(name,mode,blend), wrapper, chr0_name(c.clip), c.mode, c.blend)
//                  then setFrame(c.frame) and setRate(c.speed / native_tick_hz)
//   NUDGE/SET_FRAME → native_call(wrapper vtable slot setFrame, wrapper, c.frame)
```

Native calls must use the bridge's existing pattern for guest calls outside the bridge lock (see
patch 0003, "Keep vase native calls outside the bridge lock"), on the guest thread, only for
active, living, non-boss actors outside events and menus (the same gates as `follow_frame`).
UNVERIFIED Itanium/AArch64 vtable slots (8 bytes each, two destructor entries first):
`mdlAnmChr`/`AnmMdlWrapper`: play +0x10, **setFrame +0x18**, **setAnm(name, mode, blend) +0x20**,
setAnm(name, mode) +0x28, **setRate +0x30**. `sStateMgrIf_c`: initializeState +0x10,
executeState +0x18, finalizeState +0x20, **changeState +0x28**, refreshState +0x30,
getState +0x38, getNewStateID +0x40, **getStateID +0x48**, getOldStateID +0x50.

Never write raw `mpStateID` or `mCurrentFrame`. Changing state through `changeState` runs the
native finalize/initialize pair, so the follower's clip, sounds and hitboxes come from its own game
code. Health, defeat, spawning and lifetime are untouched: ENEMY 0x30 remains the only damage path.

## Live verification plan (debug-data-only, existing saves only, never New Game)

1. **Find per-profile offsets (read-only).** Add a probe behind `LARECOMP_DEBUG_DATA=1
   SST_ENEMY_ANIM_PROBE=1` that scans each supported live actor at 8-byte alignment from 0x430
   (after `dAcEnBase_c`) to 0x4000:
   - *State manager:* offset `X` where `q=r64(X)` and `r64(X+0x38)==q` (mState.mpID and mpStateID),
     `r64(X-0x08)==actor` (mpOwner), and `r64(q+8)` points to an ASCII string
     `dAc...::StateID_...`. Then `state_mgr = X − 0x28`. Log the profile, offset and state name.
   - *anmChr_c:* offset `Y` with finite `end=rf(Y+0x48) ∈ [1, 2000]`, `rf(Y+0x4C)==0` (start, typical),
     `0 ≤ rf(Y+0x50) ≤ end`, `r8(Y+0x54) ≤ 4`, nonzero `r64(Y+0x08)`, and `rf(Y+0x50)` advancing between
     ticks while the enemy moves. There can be several (texture-pattern anims use other types).
     Keep the one whose `end` changes when the logged state name changes.
   - *Clip:* in `r64(Y+0x08)` (AnmObjChrRes) find a pointer to bytes `"CHR0"`. Log
     `CHR0 − wrapper.mAnmFile` and the CHR0 name, and check the name against the
     `setAnm` strings in the decompiled `.cpp` for that enemy.
   Fight a Keese (E_KS 0x16D) and a Bokoblin (E_BC 0x17E) in Skyview Temple (D100), and a ChuChu
   (E_CHB 0x187). Expected: Keese state names include `dAcEKs_c::StateID_Wait/Chase/Attack/Damage`.
2. **Confirm vtables without mutating.** Call `getStateID` (+0x48) through the manager vtable and
   compare it with the direct read at `mgr+0x60`. Read the wrapper vtable +0x18/+0x20/+0x30 targets,
   and check them against the recompiled function table if it is symbolized.
3. **Two clients, policy `frames`.** Both stand still, the enemy idles: the frame-error histogram
   (log `sst_anim_steer` actions per second) should drop to KEEP. With `SST_TRACE`, log
   `accepted/rejected/clip_switches/frame_snaps/state_changes` from `SstAnimState` once per second.
4. **Policy `clips`, then `states`.** The owner fights while the follower watches: both screens
   should show the same attack windup and recoil. Record whether a mirrored attack aimed at the
   owner's Link can hit the follower's Link when they stand close together. Damage stays per client: check ENEMY
   health still converges and that a defeat is never undone.
5. Re-run the existing enemy reconciliation checks (0053) with the feature on: native position
   nudges should drop because both AIs now walk the same way.

## Known limits

- A follower in `states` mode executes the owner's state against its local world: an attack aimed
  at the owner's Link may swing at empty air on the follower's screen. This is the intended trade
  (matching what the owner sees), and the transform stays owner-driven.
- Unsupported or dynamically spawned enemies, bosses, minibosses and trials stay local (same lists
  as MOTION).
- Same-state re-entry without a clip restart is not visible to followers.
- Secondary animations (texture patterns, material colours, blends of two CHR0s) stay local.
