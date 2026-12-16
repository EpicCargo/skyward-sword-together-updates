# World sync and recovery

Last reviewed 2026-12-12 against protocol 47 (`SST_PROTO` in `client/src/sst_net.h`). Current status lives in [COOP-REMAINING.md](../COOP-REMAINING.md).

The SSHD **v1.0.0** bridge runs on the guest's input thread, roughly 30 times per second. It preserves
the complete guest CPU state around native calls. Other executable versions fail closed. Each player
keeps their own save and game simulation; remote Links replay locally observed locomotion/sword poses. Missing coverage uses a coherent static idle frame when available, rather than the viewer's animation; a completely cold or incompatible cache can hide parts/avatars until verified geometry is observed.
This is an initial shared-world implementation, not verified support for a complete four-player
playthrough.

Owner decisions (2026-12-13), settled, not open:

- Sky Keep opens for everyone after one player finishes Hylia's trial, by design (gate 22 below).
- Teammates stay visible during your cutscenes by default; hiding them
  (`SST_HIDE_PEERS_IN_EVENTS=1` or the Multiplayer tab option) stays opt-in and off.
- Moon jump, Noclip and Teleport anywhere (ESC -> Developer) are available to every player; story
  steps reached with them are shared like played ones.

Revision coop56 also treats blank Room and `public` as the same built-in-host default.
Custom room names remain exact. **ESC -> Developer** exposes bounded connection, source
pose, rendered-mode, cache and wrist diagnostics, with snapshot freeze/capture and clipboard
copy. These diagnostics do not mutate guest state or upload a report. The same tab has Moon jump,
Noclip and Teleport anywhere for every player (owner decision 2026-12-13, see
[debug-switches.md](debug-switches.md)); those do move the local player, and story steps reached
with them are shared like played ones. The idle fallback does
not implement missing actions, independent outfits/equipment or movable-object replication.

**Update (2026-12):** small pots now replicate pickup, carry, throw, put-down and break through PROP_EVENT 0x36 (see [protocol](protocol.md) and COOP-REMAINING item 4). Normal barrels and big pots use the same path; remote carry of a normal barrel was seen live once (Academy hall, layer 2), and big pots are not verified live. Quest barrels stay excluded. The paragraph below is history and describes the earlier state.

Movable props such as vases currently remain separate in each player's simulation.
A remote player picking up a vase or putting it elsewhere does not replicate the held
object or its new world position. This was reported during the first two-PC internet
session on 2026-10-29, which used an old build long before protocol 47. No two-PC internet
session has been run with current builds yet (COOP-REMAINING item 1). Shared permanent switches/reward receipts do not implement object
pickup, carry attachment, placement, throw or break lifecycle synchronization. Puzzles
that depend on these transient interactions are not covered by the current shared-world
implementation.

## Shared state

| State | Behavior |
| --- | --- |
| Story progress | Reviewed logical boolean IDs marked `shared` in [story-sync-policy.tsv](story-sync-policy.tsv); `reserved-reward` and `local` rows are reviewed but never sent. The actual HD definition must also be one bit. Native setters mark the game's manager dirty. Unknown flags, counters, temporary event states and identified boss flags are excluded. |
| Permanent equipment | Selected sword, traversal, tool, tablet and other equipment ownership bits. Runtime rejects counter definitions. Pouch objects, bottles, consumables, currency, ammo, materials and health rewards require transactions rather than ownership-bit sharing. |
| Scene switches | Permanent scene-table bits that **rise outside boss encounters while connected, or while disconnected after this save file was online** (see Offline scene catch-up). Loaded and saved copies are merged after entering the target scene table. Container receipt switches are excluded and delivered through reward transactions. Sky Keep's table 20 stays per player (see Sky Keep rooms), and so does Tentalus' heart container (scene 2389, see Boss-skip audit). Pre-existing scene tables are not bulk-announced because they can include boss flags. Temporary and zone tables stay local. |
| Supported chests/wardrobes | Rupees and materials (2/3/4/32/33, 161–176) are collector-only: the opener keeps them and teammates only get the opened-chest receipt (`sst_chest_collector_only_resource`). Shared grants: small keys, heart pieces (94), dungeon maps (50) and boss keys. A completed native TBox or permanent scene receipt plus container metadata identifies the reward. Receivers call native counters or dungeon ownership setters, set applicable first-collection ownership and record their own receipt in the same guest-thread operation. Opened chests never grant twice. |
| Beedle Life Medal and heart piece | Exact story receipt/item pairs 814/114 and 813/94. Native inventory delivery preserves personal currency. Incoming purchases wait inside F002r; returning rebuilds sold-out stock. Completed saved/live receipt repair never grants again. |
| Pouch expansion containers | Item 113 increases native capacity once per personal receipt, including with a full pouch. Personal upgrades are preserved; the larger intact saved/live capacity and completed receipts repair missing capacity/ownership. Receipt replay cannot add slots repeatedly; the practical limit is eight total slots. The original Goddess expansion chest (672) recovers from saves. Shop pouch purchases share ordered receipts (since protocol 32). |
| Medals and spare ammo pouches | All seven medals and all nine Seed Satchel/Quiver/spare Bomb Bag tiers insert into unlocked free pouch space with native quantities. Other contents and base ammo remain intact. Full pouches hold delivery; completed receipts prevent refill after use or storage. Native medal effects remain active. Batreaux’s Cursed Medal chest and nine unambiguous Goddess Chest identities recover from saves. Beedle’s Life Medal purchase is also shared with its sold-out receipt. Shop capacity upgrades share ordered receipts; other unreviewed purchases remain personal. |
| Bottle containers and Potion Lady | Native items 153 (empty) and 126 (Revitalizing Potion) insert into the first empty unlocked Adventure Pouch slot, initialize quantity one and record a personal container receipt. Full/locked pouches and restricted inventory modes hold delivery; other slots and filled bottle contents are preserved. Potion Lady’s first bottle pairs its native insertion with personal story receipt 35; an existing live/saved receipt repairs completion without another bottle. |
| Dungeons | Small keys, maps and boss keys arrive through chest transactions after entering their source dungeon. Only the required native counter/ownership field and personal receipt change; raw dungeon flags and key counts are never OR-merged. Boss completion stays personal. |
| Earth Temple key pieces | The five vanilla Eldin digging spots share one native counter increment per personal scene receipt, capped at five. Story completion waits for the full personal key. |
| Freestanding heart pieces | The five vanilla placed heart pieces use native counters, personal health/capacity effects and permanent scene receipts. Saved receipts support recovery without revisiting; active remote pickups are removed to prevent a second collection. |
| Single Gratitude Crystals | All 15 vanilla permanent pickups use native counter 38 and personal scene receipts. Saved collections recover without visiting the source; duplicate representations share one receipt. All thirteen NPC five-crystal rewards (fifteen receipt routes) are covered separately below; Batreaux’s reviewed threshold rewards share separately; his Cursed Medal chest shares through its container receipt. |
| NPC Gratitude Crystal packs | Wryna, Sparrot, Orielle, Bertie, Fledge, Dodoh, Mallara, Kina, Beedle, Owlan and the Item Check quest use personal story receipts and native five-crystal grants. Mallara includes her auxiliary completion flag (her 20 rupees stay with the collector, engine 0005); Bertie includes his introduction flag. Completed receipts repair missing live/saved completion and auxiliary flags without granting inventory again. Peatrice and Peater are two endings of one pack: either recorded ending satisfies incoming copies of the other, preserving the local choice and preventing a second grant. Peatrice also repairs story 635. Owlan repairs story 481 together with completion 482. Beedle completion 477 is shared; discount-used flag 478 stays personal. Cawlin’s letter uses actual reward receipts 553/561, treating both endings as one pack; cleanup flag 558 alone cannot announce a reward. Each recipient first chooses a personal hand-over (552/555); incoming packs translate into that route, and wait if no unique choice exists. Pipit’s six post-reward flags repair together. Letter ownership, hand-over and branch prerequisites stay personal. Parrow’s final pack includes one empty bottle only if the personal loan receipt 382 is absent; a full/locked pouch holds the whole bundle. Existing completion repairs the loan receipt without another grant. Saved receipts recover without visiting; other reviewed NPC completion flags remain local to preserve their unclaimed rewards. |
| Batreaux threshold rewards | Scene receipts 70–75 in table 0 pair with Medium/Big/Giant Wallets, one heart piece and 300/600-rupee bundles. The rupee tiers only mark the receipt on teammates; the rupees stay with the collector (engine 0005). Story 360 pairs human transformation with the Tycoon Wallet. Receipts prevent duplicates; stronger wallets, personal extra-wallet capacity and rupees are preserved. Wallet flags can repair from completed receipts. Wallet receipts wait for the native wallet capacity to commit; the separate Cursed Medal chest now uses a native pouch transaction. |
| Silent Realm completion | All four trials pair personal completion receipts with Scale, Earrings, Clawshots and the Stone of Trials. Saved completions recover ownership and wheel state without refilling ammo. Active trial simulations hold incoming progress until return. Story 210 remains personal. Sky Keep opening (22) waits for Hylia completion (209) and Stone ownership (item 180) on each player; one player finishing Hylia's trial gives every player both, so Sky Keep opens for the team (by design, owner decision 2026-12-13). |
| Traversal gear | Digging Mitts, Mogma Mitts, Water Dragon’s Scale and Fireshield Earrings use checked native ownership and personal container receipts. These passive grants preserve the item-wheel unlock, ammunition and pouch. The saved Fire Sanctuary Mogma Mitts chest also recovers without a visit. |
| Dungeon tools | Bomb Bag, all Bow and Beetle variants, Clawshots, Slingshot/Scattershot, both Nets, Gust Bellows and Whip use native ownership setters with a personal chest receipt and item-wheel unlock. Original saved receipts support recovery across areas. First Bow/Slingshot acquisition and upgrades supply base ammunition; existing ownership preserves spent ammunition and upgrades. Bomb Bag receipts preserve the existing bomb count. Upgrade chains include base ownership; resync repairs missing lower tiers without refilling ammo. Other inventory and equipped selection are preserved. |
| Regular placed enemies | Matching stage/room/layer, profile, placed object ID and parameters. Health decreases are sent as damage; receiving them updates the comparison baseline to prevent echoes. Concurrent hits add. Native menus/dialogue hold up to 512 matching events, bound to their original actor instances and room visit. Re-enabling enemy sharing requests fresh health independently of story sharing. Remote deaths use native actor deletion, mark enemy-defeat state and suppress duplicate drops. |
| Regular enemy movement | One eligible player in each area supplies position, facing and velocity at about 10 Hz. Other players interpolate the updates. The owner is sticky (since protocol 46): it keeps the area while eligible, and passes to another eligible player when it leaves, disconnects, enters an event or disables movement sharing. A newly eligible client listens 1.2 s before claiming; SCENE resets incumbency. Native AI and targeting still run locally; the ENEMY_ANIM 0x35 bridge mirrors animation (`docs/enemy-animation-sync.md`). |
| Saved reward catalogue | 125 reviewed, unambiguous permanent collection receipts (119 containers and six Batreaux scene rewards) recover their fixed vanilla rewards without loading the source area. Ambiguous and unsupported containers still need live metadata. |
| Late join/recovery | Host replays admitted progress and chest rewards; teammates announce fresh progress and current regular-enemy health on request. Enemy events are live and never permanently cached by the host. |

Silent Realm tears, timers, Guardians and switches stay local. The bridge holds incoming world changes and disables recovery while inside S000/S100/S200/S300, then applies queued completion rewards after returning. It does not infer trial completion from merely owning the corresponding tool.

Boss and miniboss actor profiles are never eligible enemy targets. Boss arenas, current-room encounters and stage-wide boss actors
pause all world application and recovery. A miniboss instantiated in another room does not pause
the rest of the dungeon. Regular-enemy synchronization also filters actors to the current room. Boss completion flags are excluded from the story policy;
scene changes observed during these encounters do not enter the shared cache. Each player completes
their own bosses. Recovery also waits for the event manager to leave a cutscene/dialogue and Link to
return to a normal idle/walking action. Native map/inventory execution and drawing controls also pause application and recovery, even when Link reports an idle action. The encounter and event state travel in pose safety bits.

## Offline scene catch-up

While the connection is down, the bridge keeps sampling the merged saved|live scene tables with
the online gates: gameplay readiness, the title-screen file hold, the boss/miniboss and Silent
Realm encounter checks (including the boss latch) and live chest-receipt protection. It uses the
same baseline (`scene_before`/`scene_primed`) as the online pass, so nothing is lost at the
disconnect or reconnect edge. Rises are not learned or sent offline; they accumulate in a bitset
(`SstSceneCatchup`, `client/src/sst_world.c`). Rises during an encounter are absorbed into the
baseline exactly as online, so boss-room bits never queue.

The first online, non-encounter `tables()` pass flushes the queue. Each bit must still be set in
the loaded save (a reload without saving drops it) and pass `sst_world_learn` (policy, receipt
protection, not already known); it is then sent and, for the loaded table, recorded in scene
history, like a live rise. The queue only accumulates after an online pass in the current
save-file epoch. Solo play before the first connection and pre-existing saved tables are never
sent. The title-screen epoch edge and runtime reset clear the queue and the arming. A game
restarted during the outage keeps the queue and its arming through the outage carry file (engine
0131, see "Game restarted during an outage") for at most 24 hours after the link was last up; after
that, later launches are solo play and send nothing (engine 0134). Switches set while the game was closed are not
recovered. Changes made with progress
sharing off are not sampled offline, which matches the online behavior. The queue goes only to the
same session (host, port, room and team): joining another one takes the new-session reset, which
drops it.

## Host and relay restart (CPU check 2026-12-12)

The built-in host keeps its flag and chest cache in memory only. A relay keeps it across a
restart only with `--state-dir`, and a crash can lose up to one write interval. Progress still
converges because every client keeps its own copy. On each reconnect it sends the flags it
queued offline, then WORLD_REQUEST and RESYNC. On the new net generation the bridge announces
every known flag and proven chest. A teammate's RESYNC makes it announce again. The host
OR-merges and forwards only new bits, so the union reaches everyone in any join order.

- Guests or the host player who progressed while the host was gone, and guests with diverging
  progress, end with the same shared bits. A player who missed everything gets them too.
- `local` and `reserved-reward` story IDs are never learned, so they are never announced.
  The host and relay drop raw reserved IDs. A raw `local` ID is not filtered by the host, but
  no receiver admits it.
- A reward claim announced again after a restart is inert: receivers grant only without their
  personal receipt. A relay that already holds the claim does not forward it again.

Tests: `client/tests/restart_resync_test.c` drives the real host frame by frame with a model of
the bridge. `client/tests/relay_restart_resync_test.js` SIGKILLs a relay mid-session, with and
without `--state-dir`. Both also restart games during an outage (below).

### Game restarted during an outage (engine 0131, CPU check 2026-12-13)

A restart loses the bridge's memory; the save and `save_0/sst-scenes-v1.bin` stay. Story and item
bits come back because every set shared bit of the save is learned and announced again. Scene
switches come back only through the scene history, which records loaded-table switches that were
sent or applied. The tests found two real losses before 0131:

- Scene switches set offline (catch-up queue) and saved, then a restart before reconnecting. No
  teammate ever had them, so nobody sent them again. Switches set after the restart were not
  queued either (the new process was not armed).
- A switch that rose in a saved table other than the loaded one is not recorded in history. If
  every teammate who received it still held it (loading, event, or its table not loaded) and every
  game and the host restarted, nobody had it any more.

With the host or relay still up, held flags were never lost: WORLD_REQUEST replays its cache.

Engine 0131 keeps `save_0/sst-outage-v1.bin` (about 2.6 KiB, fixed size, checksummed) while the
link is down: the offline scene queue, its arming, teammates' flags received but not applied, and
the session key. A new process reads it on its first ready gameplay frame, before writing
anything: the scene queue is restored and armed again, and the next online pass flushes it with the
usual "still set in the loaded save" and admission checks. Both halves are
used only if the first session joined is the same host, port, room and team: the carried session
key seeds the bridge's, so another session takes the existing new-session reset (queue and arming
dropped) and the held flags are not handed over. Held flags go through `sst_world_receive` again,
so policy and receipt protection apply. The file is removed on the first online pass. A damaged
file is ignored and replaced.

Engine 0134 (logic in `SstOutageKeeper`, `client/src/sst_scene_history.c`; tests
`client/tests/outage_keeper_test.c`):

- **Expiry.** The file (format version 2; a version 1 file reads as damaged and is replaced) stores
  the wall-clock time the link was last up. Rewrites during later solo launches keep that time. A
  game that starts more than 24 hours (`SST_OUTAGE_MAX_AGE_S`) after it, or before it by more than
  an hour (clock set back), drops the carry: no arming, no queued switches, no seeded session, and
  the file is removed. So "solo play is never sent" holds once an outage is a day old.
- **Read errors.** A read that fails for another reason than "missing" (a sharing violation on
  Windows, say) is retried twice, one second apart. A file that was never read is never replaced or
  removed; after the third failure the carry is left alone for that run. A read that succeeds only
  after the first online pass of another session is dropped (not queued, not handed over).
- **Backoff.** A failed write or removal is retried after 1 s, doubling to at most 60 s.
- **Restore.** The launcher never restores `sst-outage-v1.bin` (any case) from a backup: a copy is
  stale. A live carry is kept. `sst-scenes-v1.bin` is restored with its save: recovery only learns
  bits that the restored save has set.

Limits: like the scene history, the file is per save folder, not per save slot. Within the 24
hours, a solo launch still queues switches for the next join of that session. A carry restored in a
game that then runs for more than 24 hours without connecting stays armed until that game closes. A restart that
loads another slot keeps the arming, so that slot's own offline switches are queued too; the flush
still sends only bits the loaded slot has set. A game closed while online writes no file; the host
replays its cache, but if the host player quits too, the other-table case above is still lost.
Chest claims received but not granted are not carried.

Needs one live check (the engine wiring was only syntax-checked on CPU). With `SST_TRACE=1`:
join, cut the link (stop the relay or unplug), set a scene switch (open a door, hit a crystal),
save, quit the game, start it again, load the same file and reconnect. Pass: the log shows
`outage carry restored: 1 offline scene changes queued`, then `outage carry: 0 held flags handed
over` and `reconnect catch-up announced 1`, and the teammate's switch is set.

## Late joiner story application (audit 2026-12-11)

A fresh save joining a late-game host receives every shared story ID from
[story-sync-policy.tsv](story-sync-policy.tsv) in the host's reply. Incoming flags queue as pending
even during boss fights, events, trials or the title hold (`sst_world_receive`). They are applied
in `logical_flags` only on a tick where `progress && !boss && !trial && !event && !paused &&
safe_action(action)`. That gate is sampled once per tick, so on the first such tick every pending ID
lands in ID order through the native StoryflagManager setter, after the one-time pre-sync
`backup()`. Only these per-ID gates exist:

- 120 waits for the full personal key-piece counter.
- 22 waits for Stone of Trials ownership (item 180) and personal Hylia completion (story 209). Both
  halves arrive together through the team-shared Hylia trial reward (`grant_trial`, reward index
  `SST_CONTAINER_CHESTS + 209`, item 180), never as a generic flag. A sender whose 209 is set also
  repairs its own item 180 and announces that reward, so `storyflag 209 1` on the host counts as a
  finished Hylia trial for the whole team and a following `storyflag 22 1` then applies on the joiner.
  That is the designed order, not a leak. Live 2026-12-12 (harness `story_gate_22`): 22 set on a
  host without the Stone of Trials did not reach the joiner for 10 s; 209 then completed the trial
  (joiner: `[sst-trial] granted flag=209 item=180`) and 22 applied. That run shows the sender-side
  hold; the receiver-side hold is code-read only (the predicate lives in the engine).
- 36 waits for the receiver's own 39 (Wing Ceremony), or until 17 or 22 (or a shared 132) is set
  in this save, 342/345 for its own 341 (`sst_world_held_until`; "Layer-selecting flags audit
  (2026-12-16)", segment 10). Logged once:
  `[sst-world] story 342 held until the gate is open (341)` (engine 0144) and, once per ID,
  `[sst-world] story 36 held until 39 is set here` (engine 0147; also 368 until 200).
- The `reserved-reward` IDs travel only with their personal reward transactions.
- The `local` IDs never travel (see the later-game audit below).

Boss completion flags are not in the policy. There is no event-flow data in this repository, so
nothing here shows that a particular early ID softlocks a sequence. No deferral or rate limit was
added. ID order is not story order, so spreading application over ticks would only lengthen the
partially applied state; it would not change which flags land. If a live check below fails, the
fix is a per-ID prerequisite gate like 120/22, or a policy change to `local`.

**Deadlock audit (CPU, 2026-12-16, `client/tests/joiner_deadlock_test.c`).** A fresh save gets the
full burst of a team past the Fire Sanctuary, past Sky Keep or finished (each with and without
`SST_SHARE_GATE=1` and `SST_QUEST_HOLD=all`), the bridge pass runs as in `logical_flags`, and the
receiver plays its local steps in vanilla order, each only on the layer the LYSE rows give
(ceremony 31/39 on F000 3 and F020 1, first dive 198 on F020 2 or F000 4, raise 340/796 on F402 2,
Imprisoned 2 on F401 3, gate 341 on F402 4, ending on F402 7). Found and fixed: 36 waited for 39,
but a received 17 or 22 puts Skyloft on 6-9, where neither the ceremony nor a dive setter exists,
so 36 never landed, the Sky stayed on 3 and the receiver could never dive (8 of 12 configurations).
36 now also lands once 17, 22 or a shared 132 is set in this save (known and no longer pending;
a 22 still waiting for its trial grant does not count). Every other hold (342/345, 200, 368, the
quest holds, the opt-in gate group) releases in all 12. The test's header lists its assumptions
(A1-A7): flying needs only 27, the pedestal raise works for a receiver of 141, the receiver can
beat its own Fire Sanctuary boss, the trial grant and 477 pack reach a late joiner, the key-piece
counter is full. Cost: a joiner to a team with 17 or 22 never plays its own Wing Ceremony (39
stays clear in that save), like the Zelda-flight skip below.

Live checks. Host: a late-game save. Joiner: a fresh file. Run with `SST_TRACE=1` and look for
`[sst-world] applied kind=0 id=N`.

1. **Skyloft intro, before the Loftwing.** Join while the joiner is free to walk in Link's room or
   on Skyloft before the Wing Ceremony. Watch 23/25/27/28/29/204 apply. Pass: the joiner can still
   reach and finish the ceremony or skip it coherently. The Loftwing is callable from a ledge, and
   no event repeats or hangs.
2. **First Sealed Grounds descent.** Joiner on the first visit to the Sealed Grounds or Behind the
   Temple, after landing in Faron. Watch 130/137/140/141/484/492. Pass: Impa and Groose events
   either play once or are skipped, Faron statue selection works, and travel continues.
3. **Skyview before the joiner's boss.** The joiner is inside Skyview before Ghirahim and receives
   52/69 early. Pass: the joiner's own boss fight and post-boss sequence (Skyview Spring, return
   to Faron) complete without a hang, and they can leave Faron. Note whether the Machi/Kikwi Elder
   scene still plays.
4. **Sky Keep gate.** 22 must not apply until the joiner owns item 180 and story 209 (existing gate;
   one player's finished trial grants both to everyone, so Sky Keep opening for all is by design);
   the joiner's `[sst-trial] granted flag=209 item=180` line must come before its 22 apply.
5. **Reload safety.** Save and reload after the burst. Pass: the same IDs remain set and no applied
   line repeats for them.

## Later-game story policy audit (2026-12-11)

Scope: Sky Keep, dungeons, Silent Realms, Thunderhead, Lanayru, Fire Sanctuary, the Hylia's
Realm/Demise ending, goddess cubes/chests, Gratitude Crystals, Skyloft side quests and item
upgrades. Evidence is limited to the TSV names, `sst_chest.c`, the reward catalogue and these
docs; there is no event-flow data in the tree. Risk classes: (a) a shared flag consumes a
per-player reward, (b) a shared flag lands without its world prerequisites, (c) an unshared flag
blocks a path both players need.

Policy `local` (reason must start with `local:`; `scripts/update-story-policy.py` rejects a
`local` ID that `sst_chest.c` reserves, and `client/tests/world_test.c` asserts each is refused):

| ID | Class | Reason |
| --- | --- | --- |
| 511 | a | Thunder Dragon Lightning Round heart piece proof; no reward transaction. |
| 292, 293, 294, 296 | a | Pumm/Kina completion steps may own personal NPC payouts; held until checked live. 293 (job 2 taken) stays local with them so the chain keeps its order. |
| 688 | b | After-completion chandelier state of Pumm's 3rd quest; 296 is local. |
| 399 | a | One-time free diving-game attempt. |
| 581 | a | Mallara's 20-rupee step; her 575 pack shares the crystals, the rupees stay with the collector. |
| 840, 846 | — | Per-player UI mode/menu tab, not world state. |
| 1087 | — | Goddess chest count is a counter. |

Reviewed and kept `shared`: goddess cubes 227-256 and 649 (sky/Thunderhead goddess chests in
F020/F023 are personal TBox receipts, so each player still gets one copy); tool upgrade 90 (items
75/76/77 travel as receipt-backed gifts with prerequisite repair); sword cutscenes 350/583 (sword
tiers travel by chest receipt; 583 waits for the receiver's own 15, Event self-skip audit); spiral charge 363/364/641/642; Thunderhead 194/195; Sandship
271/272/259/262/263; Skipper/sea chart 265-280, 496-499, 519-521; Batreaux follow-ups 1091,
1116, 1200 (360 travels with the Tycoon Wallet); NPC quest starts and step flags (each pack's
reward is a personal receipt). Silent Realm completions 206-210 and Sky Keep 22 keep their gates.

Needs a live check (do not change without one): Sky Keep Triforce 17/728/729/730 and room flags
694-701/1098/1120 (b/c), Sky Keep goddess wall 420 (a), True Master Sword 350 and the
Zelda/Demise follow-ups 349/798 (b), Sealed Grounds statue 484 (b; by name the statue drop after
the Triforce, in F401 EVNT; segment 10 audit and live check in co-op-playthrough.md, 2026-12-16),
water basin 677 and escorts 743/744/706 (b), Lanayru SotH ordering 465 (b), Life Tree 750/794
versus the personal Lightning Round 511 (a), Thunderhead 194 versus scene flag 2x20 (c), Pumm chain starts 290/291/367 (b; 293 is local), Beedle cage 476 and Scrapper pickups
372/397/673/687 (a), Orielle bird 1082 (a), item-seller stock 127/809 (a), Owlan's wooden shield
289 (a), and the Lanayru light pillar, which has no reviewed ID while Faron 46 and Eldin 47 are
shared (c).

### Sky Keep rooms (2026-12-16)

Sky Keep's scene table (20, D003_0..7) is no longer shared (`sst_world_flag_allowed`,
`world_test` `check_sky_keep_scene_local`). The room layout is not a flag: it is the save array
`skykeep_puzzle[9]` (zeldaret/ss `save_file.h`), which the mod never copies, so each player's
rooms stay where they put them. But the panel (`dAcOCtrlPnl_c::updateDoorSceneflags`) sets *and
clears* door-connection scene flags in table 20 from that layout after every slide or reset, and
the mod only sends rises. Before this change a teammate's slide opened doors in the receiver's
Sky Keep that the receiver's layout keeps closed, and they stayed open until the receiver slid a
room. Nothing else is lost: Sky Keep chests and keys travel by receipt, not as scene flags, and
each player opens their own doors with their own keys. Story flags (room markers 694-701,
1098, 1120, Triforces 728/729/730 and 17) and Triforce items 95-97 still travel. Zone and temp
flags were never shared.

Live 2026-12-11/12 (`validation/windows-live-20261211.json`, `windows-live-20261212.json`): Sky
Keep room flags 694, 695, 697, 698, 699 and 701 reached a joiner when the host entered those
rooms; 696 did not arrive. 30 shared story IDs reached a guest within about 5 s. Local IDs
292/293/294/296/368/688/511/399/581 (368 is shared since 2026-12-16) and reward-reserved IDs never applied on the guest. The
Triforce/ending checks still need the test-only `storyflag` dev command (engine 0106) or a human.

## Campaign soft-lock audit (2026-12-12)

Scope: can a team finish the game together. Evidence is the TSV, `sst_chest.c`, the bridge gates
and vanilla quest order. There is still no event-flow data in the tree, so every item below that
is not a code fact is marked as a live check. `scripts/tests/test_story_policy.py` now runs the
bitmap `--check` and pins the rules in this section (main-quest gates stay shared, boss and
encounter IDs are never shared, held IDs and their follow-ups stay local).

Tools for the checks: `SST_TRACE=1` prints `[sst-world] applied kind=0 id=N` on the receiver.
The test-only dev command `storyflag <id> <0|1>` (engine 0106) sets one flag on one client, which
simulates "this flag was shared" without changing the policy. Use copies of saves.

### The held flags

| ID | What it gates (from names and code) | Recommendation | Live check |
| --- | --- | --- | --- |
| 292 | Pumm's first job, hot soup delivered. No reward is known for this step. 291 is shared. 293 (job 2 taken) is local since 2026-12-12, so each player runs the chain in order. | Share 292 and 293 together if the check passes. Otherwise leave both local. 368 is not part of this chain (Levias, see "Quest flows read 2026-12-16"). | Host delivers the soup; note the host's rupees and pouch before and after. If nothing is paid: on the joiner run `storyflag 292 1`, talk to Pumm. Pass: he offers or continues the pumpkin job, nothing repeats. Repeat once while the joiner carries hot soup. |
| 294 | Pumm's second job, pumpkins carried for Kina. No item reward is known. | Same as 292: share only if the host is paid nothing. | Host finishes the carry; note rupees and pouch. Joiner: `storyflag 294 1`, talk to Pumm and Kina. Pass: the harp job is offered and the barn is in a sane state. |
| 296 (+688) | Pumm's last job, the harp performance. Vanilla pays a Piece of Heart, and there is no reward transaction for it. | Keep local for good, like 511. Sharing needs a heart-piece transaction first. | Host finishes the performance. Pass: no `applied kind=0 id=296` on the joiner, and the joiner (who has 291 but not 292/293/294) can still walk the chain and earn their own heart piece. |
| 399 | The one free dive Dodoh gives after his party wheel comes back. A per-player allowance worth 20 rupees. Nothing else reads it as far as the names show. | Keep local for good. No live check needed. | None. |
| 581 | Mallara's 20-rupee step. The 575 pack pays the receiver 5 crystals and repairs 361 (`sst_chest_quest_aux`), but it does not set 581. Her 20 rupees stay with the collector (engine 0005). | Do not share it as a plain flag. If the check fails, add 581 as a second repair flag of pack 575. | Host cleans Pipit's house and collects. Joiner receives the pack, then talks to Mallara. Pass: no second cleaning offer. Fail: she asks again. Note whether she pays the joiner 20 rupees (the pack carries none). |

What the event flows say (read 2026-12-14, see "Static data read" below; policy unchanged):

- **292** is set only by the soup recipient's flow (`119-Captain`) when the soup is handed over.
  That path has no rupee or item call. Pumm (`117-Pumpkin`) only checks it.
- **294** is set by Kina's flow (`117-Pumpkin`) on the first full carry. That path pays nothing.
  Later carries, when 294 is already set, pay 50 rupees (add-rupees 50) each time, per player.
- **581** is set by Mallara (`123-Town5`) right after she gives item 4 (red rupee, 20). The sleep
  chain (`102-Zelda`, the flow that sets 329/375/376) clears it again. With 581 clear, she offers
  the dusty-house job again. So 581 is a cooldown that a night's sleep resets. A joiner without it
  getting a repeat offer is vanilla behaviour, not a failure. Keep it local; no repair flag is needed.

### Main quest walk: risks

Bosses stay personal (5, 7, 11, 13, 15; triggers 136, 288, 775). Required items travel: sword
tiers (items 9-14), Sailcloth 15, Harp 16, tablets 177-179, songs 186-193, tools and traversal
gear by receipt, Triforces. The 120 and 22 gates hold. Open risks, most serious first:

1. **Gate of Time (c). Flags found, not yet shared; see "Gate of Time: what is known" below.**
   Story 340 = gate raised, 341 = gate opened, 132 = second Imprisoned beaten ("can target the
   gate"). All three are unreviewed, so none is sent by default; `SST_SHARE_GATE=1` (engine 0138)
   is the prepared opt-in that shares them as one group. The 2026-12-13 trial saw nothing because it
   never set 140, so F402 stayed on layer 0, which has no gate actor. Sharing 340 alone could strand
   a teammate who skips the raise scene (see the recipe). 136 is excluded; 349, 350, 798 and 484
   are shared.
   Every player must walk through the gate to reach the ending.
2. **Bokoblin Base (b). Gated in engine 0115, needs one live check.** A teammate's story flags
   are now held while the local inventory is temporary (`sst_world_apply_held`), the same test
   that already holds sword, song and reward delivery. They stay pending and are written when
   the inventory is normal again. The player's own flags are still sent. Scene switches and
   plain item flags are not held. The test (`normal_inventory`: story 166 clear, two memory
   checks) dates from engine 0001 and nothing in the tree records that it was seen false inside
   the base. Check: joiner inside the base (F202) with `SST_TRACE=1`, host sets `storyflag 19 1`
   and `storyflag 170 1`. Pass: the joiner logs `story application held: temporary inventory`,
   no `applied kind=0 id=19`, gets every item back, leaves, then logs `resumed` and the two
   applies. If `held` never prints in the base, the inventory test needs a new marker.
3. **Carried quest items (b). Opt-in hold in engine 0118 for five flags (324, 476, 677, and the
   Life Tree 750/794 added 2026-12-16 in the client table, no engine change); the rest are recipes.**
   See "Carried quest items: per case" below.
4. **Tadtones (b). One live check.** 80 waits for the receiver's own scroll scene (82) or 18
   since 2026-12-16 (Event self-skip audit). 80/81 and 18 are shared; the count is
   personal. One player reaching the full count sets 18 for everyone, so a lone collector is
   safe. The Water Dragon decides by 18 alone (static, see the recipe), so a low-count
   teammate who received 18 is not stuck. The lock is a split collection: if the note groups are shared scene switches, groups
   taken by A vanish for B without B's count rising, and nobody can reach the full count. Until
   checked, one player should collect all of them. See the recipe below.
5. **Skipped boss, later layer (a). No code change.** Boss flags 5, 7, 11, 13, 15 have no TSV
   row and are never shared; post-boss world flags are (52/69, 64/65, 8, 140/141, 194, 369, 350,
   484). A player who never beat that boss may find the dungeon on its later layer and lose the
   personal heart container (item 93, which has no reward transaction: `docs/protocol.md`).
   Holding the post-boss flags behind the personal boss flag is refused: it would turn a lost
   heart container into a progress block for that player. Progress itself continues. Per-boss
   results: "Boss-skip audit (2026-12-16)" (no permanent loss found statically; Scaldera's room is
   empty until the player's own Skyview spring sets 5).
6. **Lanayru pillar (c, minor).** 46 and 47 are shared; the Lanayru pillar has no reviewed ID
   (48 by position, unconfirmed). Each player owns the Amber Tablet (item 179) and can place it,
   so this is a repeat step, not a lock. Check: `storyflag 48 1` on a save without the pillar.
7. **Pumm chain order (b). Fixed by policy.** 293 (job 2 taken) is now local, so it can no
   longer arrive before the player's own 292. Each player walks jobs 1 to 3 in vanilla order.
   A save that already received 293 without 292 from an older build (pinned in `world_test`,
   2026-12-13): on join nothing changes in the save. 293 stays set and 292 is not repaired. 293 is
   neither learned nor announced, and a raw 293 from an older peer or host cache is refused; 290
   and 291 travel as usual. What Pumm offers on such a save is in-game behaviour and was not
   checked live.

### Carried quest items: per case

Evidence: TSV names, `sst_chest.c` (477 is a personal crystal pack) and the bridge loop. The
item IDs of the seedling, fruit, cage, basin and propeller are not in the tree, and neither are
the pickups' scene flags, so no item is granted on a receiver. Two groups:

| Flags | What the shared flag really is | Verdict | Change |
| --- | --- | --- | --- |
| 476, then 477 | 476 = cage collected. 477 = handed to Beedle, a reserved personal pack (5 crystals) that reaches teammates only when the holder finishes. | Possible lost reward: holder leaves for good, teammates have 476, no cage and no pack. | Hold, opt-in. |
| 324, then 325/661 | 324 = Scrapper picked the propeller up. Scrapper carries it, not the player. | Probably the same state as a vanilla save after the pickup. Unproven. | Hold exists; use only if recipe 2 fails. |
| 677, then 187 | 677 = basin lent; it only selects Eldin layer 3 (LYSE of F200, F201_1/3/4, F202_3/4, F210), where the escort Scrapper (`NpcSlb2`) stands. "Scrapper carries it" is 186, which has no TSV row and is never sent. | Static (2026-12-16): no lock. A receiver has 677 without 186, a state vanilla reaches too (any other Scrapper pickup clears 186, nothing clears 677), and the Water Dragon lends the basin again. Worst case a repeat. | Hold exists; not needed by the flows. Use only if recipe 3's re-borrow fails. |
| 64, then 65/85 | 64 = the Water Dragon asks. It is the quest start; no flag marks the scoop, and the water is personal bottle content. | No lock (static, 2026-12-16): the dragon reads 64 and the Sacred Water in the pouch, nothing else; the scoop is not story-gated. A teammate scoops their own. A hold would hide the quest. | None. |
| 750, 794, then 21/462 | 750 = robot text after the dig, 794 = tree-grown cutscene (after the planting by order; when it fires is noted in recipe 5). Seedling and fruit are personal items. | The most serious. Hold off: a holder who quits after the dig or the planting leaves teammates with 750 (and 794) and no seedling or fruit; whether they can dig or pick their own depends on scene switches (recipe 5). | Hold, opt-in: `750,794`, both released by 21 or 462 (2026-12-16). |

**The hold (`SST_QUEST_HOLD`, engine 0118, off by default).** `SST_QUEST_HOLD=476`, a list such
as `324,677` or `750,794`, or `all`. A held "collected" flag is neither sent nor written until one of its
completion flags is set on that client (`sst_world_quest_release`; the gate sits where the 120
gate sits). The collector announces only after finishing, so a holder who leaves mid-step leaves
teammates on the uncollected state, and a late joiner never gets the flag without the result.
A receiver with the hold keeps a flag from a sender without it pending, not lost. It does not
hold scene flags, so the pickup itself may still be gone for teammates. A room that already
cached the flag still delivers it to clients without the hold. Start-up logs
`SST_QUEST_HOLD=...: N quest-item flags held`. A held flag can wait forever if completion never
comes, so it is surfaced (engine 0122): while one waits (set here, or received, with no completion
flag), the Multiplayer tab's world line ends `| N quest item(s) held until completion`, the log has
`[sst-world] SST_QUEST_HOLD: story flag 476 held until completion flag 477` once per wait, and
`sst-netdiag.log` records `quest hold: story 476 waits for completion flag 477` (IDs only).

Only `476` is recommended for a trial: it is a side quest, and without the cage a teammate is no
worse off than today. `324` and `677` are main-quest gates (661 and 677 are path gates) and the
hold can make them worse: if the pickup's scene flag is shared and the holder leaves, a teammate
has neither the flag nor the pickup, where today they at least have the flag. A held 677 also
keeps teammates off Eldin layer 3 during the collector's escort, so they are in a different
area. Enable `324` or `677` (or `all`) only after that case's hold-off recipe has failed.
`750,794` is the same kind of main-quest hold: with it, nothing of the Life Tree chain reaches a
teammate before the Thunder Dragon step (21/462), so a holder who quits leaves teammates on the
undug state, and they walk the chain themselves. When 21 arrives, 21 and 462 are written first,
then 750 and 794 on the same pass (`world_test` pins this). Use it only if recipe 5 fails with the
hold off and the seedling is still there for the joiner. The two go together: a list with only one
of them holds nothing, since 750 alone would send 794 while 750 waits.

Live checks (two clients, `SST_TRACE=1`, copies of saves). Run each twice: hold off, then on.

1. **Beedle's cage.** Host collects the cage, then quits without saving over the copy. Hold
   off: joiner logs `applied kind=0 id=476`. Joiner goes to the cage's island, then to Beedle at
   night. Pass (no fix needed): the joiner can collect a cage or Beedle accepts and pays (log
   `[sst-quest]` or native crystals). Fail: no cage and Beedle does nothing. Then repeat with
   `SST_QUEST_HOLD=476` on both, from fresh copies: host collects and quits. Pass: no
   `applied ... id=476` on the joiner and the cage is still there. The joiner collects it and
   hands it to Beedle, the host rejoins (it still has its own 476 and cage) and logs
   `[sst-quest] granted flag=477`; a third save without 476 logs that and then
   `applied kind=0 id=476`. If the cage is gone even with the hold, its scene flag is
   shared too and must be excluded next (note the stage and the cage's position).
2. **Propeller.** Host has Scrapper pick it up, then quits. Joiner (has 324) goes to Skyloft and
   talks to Jakamar. Pass: 325/661 play and the windmill turns. Fail: Scrapper or the propeller
   is missing; then repeat with `SST_QUEST_HOLD=324` and check the joiner can do the pickup.
3. **Water basin.** Host collects the basin, starts the escort, quits half way. The flows predict
   the joiner (677, 743, 744; no 186) finds no basin on Scrapper in Eldin: the carried copy of a
   Scrapper item is removed when the local save has no pickup flag (see "Quest flows read
   2026-12-16"). So: (a) joiner enters Eldin Volcano and notes whether Scrapper stands at the
   escort start and whether he holds the basin. (b) If not, the joiner goes to the Water Dragon in
   her lair and talks to her. Pass: she lends the basin again (the "once again" or the first-time
   line), Fi calls Scrapper, Scrapper loads it, and the escort then ends with the frog watered (187
   on the host). Fail: she gives no basin line or the basin is missing in the lair; only then
   repeat with `SST_QUEST_HOLD=677` and check that the joiner can collect the basin.
4. **Sacred Water.** Settled statically (2026-12-16): the dragon checks 64 and the Sacred Water
   in the pouch only, and the scoop is not story-gated, so a teammate scoops their own. One look
   is left: host scoops, quits; joiner with an empty bottle scoops at Skyview Spring and heals the
   dragon. Pass: water in the bottle, 85 set, `sent kind=0 id=85`. No hold either way.
5. **Life Tree.** One run, both clients `SST_TRACE=1`, no `SST_QUEST_HOLD`. (a) Host digs
   the seedling in Lanayru Gorge. Expect on the joiner within about 5 s `[sst-world] applied
   kind=0 id=750`. Note every `[sst-world] sent kind=2 id=N table=T bit=B` the host logs within
   a few seconds of the dig: that N is the dig-spot candidate. If the joiner then logs
   `[sst-world] applied kind=2 id=N table=T bit=B wrote=1` for the same N, the dig spot is a
   shared scene switch. (b) Host quits. Joiner goes to the dig spot. Pass: the seedling can be
   dug up. Fail: the spot is empty (expected exactly when (a) showed the joiner applying N). (c)
   Host saves (on the copy) right after the dig, so the seedling is still in its pouch when it
   rejoins; then it plants and gets the tree grown. Note at which moment (planting, or the grown
   cutscene) the joiner logs `applied kind=0 id=794`. Host picks
   the fruit (note `sent kind=2` lines again), quits. Joiner goes to the tree. Pass: a fruit can
   be picked. Verdicts: (b) and (c) pass, no fix. (b) or (c) fails with no `applied kind=2` for
   the noted N: the item flag is the problem; run again with `SST_QUEST_HOLD=750,794` on both
   from fresh copies. Expect at start-up `[sst-world] SST_QUEST_HOLD=750,794: 2 quest-item flags
   held until completion`, on the host after the dig `[sst-world] SST_QUEST_HOLD: story flag 750
   held until completion flag 21`, and on the joiner no `applied kind=0 id=750` or `id=794`. Host
   quits. The joiner digs (it logs the same `held until completion flag 21` line for its own 750),
   plants and heals the dragon itself, so it never logs `applied` for 750/794; the rejoining host
   logs `applied kind=0 id=21`, `id=462`, `id=750`, `id=794` in that order. (Had the host healed
   the dragon instead, the joiner would log those four.) Pass: the joiner digs and finishes. (b) fails with the
   joiner applying N: the hold cannot help; that scene switch must be excluded from sharing
   (report N, the stage and the room), and until then the "one player does the whole chain" rule
   stays.

**Tadtones recipe.** No hold on 18 (80 has a scroll hold, see Event self-skip audit): 18 (all collected) is shared and there is no carried item
to wait for. The Water Dragon checks 18, not the count (static, 2026-12-16): her talk entry in
flooded Faron (flow 204-ForestF3, entry node 16, the node the randomizer re-points as "Talk to
Water Dragon in Flooded Faron") goes straight to one storyflag branch on 18 (node 19,
handler 3 = `!getCounterOrFlag`). Flag set: node 21 sets 16, unsets 176 and 55, sets 20 if 19
and 21 are set, and exits. Flag clear: node 20, the "keep collecting" line. No counter, scene
flag or item is read on that path. Vanilla has no saved tadtone counter (the randomizer adds its
own, 953, to gate the completion event) and the randomizer's "Water Dragon's Reward" works with
the vanilla groups only partly collected. Under 18 the clef game and tadtone actors do not
initialise (the randomizer patches both to keep them), so a receiver could not collect again
anyway. A receiver with 18 and a low count gets the part from her, and 16 is shared; no 18 -> 16
row. Sources (read-only): zeldaret/ss e272dd7 `src/d/d_message.cpp` (`handleBranch`,
`branchHandler03`), `config/SOUE01/rels/d_t_clef_gameNP/symbols.txt`; ssrando 6ccbac7
`eventpatches.yaml` (204-ForestF3 index 16/20), `asm/patches/ss_necessary.asm` and
`custom_funcs.asm` (`d_t_clef_gameNP.rel`), `logic/requirements/Faron.yaml`; the en_US
204-ForestF3 flow in lepelog/skywardsword-tools 3567e74, decoded in a scratch directory only.
The remaining lock is a split collection through scene switches. One run, both clients
`SST_TRACE=1`, in flooded Faron Woods. Host collects one group: note each `[sst-world] sent kind=2 id=N table=T bit=B` on the
host at the pickup, and whether the joiner logs `[sst-world] received kind=2 id=N ...` and then
`[sst-world] applied kind=2 id=N table=T bit=B wrote=1` (or `held kind=2 id=N ... reason=R`) for
the same N. Joiner then collects a different group, same notes the other way. Each checks the
score sheet. Pass: no group-pickup N reaches the other client, and each can still collect the
other's group (the count rises). Fail: the other client applied N and that group is gone while
its count did not rise; report N, the stage and the layer so the switch can be excluded from
scene sharing. Neither client should log `applied kind=0 id=18` until one of them has the full
count. Keep the "one collector" rule until this passes.

**Quest flows read 2026-12-16 (basin, Sacred Water, Levias' soup, trial gates).** Same method as
the Tadtones recipe, read-only: the en_US_hd event flows, stage layer tables (LYSE) and room object
lists of lepelog/skywardsword-tools 3567e74, decoded in a scratch directory only (every node cited
here is identical in en_US); zeldaret/ss e272dd7 `src/toBeSorted/salvage_mgr.cpp`,
`src/d/a/d_a_salbage_obj.cpp`, `src/REL/d/a/obj/d_a_obj_island_nusi.cpp`, `src/d/d_message.cpp`,
`include/d/flag/storyflag_map.h`; ssrando 6ccbac7 `asm/patches/ss_necessary.asm`,
`eventpatches.yaml`, `logic/requirements/Skyview.yaml`. Story-flag sync is set-only and IDs without
a TSV row (186, 169, 365, 366, 781 below; 200 had none until the Levias pair below) are never sent (`sst_world_flag_allowed`,
`sst_world_receive`).

- **Water basin (recipe 3).** Scrapper's cargo is a table in `salvage_mgr.cpp` (quest started,
  picked up, delivered): basin 467/186/187, propeller 323/324/325, Levias' soup 364/365/368. The
  current cargo is the item whose pickup flag is set and delivery flag clear. A carried copy is
  removed when it is not the current cargo; the standing basin (`WtrJar`, F102_2 room 0, layer 0)
  stays unless it is the cargo or delivered (`d_a_salbage_obj.cpp`). Fi's flow 203-ForestF2 entry
  203_57 sets 186 (node 166), then 677 (206), and clears 366 and the other pickup flags. No flow
  branches on 677; it only picks Eldin layer 3, where `NpcSlb2` stands. The dragon (203_92, with
  16 clear) branches on 186: set, she asks for it back later (170); clear with 467 set, she lends
  it again (175, or 169 the first time, by scene flag 127). Scrapper's escort start (303_36, node
  213) branches only on 744 (short or long intro), then sets 743. A receiver has 677 without 186,
  which vanilla also reaches (other Scrapper jobs clear 186, nothing clears 677), so the remedy is
  borrowing again: a repeat, no hold. Do not share 186: when a new pickup flag appears, the manager
  clears every other undelivered one (`setPickupIndex`), so it would empty a teammate's Scrapper.
  For the same reason a shared side-quest pickup (372 crystal ball, 397 party wheel) that arrives
  during a player's escort drops that player's basin (borrow again). Sync is set-only, so a
  receiver keeps 743 after the collector's flow clears it (303_29, node 291); only Fi's escort
  hint reads it (006-1KenseiNormal node 180).
- **Sacred Water (recipe 4).** The dragon (203_91) branches on 64 (node 51), then on Sacred Water in
  the pouch (node 70, branch type 19 case 7): with it she is healed (85, node 351), without it she
  repeats the request (69). The item-get flow (003-ItemGet 003_074, nodes 676 and 514) only picks
  the text by 65 and 64, so the water can be scooped before 64 and after 65; ssrando lists it as
  bottle plus dungeon access. Skyview Spring (B100_1: 65->4, 206->3, 5->2) is on the same layer for
  both players until 65. No lock, no hold.
- **Levias' soup (segment 8).** 368 is set only by 120-Nushi node 23, with 288 (Bilocyte fight
  trigger, node 24), when Scrapper leaves the soup (120_21). The decompilation names 368
  `LEVIAS_FIGHT_STARTED` and 200 `LEVIAS_FIGHT_DEFEATED`; the island is in its fight state while
  368 is set and 200 clear (`isInLeviasFight`). No other flow sets 200 than Levias' first talk
  (node 22, then 169 and 781), which 120_01 reaches only when 17, 22, 369 and 19 are all clear
  (nodes 32, 31, 15, 10, 21); the boss and event code is not decompiled, so a code setter is not
  excluded. Readers of 368: Pumm's soup entry (117_11 node 211: set, it hands over to his normal
  talk 117_12 through node 216; clear, he offers only Levias' soup, which ssrando's comment on that
  node says locks the normal Lumpy Pumpkin quest; what selects 117_11 is NPC code, not read), 117_20
  nodes 489 and 491, Fi's hints (006-2KenseiNormal 56, 006-9KenseiNormal 39) and Scrapper's soup
  cargo. The song and trial path does not read it: with 369 Levias points to the trial (node 16).
  The song itself does not need 368, but Pumm's chain (292-296, his heart piece) does.
- **Levias' first talk (200), shared since 2026-12-16.** 200 is the decompilation's "Levias explains
  SotH quest" and picks these layers (LYSE, first match): Thunderhead F023 1->2 (layer 1 adds
  Scrapper and the soup pot; `NusiB` is on both), Lanayru Gorge F302 0->1 (the Thunder Dragon
  `NpcTdrB` and the gorge course), Sealed Grounds F401 3->4 (Imprisoned 2 `BBigBo2` -> Imprisoned 3
  `BBigBo3`; 175 still ranks above it), Sealed Temple F402/F407 and Behind the Temple F400 to 5
  (F402 layer 5 has `TDoor` only; the closed gate `TDoorB` is on 2-4), and F102_2, F103/F103_1,
  F202/F202_1, F303. The Water Dragon's song talk (203_81 node 323) and Goron hints (400_15, 402)
  branch on it; Impa, Skyloft and Faron readers only pick text. The Tadtones (`Clef`, F103 layer
  2) hang on 80, not 200; that the dragon's 200 talk starts that quest is inferred. So a receiver of
  19/369 who never met Levias could not reach the Thunder Dragon's layer (Lanayru part) or
  Imprisoned 3's, most likely not the Water Dragon's song request (Faron part), and could no longer
  set 200 (Levias' talk needs 17, 22, 369 and 19 clear). Fix (`sst_world_held_until`,
  `sst_world_held_also`, `sst_world_gate_held`, engine 0146): 200 and 368 are shared. A
  teammate's 200 is written once 341 (gate opened) and 132 (Imprisoned 2 beaten) are set in this
  save, since 200 ranks above both and would skip the closed gate or the Imprisoned 2 fight, and
  once 19 or 369 is known here (set locally or received), so a player who can still meet Levias
  plays the Bilocyte fight and talk. 368 is written only after 200 is set here (ascending order:
  one pass), so the island is never in its fight state (368 set, 200 clear) and Pumm's normal talk
  opens as in vanilla, where 200 implies 368. A late delivery is no longer a problem: 200 lands
  with 19. Accepted: a receiver who wants a dragon part before 19 or 369 arrives meets Levias
  themselves; a carried soup is dropped when 368 lands (Scrapper's cargo); 169 (Eldin eruption
  ready, set by Levias and by Fi's 006_004 while 19 is clear) stays local; 288 stays an encounter
  flag. Tests: world_test "Levias pair", `test_levias_pair_is_shared_with_its_hold`. The engine
  patch was syntax-checked and imports cleanly; not built or run in game. Live check (save copies):
  A with 200/368/19, B with 341 and 132 and neither; B logs `story 200 held` until 19 arrives, then
  gets 200 and 368: no fight on the Thunderhead, Pumm's normal talk, the Thunder Dragon in the Gorge,
  Imprisoned 3 at the Sealed Grounds.
- **Trial gates.** The overworld gate is a `WarpObj` (F100 room 0 layers 3 and 4, F000 room 0
  layers 4 and 5, F200 room 2 layer 2, F300 room 0 layer 0). F100 layer 4 is 206 (16->5, 206->4,
  71->3), so a receiver granted 206 still loads it. Its code is not decompiled; ssrando makes trials
  re-enterable by disabling four story-flag checks in the gate's init, four in its open state and
  the routine that removes the gate when its story flag is set. Inferred, not read: vanilla removes
  a finished trial's gate, most likely by the completion flag (206-209), which `grant_trial` sets on
  every player. So a receiver probably cannot re-enter, needs nothing inside (reward and completion
  are granted) and no hold is needed.

**Skipped boss recipe.** One client, copy of a save from before Ghirahim in Skyview. Run
`storyflag 52 1`, `storyflag 69 1`, `storyflag 64 1`, `storyflag 65 1`, then walk to the boss
door. Note: which layer loads, whether the boss fight starts, and whether the heart container
appears after a win. If the fight is gone, the heart container is lost for that player; the fix
is then a heart-container transaction, not a flag hold. Superseded by the live checks in "Boss-skip
audit (2026-12-16)" (the trigger is 206, not 52/69/64/65).

### Layer-selecting flags audit (2026-12-16)

Question: which story flags pick a stage layer, and is one of them local while only an event sets
it that a receiver can skip because a shared flag already moved them past it (the 342 class)?
Method, read-only, nothing copied into the tree: every LYSE table of the 102 StageHD `stage.bzs`,
the EVNT story1/story2 of all 247 StageHD `room.bzs`, per-layer object lists, and the set/unset
event nodes of the en_US_hd flows (`000-Test`, `198-Test` ignored), all from
lepelog/skywardsword-tools 3567e74; zeldaret/ss e272dd7 `src/REL/d/a/obj/d_a_obj_seat_sword.cpp`,
`src/d/lyt/d_lyt_save_mgr.cpp`, `include/d/flag/storyflag_map.h`. Bound: actors are covered only
through EVNT and flow setters; actor parameters were not decoded. The first matching LYSE entry
wins (as in the F402 read below). "Local" means no TSV row or `local`.

- Already shared (no risk of this class): 16, 17, 19, 21, 22, 27, 29, 65, 71, 80, 87, 137, 140,
  141, 155, 170, 179, 190, 265, 272, 342 (held until 341), 369, 370, 375, 677, 706, 730, 1098, 1200.
- Another channel or owned elsewhere: 206/208 (`grant_trial` sets them on every player); 200 and
  368 (separate fix); 132/340/341 (owner decision, Gate of Time).
- Personal fights, each player wins their own: 5, 7, 11, 13, 15, 67, 83, 84, 131, 133, 134, 347,
  486, 648, 812. A shared flag that ranks above one of them is the skipped-boss risk (item 5).
- Set and cleared again by vanilla (minigames, boss rush, refights, intro): 172, 213, 501, 530,
  703-705, 726. Never share them: sync is set-only.

| ID | Layers (stage: layer) | Only setter | Can a receiver skip it? | Result |
| --- | --- | --- | --- | --- |
| 36 | F000: 4/5, F020: 2, F001r: 3/4, F008r: 2/3, F400/F401: 1 | F008r room 0 EVNT 2. Code: Hero Mode save prompt only. | **Yes, proven statically.** The chain is pull, then the sword's item flow (003_011: node 462 sets 3, node 524 exits to F008r SCEN 7, layer 14 entrance 5), EVNT 1 (sets 38, exits to SCEN 8, entrance 6), EVNT 2. No other SCEN in any stage or room reaches entrances 5 or 6. The pedestal (`SwrdSt`, F008r room 0 layer 0, `dAcOSeatSword_c` subtype 0) starts in its taken state when 3 is set (`checkPlayerHasSword`), and 3/38 are shared, so a receiver never starts the chain (Fi's `NpcKen` there is not decompiled). Consequence: both setters of 198 (jump off the Loftwing; flow 107_50 on F020 layer 2, 107_51 on F000 layer 4) sit only on layers 36 selects before Imprisoned 1, so the receiver cannot dive to the surface; Skyloft also stays on the ceremony-day layer 3, the Sky on 1 or 3 (no island NPCs), and NPC talks in 100-Town, 104-Rival, 108-ShinkanA and 122-Town4 branch on 36. | **Fixed:** shared; a teammate's copy is written once 39 (the receiver's own Wing Ceremony, F000 room 0 EVNT 13, local) is set, so a player before the ceremony keeps the race layers. Cost: a receiver of 3/38 who finishes its ceremony skips its own Zelda flight (F020 layer 3), the night Fi chase (F000 layer 2, Knight Academy layer 2) and the night statue (F008r layer 1, whose two chests are no ssrando check); what those set already arrived with the sword (3, 38, 40, Sailcloth). `world_test` "Layer-selecting flags audit", `test_story_policy.py` `LAYER_HOLDS`. Held log (engine 0147): `story 36 held until 39 is set here`. Also released once 17 or 22 is set here (ceremony layer gone; late-joiner deadlock audit). Not seen live. |
| 5 | F211: 1, B200: 2, F200 and Eldin stages: 1 (until 48/677/19), F100/F101: 2, B100/B100_1: 2 | B100_1 room 0 EVNT 1 (spring; entrance 1, reached through SCEN 2 from the crest, see "Boss-skip audit") | Personal by policy. A receiver who never beat Ghirahim has no 5: Eldin Volcano loads its base layer only (layer 1 holds the Mogmas, event tags and enemies) until 48, 677 or 19, and Thrill Digger (F211) stays on 0. Once 206 (granted to all) arrives, B100 and B100_1 load layer 3, without Ghirahim (`BGh`, layers 1/5); the intro and the crest most likely still lead to the fight and to EVNT 1 (inferred, see "Boss-skip audit"). | Live check under risk item 5 (skipped boss): copy of a save after Skyview's shared flags but without 5, walk Eldin. Recovery: beat Ghirahim 1 and strike the spring crest, most likely also after 206 (Boss-skip audit, live check 1). No change: 5 is pinned never shared. |
| 9 | F300: 2, F300_1-4: 2, F400: 3 | F300_4 room 0 EVNT 20 | Trigger not identified (no event tag in F300_4 tied to it). The harp (item 16), 140 and 141 are shared. | Live check. Without 9: Lanayru Desert on 1 (an `EvntTag`, other enemies) and Temple of Time on 1; no required actor found only on layer 2. F400 is masked by 13/200/133/16. |
| 138 | F402: 1 | F401 room 1 EVNT 2 | Trigger not identified; 137 (EVNT 7, Fi's intro on arrival) is shared. | Live check. Without 138 and 140 the Sealed Temple loads its base layer only (layer 1 adds Impa's doors, 4 exits, a map mark). 140 (shared) masks it. |
| 4 | D100: 1 | F101 room 0 EVNT 3 | Trigger not identified. | Live check. Without 4 and 206 Skyview has no layer 1 (its enemies and gates). 206 masks it. |
| 175 | F402: 6, F401: 3 | Set 400-Desert 264/358, 404-DesertF3 161; cleared 404-DesertF3 165 (Thunder Dragon healed) | Stale, not skipped: a receiver who heard the Goron and then got 21 shared keeps 175, so without 133 the Sealed Temple loads 6 instead of 4/5 (layer 4 has `TDoorB` and an exit). | Live check, Gate of Time area (owner decision); no change. |
| 176 | F300_1: 3, F303: 3 | Set 500-CenterField 567; cleared 204-ForestF3 182 (sets 16) | Stale: a receiver who heard Groose and then got 16 shared keeps 176; Lanayru Mines/Caves on 3 instead of 2/1 until 21. | Live check; only NPC placement differs. |
| 31 | F020: 1 | 108-ShinkanA node 37 (Instructor) | No shared flag closes the talk. | Not at risk (layer 1 is the race). |
| 48 | F300_1-4: 1 | Code (pillar) | Repeat step, see item 6. | Existing row. |
| 270, 497 | F301_7: 2/3 | 402-DesertF2 nodes 79, 66/257 (after Moldarach 2) | The fight stays on layer 1 until the receiver wins it. | Not at risk. |
| 656 | F301_6: 1 (F301_1 masked by 272) | Code (Timeshift Orb pedestal) | Own puzzle. | Not at risk. |
| 693 | D003_6: 2 | Code (Sky Keep door) | Sky Keep is per player. | Not at risk. |

Live check for 36 (save copies, `SST_TRACE=1`, debug data): a receiver after its Wing Ceremony
but before the statue; the host pulls the sword. Pass: the receiver logs `applied kind=0 id=` 3,
38 and 36, and on reload Skyloft shows the shops (layer 4) and the Sky its island NPCs (layer 2).
Then the receiver flies to the Faron pillar: Fi's 107_50 talk plays and the jump off the Loftwing works (198).
A receiver before its ceremony: 36 stays pending (engine 0147 logs `story 36 held until 39 is set
here`) until the ceremony ends, and the race still runs, unless 17 or 22 is set in that save (then
36 lands at once; see the late-joiner deadlock audit).

<!-- Sources: lepelog/skywardsword-tools 3567e74 StageHD stage.bzs LYSE, room.bzs EVNT/SCEN/LAY
(F008r r00 EVNT 0-2, SCEN 8; F000 r00 EVNT 13, SCEN 43; F300_4 r00 EVNT 20; F401 r01 EVNT 2, 7;
F101 r00 EVNT 3; B100/B100_1 r00 EVNT; NpcTke entry points 0x29fe/0x29ff in F020/F000 r00), en_US_hd
flows 003 (003_011), 107 (107_50/51 set 198), 108, 400, 402, 404, 500, 204; zeldaret/ss e272dd7
d_a_obj_seat_sword.cpp checkPlayerHasSword/create, d_lyt_save_mgr.cpp (36 on Hero Mode). -->

### Boss-skip audit (2026-12-16)

Question: when a teammate beats a boss, what reaches a receiver who has not fought it, and can the
receiver lose the fight, its heart container (item 93, no transaction), its item, the spring or
flame scene, or the way out? Method, read-only, nothing copied into the tree: LYSE of every
StageHD `stage.bzs`, per-layer objects, EVNT and SCEN of the boss, spring and dungeon rooms, and
the en_US_hd flows, all lepelog/skywardsword-tools 3567e74; zeldaret/ss e272dd7
`include/d/flag/storyflag_map.h`, `include/d/d_bzs_types.h` (EVNT), `src/toBeSorted/actor_info.cpp`;
ssrando 6ccbac7 `patches.yaml` (B200, B301, D301) and `gamepatches.py` (`patch_heart_co`).
"Read" is static data; "inferred" is not in the decomp (the heart container actor and the EVNT
reader are stubs or absent).

Code facts (read): every `B*` stage is a boss stage (`sst_world_boss_stage`), so no scene switch
rises from a boss room or spring (heart container pickups, boss doors, spring doors stay
personal). Story flags set there still travel if shared. Boss flags 5, 7, 11, 13, 15 are encounter
IDs. Flame swords travel as checked sword tiers, tablets as items. 206 reaches every player
through the trial grant (engine); the story path refuses 206-210 (`sst_chest_trial_reserved` in
`sst_world_flag_allowed`), so no `sst_world_held_until` row can hold it.

Triggers (read: PLY, SCEN, EVNT and object params; inferred: what the params mean). A PLY's cutscene
byte names the EVNT its entrance plays, a `ScChang`/`SngGS` byte names a SCEN, an `EvntTag` low byte
an EVNT. B100 `TgDefea` p1 `..65` (boss-defeat flag 0x65) matches `HeartCo` p1 `6665`, so a heart
container's low byte is its appear flag and the next byte its collected flag (0x66).

| Boss | Receivable flags in its boss/spring LYSE | Fight, heart container, scene | Result |
| --- | --- | --- | --- |
| Ghirahim 1 (B100, spring B100_1) | 206 (trial grant): B100 3, B100_1 3. 65 (shared): B100_1 4. | `BGh` only on B100 1 (83) and 5 (boss rush). Entrance 0 (from Skyview) plays EVNT 0 (intro, sets 466), which exits by SCEN 2 to B100 layer 1 whatever LYSE says (read); that PLY's story field is `0xF805`, low 11 bits = 5, so the intro is most likely skipped only once 5 is set (inferred). Spring: EVNT 1 (sets 5) is played by entrance 1, reached only by SCEN 2 (B100_1 layer 13), which the crest `SngGS` (p1 `..0269`) names; the crest is on layer 0, loaded on every layer (read; trigger meaning inferred). The container is also on B100 layer 3 (Skyview 2 Stalfos) as `66df`: same collected flag, appear flag = that layer's `DieTag` 0xdf, so it is re-offered after the Stalfos (inferred). | Most likely nothing lost after 206: intro, fight, container and 5 stay reachable. Live check 1. |
| Scaldera (B200, spring B210) | none. LYSE is `7->1 5->2`, no default, so without 5 the room loads layer 0 only. | Layer 0 (read): `RkDrgn`, bomb flowers, boss door `DoorBs`, two `ScChang` to the spring (SCEN 0/1); no `RolRock` or fight `EvntTag` (EVNT 0/1, the boulder that becomes Scaldera), no `HeartCo`, no `SldDoor`. ssrando replaces this table with default layer 2 so the temple works before Skyview (read). D200 room 4 also has a SCEN forcing B200 layer 1 (post-fight); which exit uses it was not resolved. | **Delayed, not lost.** Without its own 5 a player finds an empty room: no fight, container or spring (7, 463 scene) until 5 is set, which stays possible (Ghirahim 1 row). Leaving: the boss door is on layer 0 (inferred usable); Teleport anywhere is available to every player. If 5 ever proved unreachable, the cost would be this container and Pumm's heart piece (117 node 78 offers job 2 only with 7; 296 is local); no main-quest block (Amber Tablet 179 is an item). |
| Koloktos (B101, flame B101_1) | none (648 personal) | Kept (read). Flame EVNT 1 sets 582 (local) and 11. | No risk. |
| Moldarach (B300) | none (812 personal) | Kept (read). | No risk. |
| Tentalus (B301) | none | Kept (read). The same `HeartCo` (p1 `5552`) is also on Sandship D301 room 0 layers 9/10 (entered from the Sand Sea; ssrando moves it to layer 1). D301 is not a boss stage: a teammate who skips the container in B301 and picks it up on the deck would share its collected switch, and the receiver's container would not appear. Read (2026-12-16): STIF flagIndex is 18 for B301, D301 and D301_1; B301 `TgDefea` low byte 0x52 is the container's appear byte, so 0x55 is collected (inferred, actor is a stub; scene id 18*128+0x55 = 2389). The other five containers stand only in `B*` stages, whose rises the bridge absorbs (`rose` is 0 while `boss`, online and offline); sshd-rando lists both `HeartCo` as one location. No other `HeartCo` stands outside a `B*` stage. Nayru's flame EVNT 1 sets 583 (shared, held until 15, see Event self-skip audit) and 15. | **Fixed:** scene 2389 is never shared or applied (`sst_world_flag_allowed`, `world_test` `check_tentalus_heart_local`). |
| Ghirahim 2 (B201, flame B201_1) | none (84, 13 personal) | Kept (read). FS entrance F201_3 picks 13 (personal). | No risk. The deadlock test already assumes each player beats this one. |
| Imprisoned 1-3 (F401) | 141 (shared) selects layer 2, where `BBigBos` stands; 13 (3, `BBigBo2`) and 200 (4, `BBigBo3`, held until 132+341) rank above it. | No heart container or item (read). 131/133/134 personal. Skipping Imprisoned 1 (receiver beats G2 before it) costs nothing; Imprisoned 2/3 are covered by "Gate of Time" and the Levias pair. | No new risk. |

Result: statically, no shared flag removes a boss fight, heart container or flame for good (the
Ghirahim 1 part rests on inferred triggers, live check 1). The one ordering trap is read: Scaldera
needs the player's own 5 (Skyview spring crest). No hold: the only
receivable boss-layer flags are 206 (trial grant, engine path, out of scope) and 65, and holding
progress behind a personal boss flag is the trade item 5 refused. Policy unchanged;
`test_story_policy.py` `test_boss_layer_and_event_flags_are_never_shared` pins the boss-layer and
boss-event flags local. Advice for players: finish Skyview (strike the spring crest) before the
Earth Temple boss.

**Event self-skip audit (2026-12-16; closes the open item).** The open question was whether a room event skips itself when its story flag is already set. The
EVNT reader is still not decompiled, so that stays undecided. The data reads as setters: ssrando
writes custom flags there ("set defeat tentalus storyflag" 933), and the `DefaultSkip` twins carry
the same flags as their cutscenes. It does not matter here, because the scene is closed one step
earlier, by its loadzone. zeldaret/ss e272dd7 `src/REL/d/t/d_t_scene_change.cpp` (read):
`ScChang` is disabled while the story flag in rot.z & 0x7FF is set (`checkDisabled`), and enabled
only by the flag in rot.x & 0x7FF. Every `ScChang` in the 247 HD rooms was scanned against the
policy. The table judges every shared disable flag the scan found (17, 19, 23, 29, 80, 88, 130,
140, 170, 325, 342 and 562 added 2026-12-16). Stage layers are the LYSE tables of the HD stage files.

| Flag | Gate (read) | What the scene does | Result |
| --- | --- | --- | --- |
| 463 | B200 room 10 `ScChang` 0xFC27 (SCEN 1, B210 layer 13 entrance 2, EVNT 1: sets 463, no item) is disabled by 463. Its twin 0xFC24 (30 units away, SCEN 0, entrance 0) has no flag. | The arrival cutscene only. The crest (`SngGS`, SCEN 3) plays EVNT 2: item 179 and flow 301_22, which sets 7. | **No loss.** The receiver enters by 0xFC24, skips the arrival cutscene and still strikes the crest. No hold. |
| 583 | B301 layer 1 `ScChang` 0xFC12 (SCEN 3, B301 layer 13 entrance 4, EVNT 1: sets 583 and 15, item 9) is disabled by 583. B301 has no other route to it. | Nayru's flame. It is the only setter of 15 found (no flow in en_US_hd sets 15). 15 is Beat Sandship: Sand Sea F301_1 layer 3, plus the Fi, Zelda, fortune teller, Gondo, Goron and 402 flow branches. Flow 401_45 sets nothing else. | **Loss, fixed.** Without the hold a receiver never plays its flame and never sets 15. The White Sword arrives anyway as sword tier 9. Inferred: `grant_sword` uses the native item setter (`ITEM_SET_FLAG`), not the ItemGet flow (003_009) that sets 583. The HD setter is not in the decomp, where 583 has only dowsing readers. |
| 350 | F404 room 2 `ScChang` 0xFC1B (SCEN 2, EVNT 0: sets 350, item 14) is enabled by 349 and disabled by 350. | True Master Sword cutscene. By its EVNT fields it sets only 350 and gives item 14, and both travel (the scene's flows were not read). | No progress loss, only the cutscene. Already under live check (b), see the policy list. |
| 80 | F103_1 layer 1 `ScChang` 0xFC49/0xFC4B (SCEN 6, F103_1 layer 13 entrance 2, EVNT 0: sets 80 and 82, no item) and 0xFC4A (to F103 layer 1) are disabled by 80; F103_1 picks 80->2 (200->1), whose 0xFC46/0xFC47 lead to F103 layer 2. | The Water Dragon's tadtone scene. It is the only setter of 82 (299_00; 299_02 clears it when the tadtones are done), the tadtone music scroll, which has no TSV row. Read readers of 82: the clef score HUD (`dLytMeterClefMain_c::execute`, `d_message.cpp`); the clef game rel is not decompiled, so whether collection needs 82 is open. ssrando start-sets 80, 81 and 82 together and re-gives 82 through Bucha. F103 picks 80->2, the tadtone layer. | **Loss (HUD read, collection open), held as a precaution.** A receiver of 80 never gets the scroll. A teammate's 80 waits for the receiver's own 82, or for 18 (shared, all collected) set here (`scene_hold`, `sst_world_gate_held`). Until then F103_1 stays on layer 1 and the receiver plays the scene. |
| 19 | Sky F020 `ScChang` 0xFC93 (enabled by 169, local) to Bokoblin Base F202 is disabled by 19; its twin 0xFC9F (enabled by 19) dives to Eldin F200. | The whole Bokoblin Base and, behind it, the Fire Dragon (170 row). Base chests travel by receipt. 169 left set picks no layer (no LYSE row in any HD stage). | No permanent loss (inferred: the base's zev flows were not read). The receiver skips the base. |
| 170 | F221 `ScChang` 0xFC09 (SCEN 0, F221 layer 13 entrance 1, EVNT 0: sets 170, item 191) is disabled by 170; F221 picks 170->2. | The Fire Dragon's song scene. Item 191 is a song part and travels as permanent song ownership (186-193, protocol 41); 19 is shared. | No loss, only the cutscene. |
| 130 | Sealed Temple F402 room 2 layer 1: four `ScChang` (0xFC4E/4F/50/54) back to the same room's entrance 14 (`DefaultStart`), disabled by 130. | They keep the player in the temple until Impa's first talk (501-Inpa node 186 sets 130). That path sets 494 (shared), table-10 scene flags 8/23/83/84 (whether they reach a receiver was not checked) and map events; no item call. | No item or story loss (read). The receiver can leave without the talk. |
| 140 | Sky `ScChang` 0xFC95 (enabled by 9, Harp) to F400 layer 13 entrance 7 (EVNT 6, no flag or item) is disabled by 140; twin 0xFC96 (enabled by 140) dives to F401 entrance 8 (`F401IntroByFay`, sets 137 and 24). | Groose landing after the Harp. No flow sets 140 except 198-Test, a debug warp menu (each entry sets flags and exits), so the scene's zev is the setter (inferred). A receiver gets 140 and F402 picks 140->2 (the Ballad pedestal). | No loss found (inferred), only the cutscene. Live check: a receiver of 140 who never saw the landing can still raise the gate (Gate of Time recipe). |
| 342 | Sky 0xFC96 and F400 0xFC5C (to F401) are disabled by 342; twins 0xFCCC and 0xFC62 (enabled by 342) go to F406. | Entrance swap after the statue falls, no cutscene on either side. 342 already waits for 341. | No loss. |
| 88 | F100 0xFDB8 (to F102 entrance 0, `F102Intro2`, sets 88) is disabled by 88; twin 0xFDBA (enabled by 88) goes to entrance 2 (`F102Intro`, no flag). | Lake Floria intro variant. | No loss, only a cutscene variant. |
| 562 | F200 room 5 0xFC1E (to F201_1 entrance 0) is disabled by 562; twin 0xFC20 (enabled by 562) to entrance 4. | Volcano Summit intro (`F201IntroByFay`, sets 562 only). | No loss, only the cutscene. |
| 23, 29 | Skyloft F000 layer 1 0xFDEA (layer 13 entrance 13, EVNT 0: sets 23, scene 1) and 0xFDE9 (layer 15 entrance 40, EVNT 11: sets 29, scene 21) are disabled by 23 and 29. | Meeting Zelda and meeting Groose; no item in either EVNT. | No loss, only the cutscenes (flows not read). |
| 17, 325 | Sky 0xFC8E/0xFC92 (to Skyloft entrance 15) are disabled by 17; 0xFC9B (enabled by 324, to Skyloft layer 4 entrance 50) by 325. | No cutscene at either target. 17 moves Skyloft to layers 8/9; 324/325 is the opt-in windmill quest hold. | No loss. |

The flame analogues are already personal: 582 disables B101_1 0xFC0B (Farore's flame, sets 11)
and 13 disables B201_1 0xFC0A (Din's flame). Skyview's spring EVNT sets 5 (personal).

**Fix:** 583 stays shared (path gate), but a teammate's copy is written only once this save has
its own 15 (`sst_world_held_until` 583 -> 15, `scene_hold` in `client/src/sst_world.c`). The engine
pass reads 15 from the live save (`tool_owned`), so no engine patch is needed. Tests:
`world_test` (event self-skip block), `joiner_deadlock_test` (the joiner plays its own Nayru's
flame), and `test_story_policy.py` `SCENE_HOLDS`. Cost: until its own flame, a receiver with the
White Sword lacks the four extra dowsing slots (583). A save that already took 583 without 15 from
an older build is not repaired. To fix one, run `storyflag 583 0` before beating Tentalus.
The same applies to 80 (2026-12-16): a teammate's copy waits for the receiver's own 82 or for 18
set here (`world_test` tadtone block, `joiner_deadlock_test` "mid Song of the Hero",
`SCENE_HOLDS`/`SCENE_RELEASES`). Cost: before its own scene the receiver's flooded woods stay on
F103 layer 1 (no tadtones) and Fi/Kikwi lines read 80 clear. A save that took 80 without 82 from an
older build: `storyflag 80 0` before entering the Flooded Great Tree. Live check: with 80 and no
82, can a player still collect tadtones (does the clef game read 82)?

Live checks (save copies, `SST_TRACE=1`, `storyflag` test command):

1. **206 before Ghirahim 1.** Save before the Skyview boss door, no 5. `storyflag 206 1`, open the
   boss door. Note whether the intro and Ghirahim (not the three Stalfos) appear, whether a heart
   container is gained, then strike the spring crest and check 5 (Eldin's Mogmas). Pass: fight,
   container and 5. Fail: 206 does cost Ghirahim 1 or 5, and Scaldera with it; report which.
2. **Earth Temple without 5.** Save at the Earth Temple boss door with 5 clear. Expected: empty
   room, no exit to the spring, the boss door leads back. Then beat Ghirahim 1 and strike the
   crest; pass: Scaldera is there on return.
3. **463/583 pre-set.** Before Scaldera: `storyflag 463 1`, win. Expected: no arrival cutscene,
   the crest still gives the Amber Tablet, and 7 is set. With the hold, a teammate's 583 does not land
   before Tentalus, so live, just check that Nayru's flame plays and 15 is set. `storyflag 583 1`
   before Tentalus should leave the exit closed (the static result). Also check that after a
   teammate's White Sword arrives (`[sst-sword] ... item=9`), `storyflag 583` still reads 0 on a
   receiver before Tentalus; otherwise the native setter bypasses the hold.
4. **Tentalus container on the deck.** A beats Tentalus, leaves the container, takes it on the
   deck; no `sent kind=2 id=2389` line is expected (scene 2389 is local). B then beats Tentalus.
   Pass: B's container appears.

### Gate of Time: what is known

#### Actor parameters and flags decoded 2026-12-14 (supersedes the reading below)

Sources: the room 2 objects from the static read below, and the public SSHD randomizer
(https://github.com/mint-choc-chip-skyblade/sshd-rando): `data/patches/startflags.yaml`
("340 # Gate of Time raised", "132 # Can Target Gate of Time (Imp 2 defeated)", "138 # Sealed
Temple layer 1", Sealed Grounds = scene index 10), `data/patches/eventpatches.yaml` (501-Inpa
"Set GoT raised" = set story 340, and the harp-skip path sets scene flag 29, "obtained item scene
flag"), and `data/patches/stagepatches.yaml` (F402 room 2: 0xFC4A on layer 2 = "Closed Gate of
Time", 0xFC50 = "Playing BotG SwHrp", 0xFC51 = "Harp Tutorial SwHrp", 0xFC4A on layer 4 = "Open
GoT"; F403 comment "flag 342 (Beat Sky Keep)"). The SS decomp (https://github.com/zeldaret/ss)
still has these actors as stubs (rechecked 2026-12-16, see "Decomp evidence" below), so no field is
confirmed from code.

| Actor (room 2) | p1 | Decoded | Evidence |
| --- | --- | --- | --- |
| `TDoorB` 0xFC4A, layers 2/3/4/18, closed gate | `078aa954` | `p1 & 0x7ff` = **340**, the story flag that marks it raised | Good. Matches the randomizer's "340 = Gate of Time raised"; Impa's first line changes on 340 |
| `TDoor` 0xFC4A/4D, layers 4-7/14/15/19, open gate | `ffe02955` | `p1 & 0x7ff` = **341**, gate opened | Good. Same field and next ID; Groose's line changes on 341 ("Zelda's on the other side of that gate") |
| `SwHrp` 0xFC51, harp tutorial | `ff1c031d` | byte 0 = scene flag **29** (set on success), byte 2 = 0x1c (link to `Cam2Tag` `ff1c0001`) | Medium. 29 matches the randomizer's "obtained item scene flag" that leads to the Ballad (item 186) |
| `SwHrp` 0xFC50, Ballad at the gate | `ff1d0115` | by the same layout: scene flag **21** on success, link 0x1d (`Cam2Tag` `ff1d0001`) | Weak. Inferred from the tutorial switch only |

- **The raise is a story flag after all.** Playing the Ballad at the gate (scene flag 21) starts the
  room 2 cutscene whose EVNT row carries story_flag1 = 340 and story_flag2 = 796. The randomizer
  removes 796 there as "Imp trigger stuff", so 796 starts the second Imprisoned fight. The gate
  actor then reads 340.
- **Opening:** beating that Imprisoned (132) moves F402 to layer 4, where the open gate exists.
  The strike reads scene flags 80/81 and leaves 341.
- **342** marks Sky Keep beaten (the randomizer comment, and the top F400/F402 layer). It is set
  with 345 by the F407 scene after the statue falls (co-op-playthrough.md section 10). Shared since
  engine 0144, but a teammate's copy waits until 341 is set in the receiver's save.
- **Correction to the bullets below:** 340 and 341 are not only dialogue checks; they are the gate
  states. 149 is not a gate candidate.
- **Scene flags already travel.** The mod's scene kind covers all 26 tables × 128 bits
  (`SST_WORLD_SCENE`, id = table × 128 + bit, `sst_world_flag_allowed`). Only chest, key-piece,
  heart and crystal receipt bits are excluded. A bit travels only when it rises live outside a
  boss/miniboss encounter or Silent Realm (`sst_world_scene_rose`), or via the offline catch-up
  queue. F402 is not a boss stage. If the mod's table number for the Sealed Grounds is the
  randomizer's index 10, the Sealed Temple flags are ids 1301 (21), 1309 (29), 1360 (80) and 1361
  (81); that table number is not verified. Old switches are not bulk-sent to a late joiner.

Recommendation (not applied): the gate flag is **340**, with **341** for the opened gate. Do not
share 340 alone. A receiver with 340 most likely skips the raise cutscene, never gets 796, never
fights the second Imprisoned, never gets 132, and so stays on layer 2/3, where the gate cannot be
targeted and no open gate exists. Options for the owner after the check: share 340 together with
132 (and 341), accepting that the receiver skips that Imprisoned fight; or keep all local, so
each player raises the gate with their own harp (a repeat, not a lock).

**Prepared option (`SST_SHARE_GATE=1`, engine 0138, off by default).** Every player sets it. 340,
132 and 341 are then shared. A receiver writes none of a teammate's three until 340 is known, and
writes 340 and 341 only once 132 is set in its own save (a received 132 whose write fails does not
count): 340 alone, 341 alone or 132 alone stays pending, never lost, and the three land in the same
bridge pass (IDs are walked in ascending order). A late joiner gets the same rule, whatever order
the catch-up burst arrives in. A receiver who already beat the second Imprisoned takes 340 at once.
The cost is the first option above: a receiver who gets the group skips that Imprisoned fight. Off
(unset or any value but `1`), the policy is byte for byte the old one. Pinned in
`client/tests/world_test.c` (Gate of Time group). Live check, from save copies with `SST_TRACE=1`:
both players set `SST_SHARE_GATE=1` and are prepped with 140; the host raises the gate. Pass: the
guest logs no `applied kind=0 id=340` and keeps its closed gate; after the host beats the second
Imprisoned, the guest logs `applied kind=0` for 132 and 340 together (and 341 once the host opens
it), and can walk through the open gate. Then repeat with a guest who joins late.

Live check (debug data on, copies of saves, `SST_TRACE=1`; replaces the recipe below):

1. One client, save after the Harp: `storyflag 140 1`, `SST_GATE_WARP=5945`. Expect layer 2 and the
   closed gate lowered. `storyflag 340 1`, reload: pass if the gate stands raised.
   Live queue 25 (2026-12-15, two clients, `SST_STORY_TRIAL=140,340`): 140 gives layer 2 and the
   room-2 arrival dialogue (Groose and the Old One) starts on entry; 340 does not skip it, and the
   harness never left it, so the gate was not in view. Not yet answered: clear the dialogue first.
2. Same client, saved copy, no 340: play the Ballad at the gate pedestal. Note the scene switch the
   trace logs (expected Sealed Grounds bit 21), the cutscene, and that 340 and 796 rise.
3. Two clients, both with `SST_STORY_TRIAL=340`, both prepped with 140; the host raises the gate.
   Pass only if the guest logs `applied kind=0 id=340`, sees the raised gate, **and** still gets the
   second Imprisoned fight (796, then 132) or can otherwise target the gate. If not, repeat with
   `SST_STORY_TRIAL=340,132,341` and note what the guest skips. Then the owner picks the option.
4. Default policy (no trial IDs), two clients prepped with 140, guest elsewhere: the host plays
   the Ballad at the pedestal. Note the scene switch the guest logs as applied. Then the guest
   goes to the pedestal. Pass: the Ballad still starts the guest's own raise (340, 796, the second
   Imprisoned). Fail: the pedestal does nothing; then that switch must stop travelling (exclude
   its scene ID, after confirming the table number), since everyone has to raise their own gate.
   Without playing, from the harness (engine 0141): host in F402 room 2 sends `sceneflag 21 1`
   (or `sceneflag 10 21 1`, which is refused with `live table is N` if the Sealed Grounds table
   is not 10, and so confirms it). The host logs `[sst-dev] sceneflag table=T bit=21 id=I 0 -> 1`;
   the guest (`SST_TRACE=1`) logs `[sst-world] applied kind=2 id=I table=T bit=21 wrote=1` once it
   is in that table. The guest then plays the Ballad at the pedestal; pass and fail as above. The
   command only sets the switch, so the host gets no cutscene from it. Use a fresh save copy and
   session: a switch the session already knows (or once set, then cleared and set again) is not
   sent a second time, so a missing guest line then proves nothing. Both players must be out of
   the room's arrival dialogue first (live queue 28, 2026-12-15: the guest sat in it, so the
   switch stayed pending; a switch is never applied during a cutscene or dialogue). Engine 0142
   trace lines tell the stages apart: host `sent kind=2 id=I`, guest `received kind=2 id=I`, then
   `applied ...` or `held kind=2 id=I ... reason=<event|paused|action|boss|trial|progress|table|backup>`.

#### Decomp evidence for the owner's decision (2026-12-16)

Sources, read only, nothing copied: zeldaret/ss `main` at `e272dd7` (Wii decomp), its open WIP
PR #263 (`d_t_harp`), and sshd-rando `data/patches/eventpatches.yaml` / `stagepatches.yaml`.
Grades: **proven** = code or shipped patch says so; **inferred**; **unknown**.

- **No decompiled reader or writer of 340, 341 or the pedestal switch exists.** `src/REL/d/a/obj/`
  `d_a_obj_sw_harp.cpp` (`SwHrp`; states Wait, OnSwitch, EndDemo), `d_a_obj_time_door_before.cpp`
  (`TDoorB`; one state, Wait), `d_a_obj_time_door.cpp` (`TDoor`), `d_t_time_door_beam.cpp`,
  `d_a_npc_old_impa.cpp` and `d_a_b_bigboss*.cpp` hold empty state bodies or none; no source names
  340/341/796/132. Event flows are game data, so "which flows write 340" stays as recorded above
  (EVNT row 340+796; Impa's flow in the randomizer). The decomp settles nothing about the gate.
- **Closest code analogue (inferred for `SwHrp`):** PR #263's `dTgHarp_c::create` reads its scene
  switch (params low byte) and refuses to spawn when it is already set; its Wait state sets the
  switch once the harp is played nearby, then deletes itself. If `SwHrp` follows the same family
  pattern, a pedestal whose switch is already set is gone, and a teammate's shared switch would
  stop that player's own raise. Not proven: `SwHrp` is a different, undecompiled actor.
- **Randomizer (proven that the pair works):** with or without its harp skip, sshd-rando sets 340
  and then 132 in one Impa flow, never 796, and players then strike and open the gate. So a save
  with 340+132 and no fight is a working state. It never ships 340 without 132.
- **Pedestal switch ID (inferred):** table 10 is confirmed live (queue 28), but id 1301 there came
  from the dev `sceneflag` command, not a real Ballad play. `SwHrp` p1 byte 0 is 21 at the gate,
  29 at the tutorial, 29 on the randomizer's Light Tower pedestal; the gate's byte 2 (0x1d = 29)
  may be a prerequisite on the tutorial switch (1309) instead of an event link. So 1301 is the
  likely "done" switch and 1309 the likely "may play here" switch; neither role is confirmed.
- **Raise chain conflict (unknown):** the randomizer's Impa patch "don't raise the Gate of Time
  afterwards" sits right after the Ballad is given (flow index 268), which hints the tutorial event
  itself leads into the raise. That does not match a separate play at the gate pedestal cleanly.
  Step 2 of the live check below decides it.

What a receiver's game does when a teammate's 340 or 341 arrives (default policy: neither is sent,
so nothing happens; below is `SST_SHARE_GATE=1`, which sends only 132+340(+341) together):

| Receiver state | With `SST_SHARE_GATE=1` | Grade |
| --- | --- | --- |
| (a) has not played the Ballad | 132 and 340 land together (341 too once sent). F402 picks layer 4 (132) on next load: open gate actor, gate strikeable. Skips the Ballad at the gate, the raise scene, 796 and the second Imprisoned. Still owns the Ballad (song 186 is shared) | layer pick proven (static LYSE); actor behaviour inferred from the randomizer |
| (b) standing in the Sealed Temple | Writes are held during events/cutscenes. The layer is chosen at load, so the closed gate most likely stays until the next room load; whether `TDoorB` polls 340 live is unknown (empty Wait state in the decomp) | inferred / unknown |
| (c) has not beaten the second Imprisoned | 132 lands first in the same pass, so the fight is skipped and no heart container or reward tied to it is earned (none is known) | proven by the mod's own rule (`sst_world_gate_held`); fight skip inferred |
| 340 alone (never sent by any policy) | Raised gate, no 796, no fight, no 132; stays on layer 2 with a gate that cannot be targeted | inferred; why 340 is never sent alone |

Options for the owner (none applied here):

1. **Keep local (today's default).** Every player plays the Ballad at their own gate, fights the
   second Imprisoned and strikes their own gate. Cost: repeats. Open risks: (i) the pedestal switch
   (1301, maybe 1309) is still shared, so if `SwHrp` behaves like `dTgHarp_c` a teammate who
   raises first removes the others' pedestals (block, inferred); (ii) by the layer table, 13
   without 132 gives layer 3, which has no `SwHrp`, so a player who finishes Fire Sanctuary before
   raising their own gate may have no pedestal left (block, inferred; vanilla order prevents it,
   co-op order may not).
2. **`SST_SHARE_GATE=1` on every player.** First raiser's 340 plus the first 132 move the whole team
   to a raised, strikeable gate, matching the randomizer's shipped 340+132 state. Cost: receivers
   skip the raise scene and the second Imprisoned. Removes both block risks of option 1 for anyone
   who has not raised yet, as long as one teammate beats that Imprisoned.
3. **Make the pedestal switch local (1301, and 1309 if step 2 shows it gates the pedestal).** A
   bug fix for option 1, not a gate decision: each player keeps a usable pedestal. Cost: nothing
   known reads 21 except the pedestal itself; a receiver merely does not see a teammate's pedestal
   as used. Not applied, because no block is proven: run live check step 4 (with a real Ballad play
   or `sceneflag 10 21 1`) first; if the guest's pedestal then does nothing, exclude 1301 in
   `sst_world_flag_allowed` with a failing-first case next to `check_scene_trace` in
   `client/tests/world_test.c`.

#### Static data read 2026-12-14 (game files read only, nothing copied into the tree)

Source: the local decrypted romfs image, read only. `Stage/F402/NX/F402_stg_l0.arc.LZ`
(`stage.bzs` and the three `room.bzs`), the layer arcs l2, l3 and l7, and every US English event
flow (`Object/en_US/*.arc`, `.msbf` plus `.msbt`). Field layouts follow the public ssrando parser
(https://github.com/ssrando/ssrando/blob/main/sslib/bzs.py: `LYSE`, `EVNT`, `OBJ `). Event-flow
opcodes were calibrated on Pumm's flow (`117-Pumpkin`: switch param3 3 = check story flag, type-3
param3 0/1 = set/clear story flag, 8 = add rupees, 9 = give item). Evidence quality: good for
what the files say; the gate's own runtime test is in code and was not read.

- **F402 layer table (`stage.bzs` LYSE):** 342→7, 133→6, 175→6, 200→5, 132→4, 13→3, 140→2,
  138→1, else 0. The table is listed in this order. That the first match wins is inferred: it fits
  342 alone giving layer 7. The slot meaning is calibrated against the TSV in other stages: F401
  has 141→2 ("Sealed Grounds layer 2"), and F400 has 87→2 and 16→7 ("Behind The Temple layer 2/7").
  140 is shared. 13 is a boss flag (personal). 132, 133, 138 and 175 are unreviewed; 200 is shared
  with a hold (Levias' first talk, "Quest flows read 2026-12-16"). The
  boss-rush flow (`460-RairyuMinigame`) sets and clears 13, 132, 133 and 136 together, so
  13/132/133 are most likely the three Imprisoned results.
- **Gate actors exist only on layers 2 and up.** Room 2 places `TDoorB` (decomp name
  `OBJ_TIME_DOOR_BEFORE`, https://github.com/zeldaret/ss, not decompiled yet) on layers 2, 3, 4
  and 18. The same `p1=078aa954` is used on every layer, so the layer alone does not encode
  "raised". `TDoor` is on 4, 5, 6, 7, 14, 15 and 19. Both sit at (0, 7600, 10250). Layers 0 and 1
  have no gate. The l2 and l3 arcs carry the `TimeDoorA` collision and the `TimeDoorChargeBeam`
  event (the Skyward Strike); l7 carries `TimeDoorB`.
- **Harp switches exist only on layer 2.** There are two `SwHrp` objects (p1 `ff1d0115` and
  `ff1c031d`), one at (0, 7702, 11014), right in front of the gate. Each pairs with a `Cam2Tag`
  (p1 `ff1d0001`, `ff1c0001`). The l2 arc adds `SwitchHarp`. So the harp is played on layer 2
  (story 140), where the gate actor already exists.
- **Why the 2026-12-13 trials saw no gate:** the prep set 141 but not 140, so F402 stayed on
  layer 0, which has no gate actor. 342 then picked layer 7.
- **342 is not a gate flag.** No event flow sets it. It sits in `EVNT` entry `demo01` #9 of room 2,
  as story_flag2 beside 345. It is also the top selector in F400 (342→8, above 16→7), so it marks a
  late-game state. Sharing it unconditionally would push a teammate who has not reached the gate to
  the temple's last layer. **Update 2026-12-16:** the same 345/342 pair is in F407 room 0 EVNT 2
  and 3, the scene every 484 statue scene exits into; the randomizer removes story_flag2 there
  ("Sky Keep CS remove Storyflag"), which calibrates story_flag2 as also set. A receiver of 17/484
  never plays it, so 342/345 are now shared and held until the receiver's own 341 (engine 0144;
  sources in co-op-playthrough.md section 10). The "#N" numbers in this list are exit IDs, not
  entry indexes (345/342 is index 7 in F402 room 2).
- **EVNT story_flag1 is the flag a scene leaves behind.** Calibrated in F401: 137 ("Sealed Grounds
  introductory cutscene") on `F401IntroByFay` and 484 ("Goddess Statue falling") are both in
  story_flag1. The role of story_flag2 is not calibrated. F402 room 2 has: #3 340/796, #5 344,
  #6 149/795 (scene flags 58, 57), #9 345/342, #13 488, `F402First` 148/793. The same 149/795
  entry, with the same scene flags 58/57, is also in F401 room 1. Fi's line for 149 is "after
  seeing you fight" (`006-5KenseiNormal`), so 149 marks the scene after the first Imprisoned fight
  on the Sealed Grounds. It is not shown to be the gate.
- **340 and 341 are dialogue checks only.** 340: Impa's first talk. 341: without it Groose says
  "charge your sword"; with it, "Zelda's on the other side of that gate". Nothing outside the
  debug flow `198-Test` sets either.
- **The strike and opening are scene flags.** Impa's flow checks scene flags 80 (sacred force
  explained, set by her flow) and 81 (set in the flow that starts the second Imprisoned fight).
  Both travel as live scene switches.

Reading: the gate actor is present for every player with 140 (shared). Its raised state is not in
the layer data. The most likely place is a Sealed Temple scene flag written by the layer-2 harp
switch (`SwHrp`). Its field layout is not decoded, so which scene flag is unknown. If that holds,
no story ID is missing. Live scene switches are shared. A late joiner does not get old switches,
but still has layer 2 and its harp switch, owns the Harp (item 16), and can replay the step.
**Recommendation: share no story ID for the gate yet.** Run the check below. Use 149 only as the
fallback candidate, because sharing it risks skipping the post-Imprisoned scene.

Live check recipe (debug data on, copies of saves, `SST_TRACE=1`):

1. One client, any save with the Harp: `storyflag 140 1`, warp with `SST_GATE_WARP=5945`. Pass:
   the log shows `game selected story layer 2`. Turn the camera to the room centre
   (0, 7600, 10250) and take a shot: is the gate up or down?
2. If it is down, play the harp on the pedestal in front of it (the `SwHrp` spot). Note every
   scene switch the trace logs, and whether the gate rises. Check that 141 already being set (a
   shared arrival) does not remove the harp prompt.
3. Two clients, both prepped with 140: the host plays the harp. Pass: the guest gets the scene
   switch live and sees the gate. Late-joiner variant: the guest joins after the rise. Pass: the
   guest can still play the harp and raise it.
4. Only if steps 1 to 3 show the rise needs a story bit: start both with `SST_STORY_TRIAL=149`
   (then 795). The host sets it. Pass: the guest logs `applied kind=0 id=149`, the gate stands,
   and no cutscene the guest still needs is skipped. Only then add the row to the TSV.

Earlier analysis, kept for history:

Three ways the gate state can be stored, and what each means for a teammate:

- **An unreviewed story flag.** It is never sent. If 141 (shared) makes Impa's harp scene
  unavailable while the raise flag is missing, the teammate is locked. This is the only locking
  case. 331-348 is only a guess from position (the gap between reviewed neighbours); about 800
  IDs are unreviewed and the flag can be any of them. 332-339 are out: they are not boolean
  flags (live trial below).
- **A Sealed Temple (F402) scene switch.** Live rises are already shared. F402 is not a boss
  stage, but a switch that rises before the boss latch releases after the Imprisoned is dropped.
  A late joiner does not get old switches, but owns the harp and sword and can repeat the step
  if the scene is still offered.
- **The story layer alone.** F402 has layers 0-7 and 13-19. If the layer picked from 349/350
  shows the gate open, nothing is missing.

Find the flag first (tools since 2026-12-13, see docs/debug-switches.md; both only read):

1. Live, one client, debug data on, a copy of a save from after the Harp and before the gate is
   raised: send `storydump defs` once, then `storydump`. Play the harp at the Sealed Temple until
   the gate stands, then send `storydump` again. The IDs in the second `set` list that are missing
   from the first are the candidates.
2. Or offline: keep a copy of the save from before, raise the gate, **save**, then run
   `python3 scripts/story-diff.py before/wiiking2.sav after/wiiking2.sav --defs <log with storydump defs>`.
   Without `--defs` it still prints word and bit.
3. Expect unrelated rises in the same span (cutscene seen, Impa talk); test each candidate alone
   with `storyflag` in the check below before any policy change.
4. No new story bit is also a result: the gate is then a scene switch or the story layer (above).

Live check, one client, debug data on, copies of saves:

1. Load a save from before the gate is raised (after the Harp). Run `storyflag` for 141, 349,
   350, 798 and 484. Have item 14 (True Master Sword) or accept that step 3 may fail for that.
2. Dev `warp` to a Sealed Temple entry. Note the log line `game selected story layer N`.
3. Pass: the gate stands open and can be entered, or it can still be raised and struck.
4. Fail: no gate and no way to raise it. Load a save from after the gate was opened, note its
   layer, then go back to the first save and set IDs 331-348 one at a time with `storyflag`,
   reloading the area after each, until the gate appears. Stop at the first that works. If none
   works, the flag is outside that range: compare the story flag words of the two saves (a
   read-only dump is not in the tree yet) or widen the search.
5. Confirm with two clients: start both with `SST_STORY_TRIAL=<id>` (and the raise ID too, if
   two were found: `SST_STORY_TRIAL=340,341`). The host plays the step. Pass: the joiner logs
   `applied kind=0 id=<id>` and can use the gate. Then add the row to the TSV as `shared`.

#### Live trial 2026-12-13: no gate found, one lead (342)

Two clients, default post-intro seed (before the Harp, no item 14), both with
`SST_STORY_TRIAL=331-342,344-347`. The host set 141, 349, 350, 798 and 484, then each candidate in
order without clearing the earlier ones, and reloaded F402 after each. Evidence quality: weak. One
run, one seed, a seed the recipe calls too early, and the screenshots show nothing.

| Finding | Evidence | Strength |
| --- | --- | --- |
| 332-339 are not boolean story flags. The host refused each (`storyflag refused: id=N has no boolean definition`) and the guest applied none. They are untested, not negative, but a plain shared flag cannot carry them. | host log, 8 lines | Good |
| 331, 340, 341, 342, 344, 345, 346 and 347 are boolean, were set (`0 -> 1 (read back 1)`) and reached the guest (`applied kind=0 id=N`) through the trial list. | host and guest logs | Good |
| The layer the game picks for F402 stayed 0 after the five prep flags and after 331, 340 and 341. It became 7 on the first reload after 342 (host frame 31334) and stayed 7 through 347. | host `[sst]` status lines, `layer=` field | Good that it changed; the cause is 342 alone or 342 with earlier flags |
| What layer 7 shows, and whether the gate is in it. | none | Unknown |
| The screenshots cannot answer the gate question. The harness warped to F402 **room 0** (destination 5915), which draws as an empty pale background. All 34 `host-gate-*` shots are the same there: differences are confined to the hearts and Link, and the rest is pixel-identical before and after the layer change. | `host-gate-baseline-840.png`, `host-gate-341-840.png`, `host-gate-342-840.png`, `host-gate-347-840.png` and a pixel diff of all 34 | Good (that they show nothing) |

What this means:

- No ID is shown to raise or open the gate, so the policy is unchanged. 342 is a lead only. A flag
  that switches the Sealed Temple layer could also skip a scene for a teammate, which is a reason
  not to share it on a guess.
- "The story layer alone" is weaker on this seed: 349 and 350 did not move F402 off layer 0. An
  after-Harp save may pick differently.
- Not run: 348, anything outside 331-348, and every candidate on its own.

The room 2 warp and the one-at-a-time runs were done the same day (follow-up below). Still
needed: a copy of an after-Harp save (`--seed`). Only if one ID alone shows the gate raised or
open, and the joiner can use it, add it to the TSV.

#### Follow-up 2026-12-13: one candidate per run, Sealed Temple room 2

Three more two-client runs, same pre-Harp seed, same five prep flags, `SST_GATE_WARP=5945` (F402
room 2 entry 0), one candidate each. Evidence quality: good for the layer, none for the gate.

| Candidate alone | F402 layer before | After reload | Guest applied | Screenshot |
| --- | --- | --- | --- | --- |
| 342 | 0 | **7** | yes | lost |
| 340 | 0 | 0 | yes | lost |
| 341 | 0 | 0 | yes | kept: no visible change |

- **342 alone moves the Sealed Temple from layer 0 to layer 7.** 340 and 341 alone do not. This
  settles the cumulative question from the first run.
- Room 2 is the real temple interior. The kept shots (`host-gate-baseline-840.png`,
  `host-gate-341-840.png`, layer 0) show the hall, the old woman, a bird statue and the lit
  platform. No Gate of Time is in view in either, and the camera faces only one way.
- **What layer 7 looks like is still unknown.** Every run wrote its shots to the same folder and
  the next run cleared it, so the 342 and 340 shots and logs no longer exist. Only the report
  JSON of each run remains. No shot of layer 7 has been looked at.
- Policy unchanged. 342 is a strong lead for "layer switch", not shown to be the gate. Sharing a
  layer switch on a guess could skip a scene for a teammate.

Next run: 342 alone again with the shots copied out before the next start; add a turn or a walk
so the whole room is seen; then the same on an after-Harp save copy.

<!-- Sources: windows-pair-20261213T173858.json (342), windows-pair-20261213T174231.json (340),
windows-pair-20261213T174605.json (341): story_trial steps[9].extra gate_baseline, per_candidate,
layer_changes; validation-only/skel59-20261208/host/build/host-gate-baseline-840.png and
host-gate-341-840.png (341 run only; the folder held no 342 or 340 shots afterwards). -->

<!-- Sources: live-queue-results/20261213T163518/14-story_trial (host-stderr.log lines 700-5937
storyflag lines, 1257 and 4851 first layer=0 and layer=7 status lines; guest-stderr.log applied
lines; host-shots/host-gate-*.png; summary.json item 14 evidence); run-windows-pair.py
story_trial (GATE_WARP 5915, cumulative candidates, STORY_TRIAL_NOT_AUTOMATED);
client/src/sst_destinations.c F402 rows; engine-patches/0106 (refusal when location() finds no
definition). -->

`SST_STORY_TRIAL` is the prepared change. It is test-only (needs `LARECOMP_DEBUG_DATA`), off by
default, takes at most 16 IDs, and refuses reward-reserved and encounter IDs. Every client needs
the same list. The list itself is not saved, but a flag applied through it is written to the
receiver's save and cached by the host or relay like any shared flag. Use copies of saves and a
throwaway room. The native host and the relay forward unreviewed story IDs as they are.

**342 rerun with screenshots (run windows-pair-20261213T175122, shots kept outside the build folder):**
on layer 7 the same room-2 view is unchanged except that Groose now stands by the bird statue
(left of the old woman); on layer 0 he is absent. No Gate of Time is visible from this camera.
So 342 most likely marks a later Sealed Temple story state with Groose present, not the gate
itself. It stays unshared (unreviewed); the gate question remains open and needs an after-Harp
save and a view of the room centre.

## Previously admitted scene history

World revision scenes48 stores a fixed 436-byte journal beside the native save-data
files (`save_0/sst-scenes-v1.bin`). It contains only permanent scene changes already
admitted and applied during co-op outside encounters, with live source-table
metadata. It is not a snapshot of pre-existing save tables. Replay intersects
current native ownership and current receipt/policy exclusions; it learns known
team progress without queuing local save mutations. Unknown or locally cleared
bits are never invented by disk recovery. Live host/peer snapshots can still
reapply higher team progress through the existing guarded path.

The file is versioned, bounded and checksummed; replacement is atomic. Corrupt or
unreadable history is preserved and disk recovery stays disabled for that session,
while live sharing continues. Failed writes preserve the last complete file and
retry later. Backups include this file when present before the first remote merge.
The scope is the existing save-data directory; ownership is checked against the
currently loaded native file. This adds no boss/miniboss synchronization and no
new network message. Controlled native cache reinitialization and area transitions
are tested; a natural save/exit/relaunch campaign still needs validation.

## Recovery controls

Open **ESC → Multiplayer**:

- **Request team state** merges the host cache and asks active teammates for fresh progress and enemy
  health. It never replaces your complete save.
- **Resync and reload area** requests shared state, waits briefly for replies, then calls the game's
  entrance loader for your current stage, room, layer and entrance. This refreshes doors and puzzles
  whose actors only read progress when created.
- **Sync and catch up**, beside a teammate, requests fresh state and loads that teammate's area entrance.
  It does not copy their exact coordinates. The teammate must have a recent sample outside a boss or
  cutscene. Catch-up requests refresh the latest teammate state first, so an older displayed position in another area does not disable the button. The final destination check rejects other teams, defeated players and stale poses. Requests time out after ten seconds of unsafe local gameplay. Repeated state refreshes preserve a pending reload/catch-up and do not extend its deadline. A different explicit navigation request replaces the previous destination. Pending recovery refreshes cross-area teammate state once per second while waiting, without extending its deadline. Close the game map or inventory to allow the transition.

After the new player instance finishes loading, reload and catch-up report completion. The teammate table explains unavailable recovery destinations, including stale state, defeat, events/menus, boss encounters and busy actions. Failed catch-up requests name their reason, including a teammate leaving the session. A fresh defeated pose takes precedence over its menu flag; old poses are labelled as needing fresh state.

The menu shows how many received rewards are waiting, including rewards deferred to their source dungeon and small keys waiting for a free slot. Bottle rewards explain when they need a free unlocked Adventure Pouch slot; move an item to Item Check or unlock the pouch to allow delivery. The native map/inventory, dialogue, cutscenes, movement restrictions and disabled progress sharing show their waiting conditions. Conflicting reward identities remain held for review.

The first remote progress application/recovery makes a backup under
`<SST data directory>/sst-backups/save_0/YYYYmmdd-HHMMSS/`. It copies the slot directory's regular
files, including `wiiking2.sav`, and records both in-memory world buffers as `unsaved-world.bin` for
diagnosis, all in one atomic step: files are copied into a hidden `.partial-*` folder, flushed to disk
and only then renamed, so an interrupted backup (crash, power loss, full disk) never looks complete and
is removed by the next backup. A save file that changes during the copy fails the backup. A slot
directory with no save files yet (SST's own `sst-*` files do not count) makes no backup and sync
proceeds ("nothing to back up yet"): an empty backup would count toward retention and prune real ones. The newest
twenty backups are retained plus the oldest one, so the copy from before the first co-op session is
never pruned; the backup just made is never pruned even if the clock moved backwards. The baseline's
name is recorded in `.baseline` in the backup folder, so a backup named by a wrong clock cannot take
its place. A failed backup
blocks progress changes and recovery and is retried once per second; existing backups are untouched. To restore disk progress, close the game and use the launcher's "Restore a save backup" section, which
first backs up the current save, then copies the backed-up regular save files into `save/save_0/`
through verified temporary files (see docs/playing.md); `unsaved-world.bin` is a memory capture, not
a loadable save file and is never restored.

## Save binding (opt-in, CPU-tested 2026-12-12, not yet live-tested)

By default team progress follows the player: load a different save file while connected and the
team's progress is written into that file too (after that file's own backup). The save binding
stops that. It is **off by default**. Turn it on with the Multiplayer tab option "Only share
progress with the save file I joined with" (`sst_save_bind = 1` in the settings file) or with
`SST_SAVE_BIND=1`. With it off nothing described here runs.

- **Bind.** The session binds to the save file in play when you join. If you join on the title
  screen, it binds to the first file you load.
- **Same file.** Quitting to the title screen and loading the bound file again keeps sharing, with
  or without saving first. Link drops and automatic reconnects keep the binding.
- **Different file.** Loading another file pauses story, scene and item progress sharing for you,
  in both directions: nothing is sampled, sent, applied or queued for offline catch-up, and
  team-state recovery, area reload and catch-up are refused. It behaves like "Share story and
  permanent world progress" switched off. Pickups also stay local: yours are not claimed and a
  teammate's collected pickup is not removed (its receipt is not written). Enemy damage and
  carried props keep syncing; they write no progress. Teammates are not affected.
- **Notice.** The in-game notice says "Co-op progress paused: this is not the save file you joined
  with. Load it or rejoin." The Multiplayer tab keeps the longer line up, worded like its other
  world-sync lines: "World sync paused: this is not the save file you joined with. Load that file
  again, or disconnect and join again to share with this one." "Co-op progress sharing resumed."
  follows when sharing returns. The notice only shows while connected and repeats after a link drop if the
  pause is still on.
- **Resume.** Load the bound file again (the team state is requested again), or disconnect and
  join again, which binds to the file now in play. Turning the option off also lifts the pause.

How the file is identified. The game keeps every slot in one file, `save_0/wiiking2.sav`. After a
load the bridge reads that file (read-only) and finds where the current file's in-memory image
(the first buffer of the pre-sync world capture) sits inside it, by comparing 32-byte chunks. That
position is the identity: saving rewrites a slot in place, so the same slot always gives the same
position. At least 85% of the chunks that are not one repeated byte must match. The lookup runs
once per load, never on the title screen, is retried every five seconds while the file is not
identified, and logs a `[sst-save-bind]` line with the match counts. On synthetic sparse images the
lookup itself (both buffers) takes about 0.3 ms for a 64 KiB file and 1 ms for 1 MiB on the game
thread (`frame_bench` "save identity check"); reading the file is not included and the real file
size is not yet checked live.

Limits:

- A file that is on no slot yet (a new game before its first save) cannot be identified. If
  nothing is bound yet the guard stays open until the first save. If a file is already bound, the
  unidentified file pauses sharing. The same applies when you join after long unsaved play.
- The identity is the slot. Erasing the bound slot and starting a new game in it counts as the
  same file once saved.
- Two slots with identical contents (a file-select copy) cannot be told apart until one of them is
  played and saved; the bound slot is assumed.
- If the save image cannot be matched at all (unreadable file or an unexpected layout), nothing
  binds and sharing continues as if the option were off. The log line says "not identified".
- The binding lives in the running game. Restarting the game and joining again binds anew.

Tests: `save_bind_test` (same-file reload, different file, rejoin rebinds, default off, unknown
files, copied slots) and `notice_test` (`test_save_bind_notice`). **Needs a live check:** that the
in-memory image matches `wiiking2.sav` right after a load, with two different slots, and that a
new game started while bound is not mistaken for the bound slot.

## Current limits

- This is set-only progress sharing. Resettable puzzle state, movable blocks, enemy AI/targeting,
  damage animations, synchronized cutscenes and every individual puzzle script are not replicated.
  Some area changes require a reload. A full playthrough is needed to refine the switch/story policy.
- Chest sharing currently covers heart pieces, small keys, dungeon maps, boss keys, the 15 reviewed tool IDs and four passive traversal items, using vanilla v1.0.0 location identities. Rupees and materials stay with the opener; teammates only get the opened receipt.
  Other equipment rewards, boss heart containers, other pouch contents, unsupported bottle gifts, shop purchases and
  other pickups still need complete reward handling. Unsupported chests remain personal. Equipment
  bits do not implement all acquisition cutscenes/UI.
- Heart-piece chests increment each player’s own remainder modulo four and total-piece counter.
  Completing four adds one heart up to the native 20-heart limit; each new receipt heals through the
  native routine, including Life Medal bonuses. Replaying a receipt cannot heal again. This includes
  permanent scene-receipt chests and wardrobes such as Zelda’s room. Boss heart
  containers, other freestanding pickups and repeatable/temporary container rewards still need handling.
  The five permanent freestanding heart pieces are also shared. Their known save receipts can
  recover rewards after restarting, even though collected item actors no longer spawn.
- Dungeon maps and boss keys also wait for their native source dungeon before ownership and receipt
  are applied together. Other dungeon fields are preserved. Existing ownership is no longer copied
  independently through generic flags; reviewed saved receipts recover on a new session without an area visit; other containers need live
  native metadata. First-map tutorials and boss-door scripts remain personal.
- The reviewed active tools, including upgraded Bows/Beetles, Scattershot and both Nets, can
  arrive across areas. Container deliveries use personal receipts; original shop/quest gifts use
  checked ownership, prerequisite and item-wheel grants. The vanilla catalogue also recovers
  saved rewards without visits. First-use tutorials and equipped selection remain personal;
  unsupported NPC/pouch transactions still need separate coverage. Native restrictions remain active.
- Small-key rewards wait while the receiver is in another dungeon/area. Enter the source dungeon to
  receive them; both native managers must agree on its table. A full key counter leaves the reward
  pending until a key is spent. Opening the same chest locally first satisfies its receipt, so a
  queued message cannot grant it again. Key use and lock-opening scripts remain local; this does not
  yet reconcile every shared door or key from enemies/digging spots.
- The five key-piece digging spots can deliver across areas. Repeated receipts cannot increase the
  counter again. A remotely collected active spot disappears until reloading shows its hole. First
  pickup/Fi events and the Earth Temple door interaction remain local. Ordinary soil rewards and
  randomized key-piece locations are not supported by this adapter.
- Single Gratitude Crystals can arrive across areas and during the day. Receivers retain their
  own count, capped natively at 127, and each of the 15 receipts can grant once. Original night-time
  spawning and quest prerequisites still apply to local collection. All thirteen vanilla five-crystal rewards use fifteen reviewed NPC story receipt routes. Cawlin’s letter reward waits for the recipient’s personal hand-over choice, then uses that ending’s receipt. Parrow’s final pack uses personal loan proof and a conditional native bottle insertion; Batreaux’s reviewed threshold rewards share separately; his Cursed Medal chest shares through its container receipt.
- Rupees never go to teammates: chest, Batreaux and Mallara rupees stay with the collector, and
  teammates only get the receipt. A remote chest receipt removes an active unopened TBox so it cannot be collected twice; reload the area to show the
  saved opened box. Wardrobes keep their model and native empty interaction. A TBox’s auxiliary
  permanent scene switch is mirrored after its inventory receipt; chest-specific event scripts are
  not replayed. Metadata survives disconnects and
  room changes within the current game session; after every game/host restarts, previously opened
  chest contents are rediscovered when a player revisits the area. The five known freestanding heart
  receipts, 15 single crystal receipts, fifteen NPC crystal routes, Potion Lady’s gift and 125 reviewed collection rewards can be read directly without
  a visit. Three ambiguous container identities and unsupported rewards have no complete save catalogue.
- Enemy support is an explicit regular-profile list, only for placed actors with stable IDs. Dynamically
  spawned actors and unsupported profiles remain local. A locally reloaded room can respawn ordinary
  enemies; fresh teammate snapshots may remove enemies already defeated on their side. Snapshot
  reconciliation is best effort if damage is occurring at the same instant as recovery.
- Movement follows the player who is already driving the area's enemies while that player stays
  eligible, otherwise the lowest eligible player ID in the area. The menu has a separate **Share regular
  enemy movement** option; disabling damage/defeat sharing also disables movement. Stale targets expire
  after half a second. This aligns transforms without replicating complete AI/animation state or making
  the remote Link render copies into physical actors. Position correction can still interact with
  local physics and targeting. Broad profile coverage needs further gameplay testing.
- Catch-up preserves the local time/trial mode. It does not reconcile every story layer, available
  entrance, trial state or personal item required at the destination. Use teammates in ordinary areas.
- Progress options default on; the menu can disable progress or enemy sharing independently. Boss
  synchronization has no enable switch. All participants must use the same protocol 47 build; the host
  rejects other versions with `Update the mod: protocol mismatch`.

Rejoining with the same player ID starts fresh pose, enemy-damage and enemy-movement counters.
Receivers tag each connection locally, so a restarted counter is accepted and an older stream
cannot replace it. Map-held hits keep their original connection tag: equal sequence numbers
before and after a rejoin count as separate hits, while duplicates within a connection apply once.
This changes no wire format and keeps boss/miniboss exclusions in place.

For isolated native verification, `SST_RECOVERY_FILE=/absolute/path` accepts one local command file
containing `resync`, `reload`, or `peer <id>` and deletes it after reading. This exercises the same
mailbox as the menu. `SST_TRACE=1` records admitted native flag changes, enemy updates and reloads.
Game files, raw memory captures, saves and keys are never distributed with the source.


The Multiplayer tab reports the last measured host/relay round trip, time since the last packet,
and bytes waiting in the mod's send queue. Round trip uses matched heartbeat replies and resets
on every connection; this is not a separate measurement between every pair of players. Teammates
in boss encounters, events or native menus are identified beside the recovery controls.

Repeated incoming flag snapshots are coalesced by logical identity. If a burst still exceeds a
bounded progress or enemy-damage queue, the client drains old updates before requesting fresh
team state automatically. These requests are limited to one per second and wait for a stalled
outgoing connection to clear. The Multiplayer tab shows the number of these backlog refreshes
for the current connection. Recovery snapshots reconcile enemy health best effort; this does
not add host migration or persist a session cache after the host exits.

## Protocol history (31-45)

The sections below are history. Each records the protocol version that introduced a change and
the evidence gathered at the time; their "use protocol N" and "unverified" lines describe that
build, not the current one. Today every player needs the same protocol 47 build (46 made the enemy
movement owner sticky, 47 added the ENEMY_ANIM rate field). For current live and CPU evidence see
[COOP-REMAINING.md](../COOP-REMAINING.md).

Beedle's Life Medal and heart piece use original purchase flags 814/813 and exact
receipt/item pairs (protocol 31). Both wait while F002r shop actors are active. Returning
rebuilds sold-out stock; recipient currency remains personal. Completed receipts repair
without a repeated medal or heart grant. Pouch upgrades and extra-wallet purchases
use multi-bit shop counters and remain personal pending separate review.

Protocol 32 shares the three pouch shop upgrades and three extra wallets with ordered
purchase receipts 5362–5367. Original counters 707/708 prove completed prefixes and
repair missing live/saved capacity without another additive grant. New purchases
wait for missing predecessors or while inside F002r; the UI explains how to resync.
Pouch purchase proof combines with completed expansion containers and keeps the
eight-slot limit. Extra wallets use native 508 and its three-wallet cap, preserve
currency, and need no pouch space or unlock. Temporary inventories hold repairs.


Protocol 33 shares the unique Bug Medal through 5368/item 70 and the original acquired
flag 70. Storage/replay and legacy carried or completed container proof repair ownership
without a second medal. Duplicate medal containers complete without another insertion.
Bug Medal grants and missing stock repairs hold inside Beedle F002r. Net 71/Big Net 140
raw and typed rewards also hold there when base Net is missing. Leaving commits safe
rewards; returning rebuilds original shop stock. Pouch/map/temporary-mode guards apply.


Protocol 34 adds first-acquired shield receipts 5369–5378 for items 116–125, including
crafted tiers. Native acquired flags prevent replay after storage, break or spent
durability. A new first acquisition grants one shield at native starting durability;
repeat purchases, recipes, materials and base shields stay personal. Generic shield
containers keep independent opened receipts. Legacy carried and completed container
proof can repair ownership without adding or repairing a shield. Deliveries and missing
flag repairs hold inside Bazaar F004r until exit. No boss/miniboss sync is enabled.


Protocol 35 shares first acquired spare-ammo variants 128–136 with fixed receipts
5379–5387. Crafted tiers use the same first-acquisition rule; repeated recipes and
purchases remain personal. Empty bags prove prior ownership and are not refilled or
replaced by replay. New first acquisitions get their native starting amount; main
weapon ammo, materials and currency stay personal. Generic container receipts are
independent. Legacy empty-bag/container proof repairs acquired flags without insertion.
Ammo grants and missing-flag repair hold inside Bazaar F004r until exit. Boss/miniboss
sync remains off, and rewards use reliable TCP.


### Checked sword progression (protocol 36)

Sword tier order is Practice 10, Goddess 11, Goddess Longsword 12, Goddess White 9,
Master 13, True Master 14. Both hosts admit these typed rewards for container identities
below 4160. The native bridge validates one-bit definitions and class 3 descriptors,
then uses ITEM_SET_FLAG for the strongest of incoming, live, saved and retained proof.
Weaker receipts complete without adding lower ownership bits or downgrading equipment.
Temporary inventory blocks source announcement and delivery. Map/menu holds application.
Saved-only stronger proof survives native writeback until safe repair; opened sword
containers repair missing ownership. Pouch contents, non-sword item words, currency,
health and capacity are checked unchanged. No additional story/cutscene prerequisites
are synthesized. Sailcloth 15 and Harp 16 are not swords. The original Sparring Hall
Practice Sword receipt is 2/item 10; the reviewed catalogue now contains 125 identities.
Equipment is verified after area reload; use Resync and reload area if the visible sword
has not refreshed. Rewards/recovery use TCP.


Protocol 37 confirms the host's cached shared progress before native resync, reload or
catch-up. Use Multiplayer > Resync and reload area when stuck. Recovery waits for a
matching acknowledgement and drained progress/reward queues, then normal gameplay.
Full-pouch, shop and choice rewards stay queued. Close the map and return from temporary
inventory; bosses/trials remain local. If a request times out or the connection changes,
a late reply cannot reload you; request again when the connection is stable.
Validation: 24 new controlled native cases on Linux and Windows/Wine; Linux also repeats
137 earlier regressions (161 total). Full C, 38 relay tests, 21 mixed-platform network
cases, 50 patches and a six-minute four-player replay pass. Actual Windows hardware,
full natural campaign and separate-PC internet remain unverified. Everyone then needed
protocol 37. Evidence: build/verification/recovery37-batch/.


### Spawn-time enemy reconciliation (protocol 38)

The ENEMY layout is unchanged. Protocol 38 identified the updated runtime health policy;
all participants needed the same version. A newly tracked placed actor sends one
snapshot with zero damage. Same-area peers with strictly lower current health answer
with a fresh zero-damage snapshot. A retained same-visit defeat can answer even after
its native actor is gone. Equal/lower snapshots do not elicit answers; duplicate/old
sequence and connection-generation rejection remains. Concurrent damage still uses
its existing additive reconciliation, while snapshots can only lower health.

This repairs a snapshot that arrived before local actor discovery: the new actor's
announcement obtains current lower health from a peer that still knows it. It does
not queue an unbound old damage delta or reuse a prior actor instance. Map/event holds
keep FIFO and visit/instance binding, including retained-death probes without a live
actor. Area/load changes and sharing resets clear these records. The host forwards
these reliable TCP events only to matching team/stage/room/layer; enemy health is not
part of its persistent world cache. Native AI, targeting, animation and physics remain
local. Boss/miniboss profiles, boss arenas and Silent Realms stay excluded.


### Enemy sender history and initial health (protocol 39)

The ENEMY body is unchanged. Sender IDs are not bounded by the number of simultaneously
connected players. Each nonzero u16 ID has a seen bit, last sequence and last local
presence generation in fixed arrays. Lookup is constant-time; old streams are not
recycled merely because somebody left. Duplicate sequences, older generations and
wrapped sequence comparisons retain their previous rules. Native visit/reset clears
this history; outgoing sequence remains monotonic across visits. The ledger is 520 KiB
and belongs to static/heap SstEnemies state, not a Windows thread stack.

Runtime observe_live treats its first zero-health sample as provisional. That record
cannot announce or answer as a defeat, including during a general enemy announcement.
Incoming health events do not make the uncertain local baseline authoritative. Once
a positive native sample appears, it emits one ordinary zero-damage spawn snapshot and
can obtain fresh peer state. A later real zero is a normal confirmed defeat and remains
available after native deletion. Instance/visit changes restart this process. Explicit
trusted-baseline callers of observe retain their existing behavior. Initial already-dead
actors without a positive live baseline do not originate a defeat through observe_live.
Boss/miniboss and trial exclusions remain; native AI and animation remain local.


### Native missing-actor confirmation (protocol 40)

The ENEMY body stays unchanged. After normal discovery, the bridge reads the verified
8192-byte native defeat table while the entrance loader is idle. A track must have
been observed positive/non-provisional with its native bit clear in this same visit
and instance. If it is later absent and the native bit is set, it emits one ordinary
snapshot with health 0 and damage 0. Presence alone never confirms; disappearance alone
never confirms; an already-set bit on a new instance cannot reuse earlier evidence.
Zero-health records remain available for same-visit spawn reconciliation. A first
provisional zero cannot arm this proof, and new load/area/instance clears it. Existing
menu/event/offline/boss/trial gates apply. Tracker size remains 538704 bytes; no native
flag/health mutation or per-packet allocation is needed for this observation path.
Native AI/animation remain local.


### Permanent song ownership (protocol 41)

ITEM FLAG IDs 186–193 now allow set-only permanent song ownership. The wire format
does not change. Story flags do not grant these items, and no new CHEST pairs are
admitted. The native bridge validates word 11/bits 5–12, class 3 descriptors and native
methods, then calls the original item setter and checks other inventory/pouch/health
before repairing the saved ownership copy. Existing native guards defer this path
during unsafe gameplay and temporary inventory. A per-game 8-bit remembered proof
retains already observed ownership for safe repair. It cannot create an unearned
song or infer a complete song from the parts. Standard flag cache/replay and team
filtering apply. Full teaching routes remain
unverified; boss/miniboss sync stays off.


### Observed animation retention (protocol 42)

Observed idle/walk/run and supported finite sword poses now survive area loading,
reload and catch-up. The renderer stores its own origin-relative palette copies
under the existing 8 MiB/2048-sample limits. It reuses only verified matching geometry,
palette layout and supported native action/clip IDs. Loading pauses capture; new
capture settles first. Disabling remote characters, rebooting or restarting the
render clock clears the library; a changed native clip length invalidates its poses.
No new assets, equipment state or pose data are sent over the network. Unseen poses,
independent equipment/outfits and full campaign/internet verification remain unfinished.
Boss/miniboss sync stays off.


### Observed movement replay (protocol 43)

The existing POSE format now supports locally observed native sprint 189/action 3,
roll 42/action 12 and jump 44/45/action 16. Sprint loops; roll/jump phases remain finite.
Held airborne phase zero settles from three fresh source samples, without advancing
its phase. Wrong actions cannot borrow these poses. Geometry/layout gates, 8 MiB/
2048-sample limits, reload retention and explicit release remain. No new assets or
fields go over the wire. Equipment/outfits, multi-track aiming, unseen poses and full
campaign/internet validation remain unfinished. Boss sync is off.


### Verified rigid attachment fallback (protocol 44)

Certain rigid pieces can use a verified cached body joint when their exact pose is
missing. Links require same-frame matrix matches across three source ticks for
the particular native clip; conflicting observations invalidate them. Exact poses remain
preferred. Cached part/parent matrices must also agree at matching phases; any
conflicting cached relationship disables that link until explicit reset or changed
clip metadata clears it. Recognized geometry must also be near native Link in the gameplay camera
before co-op capture/replay. The 8 MiB/2048-sample retained cache stays bounded, with
about 256 KiB of fixed correlation scratch and 44 KiB of clip-specific link records. No new assets or fields go over
the wire. Unverified rigid pieces can be absent during independent body replay. This does not
finish hand variants, independent equipment/outfits, unseen
poses or campaign/internet validation. Boss sync stays off.


### Skinned body capture (protocol 45)

A skinned part can have a model origin outside native Link bounds while its bone
palette is still near Link. The source filter now accepts at least two finite,
nondegenerate nearby bone origins among the first eight matrices. Rigid-part
bounds stay unchanged. The controlled formerly incomplete roll phase has zero
additional skinned cache misses through reload and selective rigid eviction.
No new assets or pose fields are transmitted; 8 MiB/2048-sample caps remain.
Hand variants, independent equipment, other routes and full campaign/internet
validation remain unfinished. Boss sync stays off.

