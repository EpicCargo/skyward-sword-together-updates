# Release readiness

Status on 2026-12-15 (engine patches 0001-0137, protocol 47). Plain summary for the owner; the
detail is in [COOP-REMAINING.md](COOP-REMAINING.md), [CHANGES-2026-12-12.md](CHANGES-2026-12-12.md)
and the live receipts [windows-live-20261211.json](validation/windows-live-20261211.json) and
[windows-live-20261212.json](validation/windows-live-20261212.json).

**Bottom line:** nobody has played the mod start to finish, and no two-PC internet session has been
run with a current build. Everything "live" below is two full game clients on one Windows PC.

## 1. What works and how it was verified

**Live, one PC, two clients** (`run-windows-pair.py` / `live-queue.py`). Newest live build:
`317605a` (engine 0001-0137, 2026-12-15): the `udp-blocked` rerun passed, `story_trial_348`
(348 alone) was recorded, and the `story_trial_layers` check was stopped by the memory guard after
layers 0-2. Items 19-25 wait for Windows memory
([windows-live-20261212.json](validation/windows-live-20261212.json), `build_317605a`).
Before it, `b7aa4e2` (engine 0001-0134, 2026-12-14) passed checks 1-17 except `udp-blocked`, which
lost 1 of 36 burst screenshots (a harness flake; its game checks passed and the guest logged the
TCP fallback); the run then stopped for low Windows memory (`build_b7aa4e2`).
Checks 14-15 (`story_trial`, the Gate of Time flag sweep up to 347, and `event_trace`) are research
recordings; 16-17 (`defaults`, `enemy_defaults`) check the new defaults. The last build with every check passed is `811c9c6` (engine 0001-0127, 13 checks).
**Engines 0135-0137 have only the `317605a` coverage above.**

| Check | Result | Builds |
| --- | --- | --- |
| Link-lost / reconnect notice on screen | pass | bd32904, 4bc078f, c39f739, 3b62c2d, 811c9c6, b7aa4e2 |
| Carrying a small pot | pass | same |
| Death while carrying releases the pot (under ~0.8 s) | pass | same |
| Warping while carrying sends DROP first | pass | same |
| Blocked UDP announced; movement falls back to TCP | pass (b7aa4e2: game checks pass, one burst screenshot missing; 317605a rerun: pass) | same, 317605a |
| Copied vertices: 3951 to 1069 MiB per client at the same ~59 fps | pass | same |
| Shared story IDs reach the teammate within ~5 s; per-player and reward IDs never do | pass | bd32904, 4bc078f, c39f739, 3b62c2d, 811c9c6, b7aa4e2 |
| Sky Keep gate (22) waits for the Stone of Trials | pass | same |
| Save binding (guest save identified and bound), quest hold (476 held until 477), teleport refused while carrying | pass | 3b62c2d, 811c9c6, b7aa4e2 |
| Default settings (`defaults`, `enemy_defaults`) | pass | b7aa4e2 |

Story checks set each step with a test command; nobody played the trial or dungeon. Sky Keep room
flags: six of seven reached the teammate (696 did not). The Gate of Time trial and the event-word
trace are research findings, not passes. Run `edd559d` stopped early on the memory guard.
Earlier one-PC live evidence (relay blackouts, rejoin, enemy motion owner, big barrel carry,
throw/break) is listed per row in COOP-REMAINING.md.

**CPU tests (no game):** sanitized unit tests, seeded fuzzers of every network parser and state
file, session and four-player chaos soaks, relay blackout and restart tests, save backup safety,
first-run launcher errors, reproducible packaging and the package guard.

**CI:** Windows runtime build and the new Linux runtime build (`linux-runtime` job, first green run
49166043679), plus source and co-op checks in `source-checks.yml`.

## 2. What only the owner can test

Play these in order with the single checklist [owner-session.md](docs/owner-session.md); the
table below says where each step comes from.

| Test | How |
| --- | --- |
| Two PCs over the internet | [First internet session checklist](docs/hosting.md#first-internet-session-checklist), with the room-code Plan B ready |
| 3 or 4 players | Same checklist with more guests; watch movement, props, enemies and reconnect |
| Big pots and barrels | [Big pot and barrel live checklist](docs/object-sync-next.md#big-pot-and-barrel-live-checklist) (10 steps) |
| Gate of Time after the Harp | Recipe in [Gate of Time: what is known](docs/world-sync.md#gate-of-time-what-is-known); needs a copy of an after-Harp save and the debug switch. The gate flags are known (340 raised, 341 opened); this check (live queue item 25) decides whether sharing them is safe |
| Cutscene vs dialogue | [Event words](docs/streamed-skeletons.md#event-words-cutscene-or-dialogue-trace-2026-12-13): with `SST_TRACE=1`, trace talking to an ordinary NPC, a story NPC, and one scene outside the opening |
| Real Windows antivirus lock and missing VC++ runtime | Reproduce on a real PC and confirm the one-sentence messages in [If the first start fails](docs/playing.md#if-the-first-start-fails) |

Also open for a live look: the [streamed skeleton checklist](docs/streamed-skeletons.md#live-checklist)
(cutscenes with a teammate, swim, climb, Loftwing), and pause, bomb or void-out while carrying.

## 3. Owner decisions

### Decided by the owner (2026-12-13)

- **Copied vertices on every PC**, whatever its RAM (engine 0129). One live A/B saved about 2.9 GB
  per client at the same frame rate; on `bd2f341` it measured 2882 MiB.
  `LARECOMP_VK_DIRECT_VERTICES=1` still imports the heap. Linux on a real GPU is not measured.
- **Enemy animation sync (ENEMY_ANIM) on by default** for every player, policy `frames` (all
  clips); rate mirroring stays off (engine 0129). Old settings files with the old default 0 are
  switched on once. Still worth a live look: a two-PC run, sound stutter, only the Bokoblin is
  covered. See [Before ENEMY_ANIM can be on by default](docs/enemy-animation-sync.md#before-enemy_anim-can-be-on-by-default).
- **Teammates stay visible during your cutscenes.** The **Hide teammates during my cutscenes**
  option stays opt-in and off. It also hides them during dialogue and, from recorded values, for
  ~3 s after a warp; no cutscene-only signal exists yet.
- **Sky Keep opens for everyone after one trial.** One player finishing Hylia's trial gives
  everyone the Stone of Trials, so Sky Keep opens for the team.
- **Developer travel tools are available to everyone.** Moon jump, Noclip and Teleport anywhere are
  in ESC > Developer with no switch; `SST_DEV_TOOLS` is ignored and the tools raise no warning.
  Using them can move story progress for the team. See [debug switches](docs/debug-switches.md).

### Still open

These stay at their current default until you decide.

- **Update feed signing.** Not signed; the update path is HTTPS-only and pinned to GitHub hosts.
- **Save binding default.** Off. Without it, team progress is written into any save file loaded
  while connected (after that file's backup). Passed live on `3b62c2d` and `811c9c6`.
- **Old releases with a home path.** The package guard now refuses home paths (including WSL drive
  mounts and UTF-16 text). What to do about releases published before that is your call.

Quest hold stays off; only `SST_QUEST_HOLD=476` (Beedle's cage) is recommended for a trial.

## 4. How to cut a release

Follow the [release sequence](docs/windows-testing.md#release-sequence-publisher) (that file is
otherwise history; this section is current): freeze the source, package the CI artifact,
run `live-queue.py` on the same exe, write the verification folder, dry-run `launcher/release.py`,
then publish with `--publish` after review.

### Release dry run 2026-12-15 (c9efa4b)

Dry run only: nothing was pushed, uploaded or published, and no game, Windows program or live test ran.
Inputs were the CI `windows-runtime` and `linux-runtime` artifacts from run 49501674435.

**c9efa4b cannot be released.** The package guard blocks its own source archive (blocker 1).

| Step | Result |
|---|---|
| 1 Freeze | `verify-source.py`: 909 files match; inventory sha256 `030957b7…a5` |
| 2 CI artifact | Receipt passed, same inventory, engine tree `bd9e3c1`. `skyrecomp.exe` 16,575,488 B, `b8bdcbde…bff867` |
| 3 Package | **Refused.** The guard read `client/tests/path_test.c` (a C hex escape after `C:\\Users\\`, a Cyrillic name) as user "xd0" inside `co-op-source.zip`. It was the only blocking finding |
| 4 Live queue | Not run (not allowed here). No `live-queue-results` summary newer than the commit was found. `live-queue.py` is a lab tool outside this tree |
| 5 Linux runtime | CI `skyrecomp` 12,507,296 B, `b60da19a…cc60`. `client/build/sst-session-host` is in no CI artifact; it was built locally (6 s) |
| 6 Verification | With the real inputs: refused, no live summary. With a synthetic summary: refused by the same guard finding |
| 7 `release.py` | Run without `--publish` on the synthetic folder. It fetched the public feed (latest `2026.11.02-phase71`). `build_bundle.py` first refused on missing inputs: embedded Python, `ca-bundle.pem` and `build/SST-Update-and-Play.exe`. After those were staged, it refused on the same guard finding |

**Exercise with the guard fix applied (synthetic; not releasable).** The fixed guard was preloaded for steps 3 and 6, with a synthetic live summary. The embedded `package_guard.py` and the source inventory no longer match.
- Step 3: the package was 119,482,379 B, `e116489b…e439`.
- Step 6: wrote the folder.
- Step 7: wrote 10 assets. The launcher ZIP hashes depend on the system CA bundle and a locally cross-built bootstrap exe. These were the Windows launcher (132,460,005 B, `e68352b3…`), the Linux launcher (6,528,157 B), a phase71 patch (11,162,382 B) and the Linux runtime (6,355,882 B), plus the feed and manifests.
- `publish.py` without `--publish`: 6 assets. The runtimes, patch and manifests are byte-identical to `release.py`'s; only the feed differs, with no launcher entry.
- Guard over the folder: 0 blocking findings and 8 warnings (known upstream FFmpeg builder path). No private paths in the feed or manifests.

**Blockers, in order:**
1. The guard false positive is fixed on this branch, with tests. Until the re-freeze, `verify-source.py` on this branch fails with a checksum mismatch, as expected. A release still needs a re-freeze (`SOURCE-SHA256.json`), then a new CI run, then steps 3 to 7 again.
   Review follow-up: the guard now decodes a hex-escaped name (a bytes repr of a Cyrillic home folder, or `\x51uinn`) and blocks it; only a lone escaped character, as in `path_test.c`, passes. `build_bundle.py` stages inside an existing `--out` that is a mount point, so the final rename never crosses filesystems. `build-windows.py` creates `build/windows-network` on a fresh checkout.
2. Live-queue receipts for the new exe (step 4).
3. Fixed: the CI `linux-runtime` artifact now ships `sst-session-host` and `sst-network-check` (with hashes in its receipt and `ARTIFACT-SHA256.json`); step 5 copies them from there.
4. Fixed: `python3 scripts/fetch-publish-deps.py` fetches the `--publish` prerequisites into `.deps/sst-launcher/` from official URLs, checked against the SHA256 pins in `scripts/publish-deps.json`: GitHub CLI 2.103.3, the Python 3.14.10 embeddable ZIP (the runtime the last published launcher ZIP shipped) and curl.se `cacert-2026-12-03.pem`. `build_bundle.py` refuses a CA bundle or embedded Python that differs from its pin, and `release.py --publish` refuses an unpinned default `gh`. Also fixed: `SST-Update-and-Play.exe` is now built in the CI `windows-runtime` job (twice, byte-identical, in its receipt and `ARTIFACT-SHA256.json`); step 5 copies it to `build/` and `release.py` checks it against the verification.
5. Feed signing is still an open owner decision.

Fixed: `build_bundle.py` now writes to a hidden folder beside `--out` and moves the assets in only on success. A failure leaves `--out` unchanged, and a name already taken in `--out` is refused.

### Release dry run 2 (2f714dc)

Dry run only, with the same limits as above. Inputs: CI run 49528247227 (`windows-runtime-` and `linux-runtime-2f714dc7…`). **Not releasable:** step 6 and later used a synthetic live summary.

| Step | Result |
|---|---|
| 1 Freeze | `verify-source.py`: 912 files; inventory `3f96469f…1b` = the Windows receipt; engine tree `bd9e3c1` |
| 2 CI artifact | All hashes match. `skyrecomp.exe` 16,575,488 B `86c0a424…5089`; `SST-Update-and-Play.exe` 69,632 B `e31f573f…d121` |
| 3 Package | **Passed** (blocker 1 gone): 119,500,427 B `b4c1573d…63ed`, 0 blocking, 4 FFmpeg warnings. Needed the support cache, native llvm-mingw and a restored `engine/` (taken from the shared `.deps`, so the fetch scripts were not exercised); missing ones gave raw tracebacks |
| 4 Live queue | Not run; no summary for exe `86c0a424…` exists |
| 5 Linux | From the artifact only (blocker 3 gone): `skyrecomp` `b60da19a…cc60`, `sst-session-host` `bfe1a01c…`, `sst-network-check` `ee8ac50e…` |
| 6 Verification | Real inputs: refused (no live summary). Synthetic summary: written |
| 7 `release.py` | `fetch-publish-deps.py` fetched gh, Python and CA bundle (4.5 s; rerun fetches nothing). No manual staging (blocker 4 gone). 11 files including `SHA256SUMS.txt`; the launcher ZIP's exe is the CI one. Windows launcher 132,445,638 B `91f74c33…`, Linux launcher 7,298,586 B `f6749c5c…`, runtime Windows = package, Linux 7,115,172 B `2852cd7e…`, phase71 patch 11,180,430 B `d44af7ce…`, feed `2ef2f2d6…` (unsigned) |
| `publish.py` | 6 assets; runtimes, patch and manifests byte-identical to `release.py`'s, only the feed differs |

Guard over the release folder: 0 blocking, 8 warnings (FFmpeg). No private paths in the feed, manifests or sums. The pinned-`gh` refusal is only checked with `--publish`, so it was not exercised.

Fixed: `--package-only --runtime-dir` copied `gamelib-src` from whatever `engine/` was present; it now refuses an `engine/` that is not the receipt's `engine_tree` or has edited copied files (test in `test_make_verification.py`). This changes inventoried files, so it needs a re-freeze and a new CI run.

**Remaining before a real release:** re-freeze and rerun CI with this fix (or release 2f714dc as is), live-queue receipts for that exe (step 4), and the feed signing decision.

### Live queue on d236cac (2026-12-15)

All 28 items ran on the CI exe for d236cac (engine 0001-0141), Windows free memory 13-14 GiB, receipts in `validation/windows-live-20261212.json` (`build_d236cac`). The pass/fail items 1-13, 16, 17, 19, 20, 22 and 24 passed. Item 23 failed because of the harness, not the game: the process-alive check missed a running guest. The research items gave findings, not verdicts: the Gate of Time check (25) and the harp switch (28) were both blocked by the Sealed Temple arrival dialogue, and the void-out (20) never fell because a wall stopped the out-of-bounds place. Engine 0142 (scene-switch trace) and 0143 (place re-assert) plus harness changes address these; reruns on 6f89342 are next. This is a receipt for a test build, not for a release exe.

On 2026-12-16 ten items ran on the CI exe for 4d9ab67 (engine 0001-0148), receipts in `validation/windows-live-20261212.json` (`build_4d9ab67`). The story holds passed live: 36 waits for the guest's own 39, 342/345 for its own 341, and 200/368 for their local prerequisites (items 32-34). The carry pause menu (30) passed. The throw-and-quit item (31) failed because of the harness: the host did park the pot, but the check window opened after the park was logged. With the window starting earlier, the rerun passed. Research items gave findings: warp 256 into D003_2 sets 693 and 696 (27); the guest did not apply scene 1301 (28, Gate of Time sharing is the owner's decision); the gate sweep (25) and the void-out place (20, clamped by the hall walls) could not reach their target and give no verdict. The zone carry (29) passed on a rerun with dev-warp legs: the guest loaded two areas while carrying.

## 5. Known limits

- All live testing is two clients on one PC; the connection has no encryption or accounts.
- Bosses, minibosses and Silent Realm runs are per player. Resettable puzzles are not shared.
- Gate of Time: the flags are known (340 raised, 341 opened, 796 starts the second Imprisoned,
  132 marks it beaten), but none is shared yet. Sharing is undecided until the live check (queue
  item 25). For now each player plays the Ballad at the gate in their own game; see
  [co-op playthrough](docs/co-op-playthrough.md) segment 7.
- Story flags 292, 293, 294 and 581 stay unshared. The event flows show what sets them (292: soup
  recipient; 294: Kina, first carry; 581: Mallara, a cooldown that sleep resets), and that static
  evidence says keep them local. 296 and 399 stay per player.
- Windows Smart App Control can block unsigned builds. Fresh Windows builds need the rebuilt
  support cache ([support cache](docs/windows-support-cache.md)).
- Linux/WSL renders the opening and Knight Academy; Metal bindless forms are unsupported.
