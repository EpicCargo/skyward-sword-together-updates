# Owner session checklist

One ordered list for your own play sessions (2026-12-14, engine 0001-0135, protocol 47). Every
step is something the one-PC harness cannot do. Work top to bottom; stop a part when a step fails
and report it. Source docs are linked per part for the detail.

**Before every session**

- Every PC runs the same build (protocol 47) at 60 FPS. A mixed build shows
  `Update the mod: protocol mismatch`.
- Use copies of saves from the same campaign point. The launcher backs saves up, but keep your own
  copy too. Never test on your only save.
- Set `SST_TRACE=1` before opening the launcher on every PC: **Close launcher** first, then
  follow [Starting with a switch](playing.md#starting-with-a-switch). All log lines below are in
  `skyrecomp.log` in the Save and settings folder (it restarts on each launch: click
  **Save diagnostics** before relaunching). Search with
  `grep -a "<text>" skyrecomp.log` (or Find in a text editor).
- When something fails: note the step number, who did what, what each screen showed, then
  **Save diagnostics** on every PC plus a screenshot of ESC -> Multiplayer.

## First internet session

Host on PC A behind a home router, friend joins from PC B over the internet. No Node, no source
and no `SST_TRACE` needed. Detail and every message: [hosting](hosting.md#first-internet-session-checklist).

**The day before (host, alone)**

1. Both players install the same SST build with **Update & Play** and set 60 FPS.
2. Try Plan B alone: click **Host & Play** in the launcher. Expect a six-character room code
   (such as `K7QM3X`). `The SST room server could not be reached...` means Plan B is not
   available today: install Tailscale on both PCs instead and join the host's `100.x.y.z`.
   Close the game afterwards.
3. Router status page: note the **WAN / Internet IPv4**. Open a "what is my IP" site: note its
   IPv4. Same address: go on. `100.64-127.x`, `10.x`, `172.16-31.x`, `192.168.x`, different or
   none: skip to Plan B, forwarding cannot work.
4. On the router, forward **TCP 7623** and **UDP 7623** to PC A's home address (`192.168.x.x`,
   shown by `ipconfig`). Add a DHCP reservation so that address stays.

**During the call**

5. Host: start the game, **ESC -> Multiplayer**, enter a Name (leave Room and Team blank), press
   **Host game**. Expect `Hosting on port 7623...`; the line under it says internet friends use your
   public IP (router WAN address) with TCP and UDP 7623 forwarded, which is step 6. Windows asks
   about `skyrecomp.exe`: click **Allow** (Alt+Tab if the prompt hides behind the game).
6. Host sends the friend exactly: `PUBLIC-IP:7623` (the "what is my IP" address, never
   `192.168.x`), plus the Room and Team if not blank. For Plan B send only the room code.
7. Friend: launcher, **Connect by address**, enter `PUBLIC-IP:7623`, click **Test connection**.
   - `Connection OK` with `UDP PASS`: best. `UDP unavailable`: still fine, movement over TCP.
   - `timed out`: router forward or Windows Firewall on PC A (steps 4-5). Wrong IP is common too.
   - `Connection refused`: the host is not hosting, or the port is wrong.
   - Still failing after one fix: Plan B. Host closes the game, clicks **Host & Play**, sends the
     code; friend types it into **Room code from a friend** and clicks **Join & Play**.
8. Friend: start the game, **ESC -> Multiplayer**, same address in **Host address**, **Join game**.
   Expect `NAME joined the session.` on both screens, then do A4-A6 below.

**What to send back after the session (both players)**

- The **Save diagnostics** ZIP (launcher, **Report a problem**), saved before relaunching the game.
  Safe to share: home folders become `~`, room codes and session keys are removed, IP addresses keep
  only their last number, no saves or game files. This is the only file to send.
- Screenshots of **ESC -> Multiplayer** (status line and hint) and **ESC -> Developer** (connection
  section). Crop or blur the **Host address** field: it shows the host's public IP.
- The **Test connection** details text, with the IP replaced by `PUBLIC-IP`.
- Do not send raw `skyrecomp.log`, `game-launch.log` or launcher logs from the Save and settings
  folder: they are not redacted and can hold your Windows user name in file paths. Do not send
  `relay.js --selftest` output unredacted either: it lists this PC's addresses and adapter names.
- A short note: step number that failed, Plan A or B used, and what each screen said.

## A. Two PCs over the internet

Detail: [First internet session](#first-internet-session) above, and the
[hosting checklist](hosting.md#first-internet-session-checklist).
Plan B agreed in advance: **Host & Play** in the launcher and share the room code.

| # | Do | Look for | Log |
| --- | --- | --- | --- |
| A1 | Host compares router WAN IPv4 with a "what is my IP" site (table in hosting.md step 2). | Same address: forwarding can work. `100.64-127.x`, `10.x`, `192.168.x` or none: go to Plan B. | Optional: `node server/relay.js --selftest ...` prints `RESULT: PASS` |
| A2 | Host forwards TCP 7623 (and UDP 7623), presses **Host game**, clicks **Allow** in the Windows Firewall prompt (Alt+Tab if hidden). | Multiplayer tab says hosting. | - |
| A3 | Guest: **Connect by address** `PUBLIC-IP:7623` + Room + Team, **Test connection**. | `PASS` and `UDP PASS` (or `PASS` with `UDP unavailable`). `timed out`: forward or firewall. | - |
| A4 | Guest joins. Both walk around Skyloft together for 5 minutes. | `NAME joined the session.` notice; teammate drawn with a name tag, moving smoothly; Multiplayer tab counts 1 other player. | `[sst] Movement transport: UDP` (or `[sst] UDP blocked: no reply to 6 probes; movement uses TCP`, which still plays) |
| A5 | Guest pulls the network cable (or disables Wi-Fi) for 30 s, then restores it. | `Co-op link lost: ... Reconnecting...`, then `Co-op link restored.`; the teammate returns without restarting. | Host: guest leaves the list within 30 s; guest reconnects on its own (**Reconnect automatically**). |
| A6 | Both fight ordinary enemies in Faron Woods together. | Enemies move and animate the same on both screens (enemy animation sync is on by default); listen for sound stutter. | `[sst-motion] owner=` lines |
| A7 | If A1-A5 fail, repeat A3-A5 through Plan B. | Status `Movement: TCP` is expected there. | - |

## B. Three and four players

Same as A4-A6, with every guest joined. Then:

| # | Do | Look for | Log |
| --- | --- | --- | --- |
| B1 | All players in one area, then split across two areas and come back. | Every teammate drawn once, with the right name; nobody frozen or sliding for more than 1 s. | - |
| B2 | One guest quits the game; later rejoins. | `NAME left the session.` on the others, then `NAME joined the session.`; the body appears in its current place. | - |
| B3 | With four players in, a fifth tries to join (if you have one). | `Session full (4 players)` on the fifth. | - |
| B4 | Two players fight the same enemies; one leaves the area. | Enemies keep moving for the other (ownership passes on). | `[sst-motion] owner=` changes |

## C. Props and big objects

Detail: [Big pot and barrel live checklist](object-sync-next.md#big-pot-and-barrel-live-checklist)
(10 steps). Places: Academy hall layer 2 barrel (warp 3402), Academy room 6 big pots (warp 3516).

| # | Do | Look for | Log (carrier) |
| --- | --- | --- | --- |
| C1 | A lifts a big pot, walks, puts it down; B lifts it next. | B sees arms up and the pot in A's hands within ~0.2 s; it lands at the same spot. | `[sst-prop] send id=` |
| C2 | A throws the big pot (R3 with stick down). | Same flight and landing on B; a shattered pot is gone on both. | `[sst-prop] throw id=`, `[sst-prop] break sent id=` |
| C3 | Same with the barrel, including a roll (stick up + R3). | Smooth on B for ~3.5 s. | `[sst-prop] throw id=` |
| C4 | A and B press A on the same big pot together; twice, roles swapped. | Exactly one holds it; one pot on each screen. | Loser: `[sst-prop] revoke id=` |
| C5 | A carries through a loading zone, a warp, a save statue and a sky transition. | On B it goes back to its spot at once. | `[sst-prop] drop id=` |
| C6 | A carries and opens the pause menu for 3 s; then a bomb or knockback hits A while carrying. | B sees the pot parked on the floor, back in A's hands after the menu; released on the hit. | `[sst-prop] drop id=` |
| C7 | A carries, then quits mid-carry; again mid-throw. | B sees it on the floor within ~1.5 s; mid-throw at its starting spot. | - |
| C8 | Lift a hall chore barrel on layer 0/1. | B sees A's arms up but the barrel stays put on B: expected (local). | - |

## D. Cutscenes, death and void-out

Detail: [streamed skeleton live checklist](streamed-skeletons.md#live-checklist) and
[event words](streamed-skeletons.md#event-words-cutscene-or-dialogue-trace-2026-12-13).

| # | Do | Look for | Log |
| --- | --- | --- | --- |
| D1 | Teammate talks to an ordinary NPC, then a story NPC, with you nearby. | Body drawn and animated where the scene puts it. Teammates stay visible in your own cutscenes (default). Once, try **Hide teammates during my cutscenes** on the viewer. | Talker: `[sst-event] e+0x240:` rows; send them (they decide whether a cutscene-only hide can exist) |
| D2 | Teammate opens a chest or triggers a scene outside the opening. | Same as D1. | `[sst-event] e+0x240:` |
| D3 | Teammate dies (enemies), then Continue. | Death animation plays; body gone within ~1 s of Game Over; reappears at the respawn with no slide. Dying while carrying releases the pot at once. | `[sst-prop] defeat release drops=` |
| D4 | Teammate voids out (falls off a ledge in Skyloft or Faron); once while carrying a pot. | Snaps back to the entrance; a carried pot returns to the floor on your screen. | Voider: `[sst] frame=` line with the new `entrance=` |
| D5 | Teammate swims, climbs a vine or ladder, hangs from a ledge, rides the Loftwing, enters first person, draws and sheathes the sword. | Arms and legs streamed, not idle; no floating hand or sword after ~1 s; rider vanishes cleanly on area change. | `[sst-rig] solve-fail` should stay rare |

## E. Story checks during normal play

Detail: [co-op playthrough](co-op-playthrough.md) and [world-sync](world-sync.md). Story steps
reach teammates within seconds outside menus, dialogue, cutscenes, boss fights and Silent Realms.
Every received step logs `[sst-world] applied kind=0 id=N` on the receiver.

| # | When it comes up | Do | Pass | Log |
| --- | --- | --- | --- | --- |
| E1 | Each dungeon boss (Skyview first) | Enter the boss room together; each wins their own fight before anyone leaves. Once, on a save copy, try the [skipped boss recipe](world-sync.md#carried-quest-items-per-case). | Each player gets their own heart container; a player who skipped the boss still finds the fight. | - |
| E2 | Song of the Hero, flooded Faron | [Tadtones](world-sync.md#carried-quest-items-per-case): host collects one group, joiner a different one; both check the score sheet. Until this passes, one player collects all. | Both groups count for both, or each can still collect the other's. Fail: a group gone for a player whose count did not rise. | Host `sent kind=2 id=N` at a pickup; joiner must not log `applied kind=2 id=N ... wrote=1` for it; no `applied kind=0 id=18` before a full count (the dragon checks 18 only, settled statically) |
| E3 | Gate of Time, after the Harp | On a copy of an after-Harp save, one client with `LARECOMP_DEBUG_DATA`: follow [Gate of Time: what is known](world-sync.md#gate-of-time-what-is-known) steps 1-5. Before the real playthrough step, each player opens and enters the gate in their own game before anyone continues. | Gate open or raisable for every player. Note what 342 (Groose present, layer 7) shows from the room centre. | `game selected story layer N` |
| E4 | Beedle's cage, propeller, water basin, Sacred Water, Life Tree | The five [carried quest item](world-sync.md#carried-quest-items-per-case) live checks: holder collects, quits; joiner continues. Hold off first, then `SST_QUEST_HOLD=476` for the cage (`750,794` for the Life Tree). | Joiner can finish the step (basin: the dragon lends it again, as the flows predict; Sacred Water: the joiner scoops their own). | `applied kind=0 id=476`; `[sst-quest] granted flag=477`; Life Tree: `applied kind=0 id=750`/`794`, no `applied kind=2` for the dig switch |
| E5 | Hylia's trial and Sky Keep | One player finishes the trial. | Everyone gets the Stone of Trials and Sky Keep opens for all (by design). Note any Sky Keep room step that does not arrive (696 did not, once). | `applied kind=0 id=22` |
| E6 | Gate of Time, both players | On save copies, the host plays the Ballad at the gate pedestal first; then the guest tries its own ([gate live check](world-sync.md#gate-of-time-what-is-known), first live-check list, step 4). All other open story items: [Open before a full playthrough](co-op-playthrough.md#open-before-a-full-playthrough). | The Ballad still starts the guest's own raise. | applied scene switch on the guest |
| E7 | Anything stuck | ESC -> Multiplayer -> **Resync and reload area**, then **Sync and catch up** next to a teammate. | World matches the shared progress. | - |
