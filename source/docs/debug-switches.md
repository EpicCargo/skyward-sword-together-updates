# Debug, test and diagnostic switches

Release-hardening inventory (2026-12-13, engine patches 0001-0129, protocol 47). It lists every
switch that is not a normal player setting, how it can be turned on, what it can harm, and how a
release build guards it.

## How a switch can be turned on

- **Environment variable only.** Nearly everything below. The Windows launcher starts the game
  with the launcher's own environment plus `LARECOMP_DATA_ROOT`, `SST_BUILD_JOBS` and, for an
  online room, `SST_AUTOCONNECT`, `SST_AUTOHOST` and the `SST_SESSION_*` values. It has no option,
  config key or command line that adds a debug switch. A player gets one only by setting a variable
  in Windows or in a shell before starting the launcher or `skyrecomp.exe`.
- **Request file.** Dev commands are read from a file whose path comes from an environment
  variable, so they need the variable first.
- **Settings file (`skyrecomp.ini`).** Only the `sst_*` keys behind the Multiplayer tab, plus the
  base engine's keys. None of them is a debug switch (see "Base engine" for the one that was).
- **In-game menu.** ESC > Developer. Diagnostics are read-only. Moon jump, Noclip and Teleport
  anywhere are there for every player (next section); they are not debug switches.

## Developer travel tools (available to everyone)

Owner decision (2026-12-13): Moon jump, Noclip and Teleport anywhere are shown in ESC > Developer
and usable by every player, with no switch. `sst_dev_tools_unlocked()` (`client/src/sst_dev_tools.c`)
is always true; engine patch 0125 still asks it before drawing the tools and before the game thread
runs a destination request, so nothing in the engine changed. The old `SST_DEV_TOOLS` variable is
ignored: it unlocks nothing, locks nothing and does not raise the warning below.

| Tool | Every session |
| --- | --- |
| Moon jump, Noclip (Developer tab) | shown, off until ticked, reset when the session resets |
| Teleport anywhere (Developer tab) | shown and usable |
| Teleport to player (Multiplayer tab) | shown and usable |
| Developer diagnostics, Copy diagnostics | shown |

Using them is not a warning case, but free travel and noclip can reach story triggers out of order,
and with progress sharing on those flags reach the whole team. [Playing](playing.md) says so.
Tests: `client/tests/dev_tools_test.c`, `scripts/tests/test_release_gate.py`.

## Warning when a switch is active

At start-up the client writes one line naming every active switch of the table in
`sst_dev_tools.c`, for example:

    [sst-debug] WARNING: 3 debug switches active, not a normal play session: LARECOMP_DEBUG_DATA SST_ENEMY_PROBE SST_TRACE | heavy probes can lower the frame rate | test commands can change this save and the team's shared progress

The same line is shown at the top of ESC > Developer, a short form goes to `sst-netdiag.log`, Copy
diagnostics includes the names, and the line repeats every ten minutes while a heavy probe is on.
Nothing is printed in a clean session.

## Dev commands (`SST_DEV_REQUEST_FILE`, engine `runtime/hle/sst_dev.c`)

Needs `LARECOMP_DEBUG_DATA` **and** `SST_DEV_REQUEST_FILE=<path>`. The file holds one command and
is deleted when read. No menu, launcher or settings path reaches these.

| Command | Effect | Risk |
| --- | --- | --- |
| `storyflag <id> <0\|1>` | sets or clears a live story flag through the game's own setter, after a save backup | **changes this save; a rise is sampled and shared with the team like a played one** |
| `sceneflag [<table>] <bit> <0\|1>` | engine 0141: sets or clears one scene switch (bit 0-127) in the live scene table, after a save backup, with the write a received switch uses. A table (0-25) is only a check: any other than the live one is refused. Logs `[sst-dev] sceneflag table=T bit=B id=T*128+B 0 -> 1 (read back 1)` | **changes this save; a rise is sampled and shared with the team like a played switch** (not inside a boss or Silent Realm). It does not run what the switch would trigger in game |
| `storydump` | read-only (engine 0130): logs every set boolean story ID through the lookup `storyflag` uses, as `[sst-dev] storydump set k/n: <ids>` lines and a final `done: N ids` count | none; reads only |
| `storydump defs` | read-only: logs the game's id table as `id:word.bit/width` for `scripts/story-diff.py --defs` | none; the log is local game-derived data, do not commit or share it |
| `warp <index>` | Teleport anywhere to a catalogue arrival | out-of-order story triggers, shared as above |
| `peer <id>` | Teleport to player | same as the menu button |
| `moon <0\|1>`, `noclip <0\|1>`, `speed <n>` | movement tools | sequence breaks |
| `place <x> <z> [yaw]` | writes Link's x/z (height kept) into the position and the old position (engine 0143; a place across a wall was seen clamped short of it, consistent with the collision sweep from the old position), re-asserts for up to 10 updates while more than 50 units off and logs `[sst-dev] test place read back (x, z) after N ticks` (`(not held)` if it never held), or `... read back stopped ...` when a load, void-out or other player ends the follow-up | can place Link out of bounds |
| `kill`, `hp <n>` | writes current health | kills or heals the local player |
| `throwpoke <n>`, `watchp <off> <len>` | throw-gesture override, write watch on the player | test plumbing; `watchp` is slow |
| `rejoin` | joiner drops and reconnects | brief resync |

With `SST_TRACE`, a receiver logs each teammate scene switch it takes once, as
`[sst-world] applied kind=2 id=<table*128+bit> table=<t> bit=<b> wrote=<0|1>` (`wrote=0`: the bit was
already set). Story and item applies keep their `applied kind=0|1 id=<id>` line.
Engine 0142 adds, for scene switches only: the sender's `[sst-world] sent kind=2 id=I table=T bit=B`
when it learns and sends a rise, the receiver's `received kind=2 id=I ...` (once per id until applied)
and `held kind=2 id=I ... reason=R` once per id and reason while it stays pending. R is the first
blocking gate: `progress` (sync off or bind paused), `boss`, `trial`, `event` (cutscene or dialogue),
`paused`, `action` (unsafe action), then `table` (another live table) or `backup` (no save backup).

`SST_RECOVERY_FILE=<path>` accepts `resync`, `reload` and `peer <id>` without the debug switch;
these are the same recovery actions as the menu. Its fault injections (`shop-proof`, `bug-proof`,
`ammo-proof`, `shield-proof`, `sword-proof`, `enemy-delay`, `enemy-zero`, `enemy-hold-health`,
their `-resume` forms, `scene-history-reload`) need `LARECOMP_DEBUG_DATA` and deliberately corrupt
local shop/ammo/enemy state to test repair. `SST_PICKUP_TEST_FILE=<path>` (with
`LARECOMP_DEBUG_DATA`) spawns a real item pickup next to Link: free items, shared if picked up.

## SST switches

Gate: "debug" means the switch does nothing without `LARECOMP_DEBUG_DATA`. All are environment
only. Classes: P changes save or shared progress, H heavy, L logging, T test plumbing.

| Switch | Class | What it does | Gate | Risk |
| --- | --- | --- | --- | --- |
| `LARECOMP_DEBUG_DATA` | P T | master test switch: unlocks dev commands, fault injection and probes | itself | everything below it |
| `SST_DEV_REQUEST_FILE` | P T | dev command mailbox (above) | debug | save and team progress |
| `SST_STORY_TRIAL=<ids>` | P | adds up to 16 story IDs to the shared set (research) | debug | shares story flags the policy holds back; a teammate without the same list ignores them (`sst_world_flag_allowed` filters on receive) |
| `SST_RECOVERY_FILE` | P T | recovery mailbox and fault injection (above) | faults: debug | local state faults |
| `SST_PICKUP_TEST_FILE` | P T | spawns an item (above) | debug | free items |
| `SST_ENEMY_PROBE=1`, `SST_ENEMY_PROBE_WINDOW` | H | enemy layout probe (engine patch 0060): scans actor memory every tick | debug | **about 0.2 fps** in the live harness; read-only |
| `SST_MESH_CENSUS=1` | H | hashes and logs gameplay draw geometry (`sst_census.c`) | none | lower fps, large log; read-only |
| `SST_POSE_PROBE=1`, `SST_POSE_PROBE_DIR`, `SST_POSE_CONTROLS` | H | native pose capture to a file (`sst_pose_probe.c`) | debug, absolute directory | disk writes per frame; read-only |
| `SST_TEST_PEER_DEPTH_LOG`, `SST_TEST_PEER_DEPTH_CONTROL` | H T | per-draw CSV of peer depth state, depth override | debug | fps, wrong peer depth |
| `SST_TRACE=1` | L | `[sst-*]` trace lines about once a second per subsystem | none | log growth only |
| `SST_PERF=1` | L | `[sst-perf]` bridge timing every 2 s | none | none measurable |
| `SST_PROP_TRACE`, `SST_THROW_TRACE` | L | carried-object and throw-gesture traces | none | log growth |
| `SST_NO_PLAYER_READ` | T | disables every read of the player: no co-op pose, tools or sync | none | co-op silently inert |
| `SST_PREVIEW_FILE` | T | one screenshot when the file appears | none | none |
| `SST_SOURCE74_HIDE_SWITCH`, `SST_VIS71_METHODS`, `SST_VIS71_SEGMENT`, `SST_VIS72_MODEL_METHODS`, `SST_VIS73_QUEUE_MODELS`, `SST_VIS73_QUEUE_LOG`, `SST_VIS73_QUEUE_SWITCH` | T | first-person/source-model research hooks and logs | debug, except the hide switch file | can hide the local model; logs |
| `SST_TEST_MODEL_BIRTH_LOG`, `SST_TEST_MODEL_RECOVERY`, `SST_TEST_SOURCE_GPU_DRAIN`, `SST_TEST_SOURCE_GPU_DEFER`, `SST_TEST_SOURCE_HARD_STOP`, `SST_TEST_DELAY_SOURCE_REQUEST`, `SST_TEST_DELAY_SOURCE_EXECUTE`, `SST_TEST_RECOVERY_OLD_RECORD`, `SST_TEST_AVATAR_REQUEST`, `SST_TEST_RIGID_DROP_FILE` | T | renderer and avatar fault injection for isolated verification | debug, except `SST_TEST_MODEL_RECOVERY` with `SST_TEST_SOURCE_GPU_DRAIN`, which turn on the first-person model recovery path alone | visual faults only |

Not debug switches (session plumbing or feature switches, listed so nothing is unexplained):
`SST_AUTOCONNECT`, `SST_AUTOHOST`, `SST_HOST_BIND`, `SST_SESSION_SERVER`, `SST_SESSION_ROOM`,
`SST_SESSION_ROLE`, `SST_SESSION_LEASE_FILE`, `SST_CONNECT_TIMEOUT_MS`,
`SST_HANDSHAKE_TIMEOUT_MS`, `SST_BUILD_JOBS`, `SST_NETDIAG_LOG` (path, or `off`),
`SST_NO_NOTICES`, `SST_HIDE_PEERS_IN_EVENTS`, `SST_FIRST_PERSON_AVATARS`, `SST_SAVE_BIND`,
`SST_QUEST_HOLD`, `SST_SHARE_GATE`, `SST_PROP_REVOKE_PUTDOWN`, `SST_ENEMY_ANIM`, `SST_ENEMY_RATE`,
`SST_ENEMY_ANIM_POLICY`, `SST_ENEMY_ANIM_DRYRUN` (logs frame writes instead of making them).
`SST_QUEST_HOLD`, `SST_SHARE_GATE` and the enemy animation switches change what a team shares, so
every player should use the same values; each prints a boot line.
`SST_SHARE_GATE=1` (engine 0138, off by default, any other value is off) shares the Gate of Time
group: story 340 (gate raised), 132 (second Imprisoned beaten) and 341 (gate opened). A receiver
writes them only together: nothing before 340 is known, and 340/341 only once 132 is set in its
own save, never 340 alone. Recipe in
`docs/world-sync.md` "Gate of Time: what is known".

## Base engine (`LARECOMP_*`)

The engine carries about 200 `LARECOMP_*` variables from its Link's Awakening origin. All are
environment only and unsupported in play. Those that matter for a co-op session:

| Switches | Class | Risk |
| --- | --- | --- |
| `LARECOMP_INPUT`, `LARECOMP_INPUT_FILE`, `LARECOMP_HOST_INPUT`, `LARECOMP_NO_USER_INPUT`, `LARECOMP_BIND_TEST` | T | scripted input; the controller is ignored and the start screen is skipped |
| `LARECOMP_GAME_LIB` | T | loads another game library |
| `LARECOMP_VK_VALIDATION`, `LARECOMP_VK_TRACE`, `LARECOMP_VK_PROF`, `LARECOMP_FNPROF`, `LARECOMP_TRACE_SVC`, `LARECOMP_PROF_SVC`, `LARECOMP_SYNC_ALL`, `LARECOMP_SLOW_FRAME_MS`, `LARECOMP_SCREENSHOT_EVERY`, `LARECOMP_UNBUFFERED_LOG`, `LARECOMP_TEST_COUNTER_DELAY_MS` | H | lower frame rate |
| `LARECOMP_TICK_SCALE` | H T | changes the game clock; a session desyncs in time |
| `LARECOMP_WINDOW_SHOT`, `LARECOMP_EXIT_AFTER_SHOT`, `LARECOMP_HIDDEN`, `LARECOMP_NO_AUDIO` | T | hidden window, exit after a screenshot, no sound |
| `LARECOMP_LOG_*`, `LARECOMP_AUDIO_*`, `LARECOMP_DUMP_*`, `LARECOMP_WATCH_*` | L | logs and dumps |

Link's Awakening save hooks: `LARECOMP_GIVE_ITEM`, `LARECOMP_POKE`, the queued warps
(`LARECOMP_WARP_AT`, `LARECOMP_WARP_ON_LOAD` queue for every game, but only that game applies
them) and the chamber/dig hooks act only for that game (`g_is_las`). The save-editor and cheat hooks did not:
`cheat_hearts`, `cheat_ammo`, `cheat_rupees` in the settings file (or `LARECOMP_CHEATS`) wrote
Link's Awakening save offsets into Skyward Sword memory every frame, with no check of what is
stored there. `LARECOMP_SAVE_MAX_AT`, `LARECOMP_POKE_SAVE` and `LARECOMP_SET_FLAGS` did the same
whenever the bytes there happened to pass that game's save signature. The cheat keys were the one
harmful switch found that a settings file alone could reach. Engine patch 0125 makes
`save_editor_frame` and `cheats_frame` return unless the loaded game is Link's Awakening. The Cheats, Warp, Save Editor and Randomizer
tabs are not in this build's menu.

Not traced to the end, env only unless noted: `LARECOMP_SET8`, `LARECOMP_ADDF`,
`LARECOMP_MEMDUMP`, `LARECOMP_DUMP_MEM` and the other Link's Awakening test hooks in
`runtime/hle/warp.c` and `escape.c`. `rando_seed` in the settings file (or
`LARECOMP_RANDO_SEED`) made `rando_boot` apply a Link's Awakening seed's data patches to any
loaded game when a `rando/<seed>` folder existed in the data folder. Engine patch 0127 loads a seed
only for Link's Awakening; for Skyward Sword it logs one `[rando] rando_seed "<seed>" ignored`
line at boot and plays vanilla.

## Offline story diff (`scripts/story-diff.py`)

`python3 scripts/story-diff.py BEFORE.sav AFTER.sav [--slot N | --slot-a N --slot-b M] [--defs LOG]`
compares the story-flag words of two `wiiking2.sav` files and prints each differing bit as
`word W bit B  old -> new`. It opens both files read-only and has no output file; use copies anyway.
Slots 0-2 are the files, 3 is the autosave. A bad checksum or an empty slot is a warning, not a stop.

- A save holds no story IDs; the id table is in the game. `--defs LOG` takes a log that holds
  `storydump defs` output and adds `story id N` to each line, plus `set:` / `cleared:` ID lists.
  Bits inside a wider field are marked `not boolean`. Without `--defs`, word and bit are still exact.
- It sees saved flags only: save after the event. `storydump` reads the live flags instead.
- Exit status: 0 no difference, 1 differences, 2 unusable input.
- Tests: `python3 -m unittest scripts.tests.test_story_diff` (synthetic images, no game data).

## Test harness

`launch-client.ps1` always sets `LARECOMP_DEBUG_DATA=1`, `SST_DEV_REQUEST_FILE`, `SST_TRACE`,
`SST_THROW_TRACE`, `SST_PERF` and `SST_PROP_TRACE`, so `storyflag`, `warp`, `moon`, `noclip` and
the probes keep working there, and every harness log now starts with the `[sst-debug]` line. No
existing log line changed.

The Python test runners read their own variables (`SST_TEST_HOST_COMMAND`,
`SST_TEST_CLIENT_COMMANDS`, `SST_UDP_*`, `SST_TEST_RELAY`, `SST_TEST_GAME`). The game never reads
them.

## Residual exposure

- Any player can use Teleport anywhere or Noclip to reach a story trigger early, and a player who
  sets `LARECOMP_DEBUG_DATA` can change story state with dev commands; their client then shares it.
  Teammates cannot tell: protocol 47 carries no debug marker, and adding one needs a protocol bump.
  Only the debug switch shows a warning (log, netdiag file, Developer tab).
- `SST_MESH_CENSUS`, `SST_TRACE`, `SST_PERF` and the trace switches are not behind the debug
  switch; they are read-only and are named by the warning.
