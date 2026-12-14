# Enemy animation/action-state sync (ENEMY_ANIM 0x35)

Status: the client side is implemented and tested offline (wire codec, owner change detection,
follower ownership/ordering, steering policy, client queue, embedded host, Node relay). The
engine bridge is engine patch 0063. **On by default** for every player since engine patch 0129
(owner decision 2026-12-13), policy `frames`; switch: **ESC -> Multiplayer -> Sync enemy
animations** (engine patch 0119) or `SST_ENEMY_ANIM=0`/`1`. Rate mirroring stays off by default. It covers the Bokoblin
(0x17E) only. It has run live with two full Windows clients on one PC (Faron Woods,
2026-12-09; see "Remaining work"). What it does live and what is still dry-run: see "Engine
bridge (patch 0063)" below. Last reviewed 2026-12-12 (protocol 47).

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

| Member | Wii | HD (LP64; +0x20 and +0x60 verified live for 0x17E, rest UNVERIFIED) |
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
the HD offset inside `AnmObjChrRes` is +0x40, see "Engine bridge (patch 0063)"). Send `clip = CHR0_address − mAnmFile_data`. This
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
u32 clip             (clip reference, 0 = unknown; then frame/length/speed/rate are 0)
u8  clip_serial      (advances on each clip change, mode change or one-shot restart)
u8  mode             (native play mode 0..4)
f32 frame            (0 <= frame <= length)
f32 length           (mEndFrame, 0 < length <= 65536)
f32 speed            (owner-measured frames per second, |speed| <= 600)
f32 rate             (owner native AnmObj update rate, 0 = unknown, else 0.25..4)
```

`speed` is wall-clock playback and drives frame prediction. `rate` is the native per-game-frame
rate (`GetUpdateRate`, AnmObj +0x2C) and drives rate mirroring; it does not depend on the owner's
fps. The owner sends 0 for a rate it cannot read or that falls outside 0.25..4.

The suffix after stage/room/layer is 41 bytes. The whole body is at most 51 bytes, or 53 when
forwarded, far below the 512-byte limit.

**Why a new type instead of trailing MOTION fields:** current hosts call
`fail(p, "Invalid enemy movement")` and disconnect the sender unless the MOTION suffix is exactly
46 bytes. The Node relay throws `invalid enemy movement` and drops the socket. Old clients reject
`r.o != n`. Trailing fields would therefore disconnect mixed-version players. Unknown types are
ignored everywhere: the host's `default: break`, the relay's `default`, and the client's `on_frame`.
When ENEMY_ANIM was added (protocol 45), mixed versions fell back to local animation without a
protocol bump. The later trailing `rate` field (above) changed the body, so protocol 47 now refuses
mixed builds at HELLO (`Update the mod: protocol mismatch`).

Host and relay rules (implemented): same ownership election as MOTION (sticky incumbent, else lowest eligible ID in
team+area, fresh living pose with flags `0x20`), the sample's area must equal the sender's,
forwarding only to the same team and exact area, dropped under backpressure (`tx_n >= TX_MAX/2`,
relay `writableLength >= 32768`). Malformed bodies are **ignored, never fatal**. ANIM never goes
over UDP, so state changes arrive in order. Refreshes cover loss.

## Client implementation (this change)

- `client/src/sst_enemy_anim.[ch]`: codec, validation, owner sender, follower state and steering.
- `client/src/sst_net.[ch]`: `sst_net_send_anim` (live TCP, never queued offline, skipped above
  32 KiB backlog) and `sst_net_poll_anim` (per sender/actor coalescing, presence generation).
- `client/src/sst_host.c`: `ANIM` forwarding. `server/relay.js`: `T.ANIM` forwarding.
- Bridge helpers used by engine patch 0063 (pure, CPU-tested): `sst_anim_layout` (per-profile
  offsets), `sst_anim_state_name_ok`, `sst_anim_clip_ref`, `sst_anim_policy_parse` and
  `sst_anim_frame_to_write`. `test_bridge_playout` models the native AnmObj frame, `fanm_c::play`
  and `setFrame`, with owner and follower at different rates (1.0 vs 0.92) and 40 ms delay. The
  follower stays within 2.3 frames, with no lag build-up.

Owner (`sst_anim_sender_observe`): sends on every state/clip/mode change or one-shot restart, at
most one extra packet with the first measured rate of a new clip, and an unchanged refresh every
250 ms. A native rate change on the same clip is sent at once (30 ms minimum gap). Speed is measured from consecutive native frames (loop-wrap aware, EMA 0.25), so 30/60 Hz
simulation and native `setRate` need no special handling.

Follower (`sst_anim_steer`), per actor per tick, returns a command:

| Situation | Command |
| --- | --- |
| no fresh owner data (600 ms) / wrong instance / invalid native read | `NONE`: native AI alone |
| policy STATES, states differ, owner state ≥ 100 ms old | `change_state` (at most once per 500 ms per state/serial); no clip forcing across states |
| clips differ (policy CLIPS/STATES) | `SET_CLIP` with predicted frame, blend 4; cooldown 200 ms unless the owner's serial changes |
| sample not from the current owner (or the previous one within 400 ms of the handoff) | `NONE` |
| same clip, a one-shot the owner has finished (resting on its last frame) | `KEEP`: the follower's own run plays out |
| same clip, a one-shot, policy `loops` | `KEEP`: one-shots stay with the local AI |
| same clip, error ≤ 1.5 frames and not correcting, or error ≤ 0.5 frames | `KEEP` (correction ends) |
| same clip, error ≤ 10 frames otherwise | `NUDGE`: pull 60% of the error, at most 2 frames per write (no overshoot); correcting until ≤ 0.5 |
| same clip, larger error or owner restart | `SET_FRAME` to the predicted frame |
| `NUDGE`/`SET_FRAME` target equal to the last one for this owner clip instance, within 300 ms | `KEEP` (no repeated identical write) |

Frame writes use hysteresis (2026-12-13): a correction starts above 1.5 frames and runs until the
error is 0.5 frames or less, then nothing is written until the error leaves 1.5 frames again. The
state is level-based on each tick's read, so a write the bridge skipped changes nothing.
`sst_anim_frame_to_write` also refuses a write within 0.01 frames of the native frame. Writes per
second for one actor in `enemy_anim_test` (before → after): bridge playout (0.92 vs 1.0 rate, 30 Hz)
30.1 → 3.6, with rate mirroring 19.1 → 0.25, two-client clip playout (62.5 Hz, 15% loss) 57 → 5.5
(that last figure also includes the prediction fix below). The rate depends on drift and was
measured for one rate pair (1.0 vs 0.92); it needs a live count.

The predicted frame is `frame + speed × (age + latency_ms)`. Loops wrap and one-shots clamp. Age is
capped at 750 ms (`SST_ANIM_TIMEOUT_MS` + `SST_ANIM_LATENCY_MAX_MS`, every sample steering still
accepts). At 400 ms, one lost 250 ms refresh froze the prediction; the old edge-hugging pull hid
it (worst 2.39 frames), the stronger pull exposed it (3.5 frames). Now 0.41 frames. `latency_ms` should be RTT/2 from `sst_net_diagnostics` (capped at 150).
Errors wrap across a loop's seam. Policies: `FRAMES` re-phases only the clip native AI already
plays and never changes clips (safest first step). `LOOPS` (`SST_ENEMY_ANIM_POLICY=loops`, opt-in) is
`FRAMES` for looping clips only: one-shots (attack, damage) are never written, so no write crosses a
frame native AI tests for. `CLIPS` forces clips regardless of AI state and
can fight local AI. `STATES` mirrors AI state first, then lets clips and frames converge (the intended end state).

Tests (`make enemy-anim-test`, also part of `make test`, ASan+UBSan):
`tests/enemy_anim_test.c` (codec/layout, validation, prediction, sender, ordering/handoff/reconnect,
steering, states, and a two-client playout with 60 ms latency and 15% loss: every owner clip change
reaches the follower in one command, with no thrash, about 64 ms of clip mismatch per change and a
steady-state frame error ≤ 0.5 frames), `test_frame_hysteresis`, `test_loops_policy`, `test_layout_table`, `tests/anim_net_test.c`, `tests/anim_host_test.c`,
`tests/relay_anim_test.js`.

## Engine bridge (patch 0063)

`enemy_anim()` in `runtime/hle/sst_world.c`. It runs on the ordinary 30 Hz world tick right after
`movement()` (MOTION), under the same gates: enemy sync and enemy motion on, not a boss stage,
trial, event or native menu. It never runs on the intervening per-frame `follow_frame` path.

### How to run

The switch is the Multiplayer tab checkbox **Sync enemy animations** (saved as
`sst_sync_enemy_anim`, default on since engine 0129), with **Also match animation speed** under it for rate mirroring
(`sst_sync_enemy_anim_rate`, default off; only acts while animation sync is on). Both are greyed out
unless enemy damage and movement sharing are on. A set, non-empty `SST_ENEMY_ANIM` / `SST_ENEMY_RATE`
overrides the saved value for that session in both directions (exactly `1` = on, anything else = off)
and is never saved; the checkbox then shows the effective state, greyed out. Policy and dry run stay
environment-only; the shipped policy is `frames` (every clip, not loops-only).

Settings migration: `sst_settings_save` writes `sst_settings_version = 1` first. A file without that
key comes from a build where the default was off, so its `sst_sync_enemy_anim = 0` is ignored once
(`sst_settings_loaded`, called by engine `settings_load` after its pass); the next save records the
version, and an off chosen after that is kept. `SST_ENEMY_ANIM=0` still forces off.

Toggling at runtime is safe and takes effect on the next world tick. Off: the owner stops sending
(its sequences are kept, so followers that stayed on accept its next packet), and the follower drops
every track and owner sample, so nothing stale is steered when it comes back on
(`sst_anim_reset`). Followers of an owner that turned it off stop steering after 600 ms. Turning only
rate mirroring off forgets its per-actor bookkeeping (`sst_anim_rate_forget`), so a re-enable is not
read as a native override. A rate already written stays on the enemy until native AI sets its own
(state entry or a new clip), as when an owner leaves. Tests: `client/tests/enemy_anim_test.c`
`test_runtime_toggle`, `client/tests/unit.c` `test_settings`.

```sh
export SST_ENEMY_ANIM=1                 # optional override: "1" = on, other non-empty = off, unset = setting
export SST_ENEMY_ANIM_POLICY=frames     # frames (default) | loops (frames, looping clips only) | clips | states
export SST_ENEMY_ANIM_DRYRUN=1          # optional: log frame writes instead of making them
export SST_TRACE=1                      # optional: also log the first live setFrame lines per second
```

Set them for every client, in the environment that starts the runtime (Windows: `set ...` in the
`cmd` that starts the game). Both clients need it on: the owner streams, the followers steer. Lines
are prefixed `[sst-enemy-anim]`. Once per second there is a summary with `sent`, `received`,
`accepted`/`rejected`, `reads`, `read_fail` (by cause: `wrapper`/`record`/`obj`), `no_state`, `keep`,
`writes`, `dry_frames`, `dry_clips` and `dry_states`. Up to 8 detail lines per second print for
dry-run actions. A one-time `layout mismatch` line means the wrapper vtable check failed for a
profile, and nothing is written for it.

### Supported profiles (table-driven)

Rows live in `client/src/sst_enemy_anim_layouts.inc` (one `SST_ANIM_LAYOUT(...)` line each, with a
required evidence note); `sst_anim_layout()` returns a row only if `sst_anim_layout_valid()` accepts
it: a regular non-boss enemy profile, 8-aligned offsets inside 0x10000, `mpStateID − mpOwner = 0x40`,
the wrapper read range clear of the state manager, a `dAc…_c` class name. `test_layout_table` checks
every row and fails on duplicates. Actors whose profile has no valid row are never read or written.
To add a profile, add a row only once its offsets are confirmed (probe 0060 plus a check of its
`initializeState_*` code). The validator checks shape, not truth: never add an inferred row.

| Profile | AnmMdlWrapper | mpOwner (mgr+0x20) | mpStateID (mgr+0x60) | State class |
| --- | --- | --- | --- | --- |
| 0x17E E_BC Bokoblin | actor+0x470 | actor+0x1918 | actor+0x1958 | `dAcEbc_c` |

Evidence for the Bokoblin row:
- The live probe (0060) found `dAcEbc_c::StateID_Standby` at actor+0x1920 with `owner@-8=1` and
  `same@+38=1`. That places the manager at 0x18F8, `mpOwner` at 0x1918 and `mpStateID` at 0x1958,
  as predicted.
- The probe found the embedded `anmChr_c` record at actor+0x4C8: `off` is the record start
  (`rec = actor + off`), with `end` +0x48 = 30, `cur` +0x50, mode +0x54.
- In the recompiled main image, `dAcEbc_c::initializeState_Standby` (0x70002A6EB8, reached from
  the state object img+0x1573080, number 458) calls `AnmMdlWrapper::setAnm(name, 4, 10.0)` on
  `this+0x470`, then `SetUpdateRate` through `this+0x4D0` (= 0x470 + 0x58 + 8, `mAnm.mpAnmObj`)
  with a random rate. Bokoblins therefore play their idle at per-actor random speeds.

### HD native layout used (SSHD 1.0.0, from the recompiled main image)

| Object | Field | HD | Evidence |
| --- | --- | --- | --- |
| `d3d::AnmMdlWrapper` | vtable | img+0x155F040 (`AnmMdlWrapper2`: img+0x155F1C0) | relocations: slot +0x18 = 0x7000013A8C |
| | `mMdlFile`, `mAnmFile` | +0x08, +0x10 | `mdlAnmChr::setAnm` 0x7000F15D34 looks up `mAnmFile` (+0x10) first, then +0x08 |
| | `mMdl`, `mAnm` | +0x18, +0x58 | same function: `anmChr_c::setAnm(this+0x58, this+0x18, mode)` |
| | `mpSoundSource` | +0xB0 | `AnmMdlWrapper::setFrame` |
| | vtable slots | ~D1 +0, ~D0 +8, play +0x10, **setFrame +0x18**, setAnm(name,mode,blend) +0x20, setAnm(name,mode) +0x28, setRate +0x30 | vtable contents |
| `AnmMdlWrapper::setFrame(f32)` | function | **0x7000013A8C** (first word 0xFC1D0FE8) | body = `mAnm.mpAnmObj->SetFrame(f)` (AnmObj slot +0x30), `mAnm.mCurrentFrame = f`, then `syncAnmFrame` (sound source slot +0x208) |
| `m3d::anmChr_c` | vtable | img+0x1688590 | getType (+0x10) returns 0 (CHR); play (+0x20) = `fanm_c::play` 0x7000F1D0C0 |
| | `mpAnmObj`, end, start, current, mode | +0x08, +0x48, +0x4C, +0x50, +0x54 (u8) | `fanm_c::play` 0x7000F1D0C0 |
| `nw4r::g3d::AnmObjChrRes` | vtable | 0x7001698138 | constructor 0x7000FD8A5C |
| | frame, rate | +0x28, +0x2C | GetFrame (slot +0x38) 0x7000FD8D3C, GetUpdateRate (+0x50) 0x7000FD8F10 |
| | `ResAnmChr` (CHR0) | +0x40 | constructor; SetFrame 0x7000FD8C60 |

`fanm_c::play` on HD reads the frame from the AnmObj (`GetFrame`), copies it to `mCurrentFrame`
(+0x50), and calls `SetFrame(frame + rate × global)`. The global is a frame-rate scale at
0x700181BD38. So `mCurrentFrame` is one step behind the AnmObj frame, and writing it does
nothing. **The bridge never writes +0x50 or the AnmObj frame field.** Both clients read the
AnmObj frame (+0x28), which is exactly what the native `setFrame` sets, so reads and writes
use the same frame and there is no one-step lag.

### Reads (every tick, every pointer re-validated; nothing cached)

Per supported, live (`motion_actor_live`), unambiguous actor:
1. `r64(actor+0x1918) == actor`, then `id = r64(actor+0x1958)`. `probe_state_name` checks that `id`
   and its vtable and name lie in the main image and copies the name into a local buffer. The name
   must match `dAcEbc_c::StateID_<name>` (`sst_anim_state_name_ok`). State reference = `id − MAIN_BASE`,
   otherwise 0.
2. `w = actor+0x470`: `r64(w)` must be one of the two wrapper vtables, and slot +0x18 must equal
   0x7000013A8C.
3. `rec = w+0x58`: `r64(rec) == img+0x1688590` (`anmChr_c`).
4. `obj = r64(rec+0x08)`: 8-aligned, in the actor's region (`probe_region`), and `r64(obj) == 0x7001698138`.
5. `chr0 = r64(obj+0x40)`: in the actor's region and starts with `"CHR0"`. Clip reference =
   `chr0 − r64(w+0x10)` (`mAnmFile`), or `0x80000000 | (chr0 − r64(w+0x08))`. 0 if neither lies
   within 1 GiB (`sst_anim_clip_ref`).
6. `end = f32(rec+0x48)`, `mode = u8(rec+0x54)`, `frame = f32(obj+0x28)`. These are only used if
   `sst_anim_native_valid` passes (`0 ≤ frame ≤ end ≤ 65536`, `mode ≤ 4`).

If any of steps 2 to 4 fails, the actor is skipped for this tick. Its state may still be missing.

### Owner side (live)

The MOTION owner (`sst_net_motion_owner`) feeds each read into `sst_anim_sender_observe()` and sends
ENEMY_ANIM with `sst_net_send_anim()`. The owner only reads. Menus and events call
`sst_anim_sender_pause()`. While another player owns the area the sender is simply not fed; when
ownership returns, `sst_anim_sender_observe()` sees the gap (over 250 ms) and measures the speed
again instead of reading the gap as playback. Pause forgets observations but keeps per-actor sequences, so
followers holding the last sample accept the stream again on resume. Only a load or area change
restarts sequences.

For the first live run, use `SST_ENEMY_ANIM_DRYRUN=1` on the follower and compare its
`dry_frames` count with `keep`. Bokoblins play idle at random rates. Before frame hysteresis a live
follower called `setFrame` on most ticks for each nearby Bokoblin; the CPU model now writes about
3–5 times per second per drifting actor (see the steering table). Every call also re-syncs the
actor's sound source, so still listen for sound stutter.

### Follower side

Further gates: online, `sync_enemies` and `sync_enemy_motion` on, the owner present in the same
team and area with a fresh living pose, no pause window, `boss_latch`, event, native menu or busy
reloader, and the `DELETE_REQUEST`/`TRIGGER_ENTRANCE` prologue words intact. `latency_ms` = RTT/2.
Per actor: `sst_anim_observe`, `anim_read`, `sst_anim_steer`, then:

| Command | What happens |
| --- | --- |
| `NUDGE` / `SET_FRAME` (same clip, mode and native length) | **LIVE** (unless `SST_ENEMY_ANIM_DRYRUN=1`): `sst_anim_frame_to_write` wraps (loop) or clamps to `end−1` (one-shot). Then, immediately before the call, the actor is re-checked live, `anim_read` is repeated (same wrapper, clip and mode), the world is still quiet, and the word at 0x7000013A8C is still 0xFC1D0FE8. Then `AnmMdlWrapper::setFrame(wrapper, f)` runs on the guest thread with the full CPU state saved and restored. This is the only guest write. |
| `SET_CLIP` (policy `clips`) | **DRY-RUN**: logs `dry-run setAnm` (native clip, owner clip, mode, frame, blend). The native `setAnm` takes a clip *name* in guest memory, and resolving the name from the CHR0 on HD is not done yet. |
| `change_state` (policy `states`) | **DRY-RUN**: logs `dry-run changeState` with the local state name and the owner's name. The owner's reference is validated the same way as a local read. No HD `changeState` entry point was verified, and forcing AI states could run attack/damage initialisers without the native preconditions. |
| `KEEP` / `NONE` | nothing |

With the default policy `frames`, steering never produces `SET_CLIP` or `change_state`. Only
same-clip re-phasing happens, and that path is live. Health, defeat, spawning, transforms, AI state
and clip choice are untouched by this patch.

### Remaining work

- Live run: done (2026-12-09, two full Windows clients, policy `frames`). Owner election, follower
  reconciliation (0053, 0068) and the ENEMY_ANIM bridge with `setFrame` nudges were verified in
  Faron Woods at 57–60 fps; buffered stderr (0073) fixed the earlier slowdowns. Receipt:
  `validation/windows-skel59-live-20261209.json`. Probe 0060 is diagnostic only and drops the game
  to 0.2 fps, so leave it off in play. Not yet run on two separate PCs.
- Boss/miniboss sync stays off. Each player fights their own boss, and boss completion flags are
  not shared (`docs/story-sync-policy.tsv`). That avoids setting a completion flag on a save whose
  boss is still alive.
- Bokoblins randomize their idle rate per actor, so a follower drifts against the owner and
  receives periodic `NUDGE`s. Patch 0081 mirrors the owner's rate through `AnmMdlWrapper::setRate`
  (main+0x13d60, slot +0x30). It is off by default: tick both Multiplayer tab boxes or run with `SST_ENEMY_ANIM=1 SST_ENEMY_RATE=1`,
  first with `SST_ENEMY_ANIM_DRYRUN=1`, and grep `[sst-enemy-rate]`. It writes only for matching
  looping clips, when the rates differ by more than 0.02, at most every 500 ms per actor, and backs
  off for 2 s when native code changes the rate. Live (2026-12-10, Faron Woods): the native call is safe (19140 writes, none skipped or overridden), but the target was then the owner's `speed` / 30, which is wall-clock playback, so a 25 fps owner drove followers to 0.83x (slow motion). Fixed: the owner now sends its native `GetUpdateRate` value in the `rate` field and followers copy it directly; `speed` / 30 remains only as the fallback when `rate` is 0 (unknown). Needs a live re-run before turning it on by default.
- Clip forcing: resolve the CHR0 name (or find the per-actor current-animation name pointer;
  Bokoblin keeps one at +0x1EF0 in Standby) and call slot +0x20.
- States: identify the HD `sStateMgr_c::changeState` and decide which states are safe to force.

Never write raw `mpStateID`, `mCurrentFrame` or the AnmObj frame field.

## Ownership robustness audit (2026-12-12, CPU)

MOTION and ENEMY_ANIM share one owner per team and area. `tests/motion_test.c`
(`ownership_scenarios`) runs four clients and a host on a fake clock with 20–80 ms latency. It uses
the real election functions and the host's `motion_owner` rule. In every case the host relays one
owner, without a gap over 250 ms once settled, and every client names that owner.

| Case | Result |
| --- | --- |
| Two players enter an empty room in the same tick | Both claim. The host relays one. The other defers on the first relayed MOTION. |
| Two more arrive together | They listen (1.2 s), hear the owner and never claim. |
| Owner dies, then is revived in place | Next eligible ID within 0.5 s. The revived player does not take the room back. |
| Owner opens a menu or enters a cutscene, then returns | Lowest eligible ID within 0.5 s. The returning player defers. |
| Owner leaves the room or layer, then comes back | The stream moves once and stays. **Fixed:** see below. |
| Owner's uplink stalls 3 s (TCP backlog) | Incumbency ends after 1 s and another player takes over. The late burst is refused. |
| A lower ID cannot hear the owner (downlink drops MOTION) | It claims after 1 s. The host refuses it. One relayed packet ends the split. |
| Two players leave in the same tick | Of the rest, only the lowest ID claims. |
| Owner disconnects | The remaining player owns the room. |
| Enemy killed by a follower | The follower's actor has health 0, so it is no longer steered. The defeat reaches the owner as an ENEMY event (`enemy_motion_merge_test.c`). |
| Enemy respawns with the same key | A new instance resets the follower's track and the owner's ANIM source. MOTION sequences are global and keep rising. |

Fixed in this audit:

- **Return to a room.** Poses are relayed inside one area only. A client that came back to a room
  still held its teammates' poses from the earlier visit. They were stale, so the client saw itself
  alone and claimed the enemies at once with fresh spawn positions. The host refused the packets,
  but the client did not follow until the owner's next MOTION arrived. A stale pose now counts as
  "not posed yet" (`sst_motion_area_pending`), so the client waits for the first relayed pose.
- **Samples from a former owner.** `sst_anim_steer` kept steering toward the last sample of a player
  that had paused, left or lost the election, for up to 600 ms. It now requires the sample's sender
  to be the owner, or the previous owner inside the 400 ms handoff.
- **Finished one-shot.** With the owner resting on the last frame of a one-shot (an attack it played
  earlier), a follower whose own AI started the same clip was jumped to the end, which skipped the
  local attack. A finished owner one-shot no longer moves the follower's frame.
- **Speed after a gap.** See "Owner side" above.

### Before ENEMY_ANIM can be on by default

The owner turned it on by default on 2026-12-13 (engine 0129, policy `frames`, rate mirroring still
off). The items below were the open risks at that decision and still want a live look
(the CPU-side parts of 2–4 were done 2026-12-13):

1. A session on two separate PCs with the feature on. All live evidence is two clients on one PC.
2. Sound. Every `setFrame` re-syncs the actor's sound source. Frame hysteresis cut the CPU-model
   write rate from about 30 to about 4 per second per drifting actor (rate mirroring: under 1).
   Still needs live: listen for stutter, read the real rate from the per-second `writes=` line, and
   check that the rarer, larger corrections (0.9 frames at the 1.5-frame edge, up to 2 frames per
   write for larger drift; under `frames` this includes playing one-shots) are not visible.
3. One-shots. A frame write can move a follower's attack or damage clip across a frame that native
   AI tests for (hit window, sound, state end). The finished-owner case is fixed, and policy `loops`
   (opt-in) leaves all one-shots to local AI. The owner chose `frames` as the default (2026-12-13);
   `loops` stays available.
4. Coverage. Only the Bokoblin (0x17E) has a layout row. The table is now data
   (`sst_enemy_anim_layouts.inc`) with per-row validation; other enemies stay local until their
   offsets are confirmed with probe 0060.
5. A switch. Done for the game: Multiplayer tab checkboxes with saved settings (engine 0119), env
   vars still override. The launcher does not show it yet.
6. Clip and state forcing stay dry-run. With `frames` the follower's AI still picks its own
   attacks, so the main complaint (different actions on each screen) is only partly addressed.

Mixed settings are safe: a client with the feature off sends nothing as owner and ignores ANIM as
follower. There is no handshake: the owner sends only when its own switch is on, and the host and
relay forward ANIM from the current motion owner to every same-team peer in that area, without any
opt-in. So with the default on, every client
syncs; an owner that turned it off (or runs an older build) only leaves followers on native
animation after 600 ms.

## Live verification plan (debug-data-only, existing saves only, never New Game)

1. **Find per-profile offsets (read-only probe, engine patch 0060).**

   **What it does.** `enemy_probe()` in `runtime/hle/sst_world.c` runs on the world tick right after
   `find_actors()` (outside trials). For each discovered regular enemy that passes
   `motion_actor_live()` (alive, active, current room, same key/instance), it scans the actor once
   per second, at 8-byte alignment from +0x430 (after `dAcEnBase_c`) up to the window
   (`SST_ENEMY_PROBE_WINDOW`, default 0x2000, clamped to 0x480..0x4000). The default is larger than
   0x1000 because the Wii state managers of `dAcEKs_c` (Keese) and `dAcEsm_c` already sit at 0x988 and
   0x9B0, and HD layouts are larger. It only reads (`r8/r32/r64` into locals), never writes guest memory, and never calls
   guest code.

   **How to run.** Use an existing save, never New Game. The world tick returns before actor discovery
   unless the client status is `SST_ONLINE` (handshake complete). Host a session and wait for Online:
   a solo host should be enough, because the embedded host's own client still completes the handshake,
   but this was not run live. Enemy sync options do not gate the probe. Set the variables in the
   environment that starts the game runtime, and capture its stderr:

   ```sh
   export LARECOMP_DEBUG_DATA=1 SST_ENEMY_PROBE=1
   # optional: export SST_ENEMY_PROBE_WINDOW=0x4000   (if a profile shows states=0 at 0x2000)
   <start the SST game runtime from this shell, as for other LARECOMP_DEBUG_DATA runs> 2> probe.log
   grep '\[sst-enemy-probe\]' probe.log
   ```

   Performance: the probe logs about 45 lines per frame and drops the game to roughly 0.2 fps. Use it only
   for layout discovery, never during sync or gameplay tests (a 5 s frame makes every peer pose look stale
   and splits enemy motion ownership).

   On Windows, `set LARECOMP_DEBUG_DATA=1` and `set SST_ENEMY_PROBE=1` in the `cmd` that starts the game
   (the runtime's stderr carries the lines). Both variables are required, and `SST_ENEMY_PROBE` must be exactly `1`.
   Each probed actor prints at most 16 `state` lines, 24 `anm` lines and one `summary` line per second.
   `states=`/`anm=` in the summary count every hit, including those not printed. Up to 64 actors are
   tracked. Extra actors wait for a slot older than one second, so no actor logs faster than once per second.

   **Pointer validation.** No scanned value is dereferenced unless it passes these checks:
   - A state ID `q` must be 8-aligned and `[q, q+0x18)` must lie inside the main executable image
     (`g_modules[0]`, base `MAIN_BASE`, size covering text+ro+data+bss). Its vtable `r64(q)` and name
     pointer `r64(q+8)` must also lie in the image. The name is copied byte by byte into a 96-byte local
     buffer, stopping at the image end. It must be NUL-terminated, contain only `[A-Za-z0-9_:]`, and match
     `dAc<cls>::StateID_<name>`. Guest bytes are never handed to libc string functions or `%s`
     unchecked.
   - An embedded record lies inside the actor window (bounded below). A pointed record, its
     `mpAnmObj` (embedded or pointed) and any `CHR0` pointer must pass `ptr()` (inside
     `GUEST_LO..GUEST_HI`) **and** lie in the same known region as the actor: guest heap
     `HEAP_BASE..+HEAP_MAX`, alias `ALIAS_BASE..+ALIAS_SIZE`, or HLE heap. If the actor is in none of
     these, they must lie in the image. The summary prints the actor's `region=`. Pointed records
     inside the scanned window are skipped because the embedded scan already covers them. On Linux/macOS the whole window is mapped RW. On
     Windows the vectored handler commits any page in the window on first touch, so a validated read
     cannot fault. The region restriction keeps stray values from committing unrelated memory.
   - The actor window itself is checked with `ptr(actor, window + 0x58)` before scanning.

   **Output and what confirms each offset.**

   ```
   [sst-enemy-probe] t=.. actor=A profile=0x16d state off=0xNNN id=.. img+0x.. num=N name=dAcEKs_c::StateID_Wait owner@-8=1 same@+38=1
   [sst-enemy-probe] t=.. actor=A profile=0x16d anm embedded off=0xMMM rec=.. end=40.000 start=0.000 cur=12.500 mode=0 anmobj=.. adv=1 prev_end=40.000 prev_cur=7.000 chr0=.. chr0@obj+0x..
   [sst-enemy-probe] t=.. actor=A profile=0x16d key=.. summary region=heap window=0x2000 states=3 anm=2 logged_states=3 logged_anm=2
   ```

   - **State manager / `mpStateID` +0x60:** look for a `state` line with `owner@-8=1 same@+38=1` at
     offset `X`. This is `mFactory.mState.mpID` (manager +0x28), with `mpOwner` at +0x20 equal to the
     actor. A second `state` line at `X+0x38` with the same name is `mpStateID` (manager +0x60). Lines at
     `X+0x28`/`X+0x30` (manager +0x50/+0x58, `mpNewStateID`/`mpOldStateID`) may appear after a state change.
     Then `state_mgr = X − 0x28` for that profile, and the +0x60 offset is confirmed. If the pair shows up at a
     different distance, the LP64 manager layout is wrong. Use the observed distance and record it here.
     The name must follow the fight (Wait → Chase/Attack → Damage) across consecutive seconds.
   - **`sStateID_c` layout (+0x08 name, +0x10 number):** any accepted `name=` already proves +0x08. `num`
     should be small and stable per name.
   - **`anmChr_c` end +0x48 / current +0x50 / mode +0x54:** look for an `anm` line whose `end` stays
     fixed while `adv=1` (current changed since the previous second, same end), and whose `end`
     changes when the logged state name changes. `adv=-1` means no previous sample. `mode` must
     match the clip kind: 0 = loop (idle/walk), 1 = one-shot (attack/damage). An `embedded` hit at offset `Y`
     gives `anm = Y` for that profile. A `pointed` hit means the actor holds a pointer at `Y` to the record.
     Expect a few false positives (static texture-pattern anims often show `adv=0` and an unchanging
     `end`). Keep the candidate that tracks state changes across several samples.
   - **Clip reference:** `chr0=` non-zero gives the CHR0 resource reached from `mpAnmObj`, and
     `chr0@obj+0x..` gives its offset inside `AnmObjChrRes`. The `chr0` address should change exactly when
     `end` changes. Two actors of the same profile playing the same clip should show the same
     `chr0`. `mAnmFile` is not located by the probe yet: confirm it separately before computing
     `clip = CHR0 − mAnmFile`.

   Fight a Keese (E_KS 0x16D) and a Bokoblin (E_BC 0x17E) in Skyview Temple (D100), and a ChuChu
   (E_CHB 0x187). Expected: Keese state names include `dAcEKs_c::StateID_Wait/Chase/Attack/Damage`.
   Record the confirmed `state_mgr`/`anm` offsets per profile in this file before implementing the bridge.

   **If nothing matches.** `states=0` for every profile at window 0x4000 means the `sStateID_c` name is not
   at +0x08 or the manager does not hold the ID directly. `anm=0` everywhere means the inferred
   `mpAnmObj` +0x08 or `start` +0x4C positions are wrong (the record test requires both), or
   `region=other` shows an actor outside the regions above. Relax those checks in the probe first.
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
