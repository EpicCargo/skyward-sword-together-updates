# Co-op playthrough guide

Last reviewed 2026-12-15 against protocol 47 and [story-sync-policy.tsv](story-sync-policy.tsv).
This walks the main quest in order and says, per segment, what the team shares, what each player
does alone, and where to be careful. For install, joining and the general rules see
[playing.md](playing.md); for the technical detail see [world-sync.md](world-sync.md). The owner's
ordered test list for real sessions (including the open story checks below) is
[owner-session.md](owner-session.md).

**Read this first: nobody has played the mod start to finish yet.** All live testing used two
clients on one PC. Each segment ends with a **Checked** line:

- *live* = seen in a live two-client run on one PC. So far these runs set the step with a test
  command; nobody played the trial or dungeon itself;
- *code* = follows from the code and CPU tests, not seen in a live run;
- *open* = nobody knows yet. Treat it as a possible blocker and keep a save backup.

<!-- Sources: COOP-REMAINING.md header and priorities 1 and 7 (one PC only; campaign untested live);
docs/world-sync.md intro ("not verified support for a complete four-player playthrough"). -->

## Rules that hold for the whole game

- **Story progress is shared.** When one player finishes a story step, the others get it within
  seconds, once they are out of menus, dialogue, cutscenes, boss fights and Silent Realms. You do
  not see the teammate's cutscene. Teammates stay visible during your own cutscenes unless you
  turn on the opt-in hide option (owner decision, 2026-12-13). Doors and puzzles that only check
  progress when an area loads may need **ESC -> Multiplayer -> Resync and reload area**.
- **Key items are shared.** Swords (you keep your strongest tier), Sailcloth, Harp, the three
  tablets, songs, dungeon tools, traversal gear, small keys, dungeon maps, boss keys and
  chest heart pieces reach everyone. Dungeon keys, maps and boss keys arrive when you enter that
  dungeon.
- **Bosses and minibosses are yours.** Each player fights their own. Nothing is shared while you
  are in a boss room. Boss heart containers are not shared: you only get one from your own win.
- **Silent Realm trials are played alone, but count for the team.** Nothing is shared inside a
  trial. When one player finishes it, everyone gets the reward item and the completion.
- **Rupees, treasures, bottle contents, ammo and carried quest items are yours.** Chest rupees and
  materials stay with the opener.
- **Puzzles are only partly shared.** Permanent switches are; movable blocks and other resettable
  puzzle state are not. Expect to solve some rooms yourself.
- **Developer travel tools are for everyone.** Moon jump, Noclip and Teleport anywhere in
  ESC -> Developer need no switch (owner decision, 2026-12-13). A story step reached early with
  them is shared like any other, so it moves the whole team on.
- **Play the same campaign.** Start from saves at the same point, stay together for big story
  steps, and let whoever starts a multi-part quest step finish it.

<!-- Sources: docs/world-sync.md "Shared state" (story, equipment, scene switches, chests, dungeons,
Silent Realm completion), boss paragraph ("Each player completes their own bosses"), "Current
limits" (set-only sharing; resettable puzzle state not replicated; boss heart containers);
client/src/sst_world.c sst_world_flag_allowed (item flags 9-16, 177-179, songs 186-193);
client/src/sst_chest.c (collector-only items, sst_chest_trial_item); engine patch 0001 grant_trial
(receiver gets item and completion); docs/hosting.md ("saves from the same campaign"). -->

## 1. Skyloft: Knight Academy, Wing Ceremony, Goddess Sword

- Shared: the opening steps (meeting Zelda, the Loftwing rescue, Sparring Hall, landing with the
  Sailcloth), the Practice Sword chest, Sailcloth, Adventure Pouch and Goddess Sword.
- Yours: the cutscenes and tutorials, the ceremony flight itself if you are the one flying it.
- Risk: a teammate who is still in the opening when another player rescues the Loftwing gets
  those steps set mid-sequence. Safe way: everyone finishes the opening alone and joins after
  the Goddess Sword.
- Shared, held until your own Wing Ceremony (39): 36 (Fi and the Hero's Tunic; Skyloft and Sky
  layers after the sword). Only the statue scene after the sword pull sets it, and a teammate who
  received the Goddess Sword finds the pedestal empty. Without it Fi's talk that unlocks the jump
  off the Loftwing (198) never loads (world-sync "Layer-selecting flags audit").
- Checked: *code*. A fresh save joining a far-ahead team here is *open* (world-sync live check 1).

<!-- Sources: TSV 3, 23, 25, 27, 28, 29, 30, 36, 38, 40, 204; docs/world-sync.md "Checked sword
progression" (Practice Sword receipt 2/item 10), "Late joiner story application" check 1. -->

## 2. Faron Woods and Skyview Temple

- Shared: the Sealed Grounds and Faron intro steps, the gate to Faron Woods, every Kikwi found,
  the Slingshot, Skyview small keys, map, boss key and the Beetle, the Faron light pillar.
- Yours: the Skyview boss and its heart container.
- Risk: the steps after the boss (Skyview Spring, Machi's follow-up) are shared, the boss win is
  not. A player who never fought the boss may find the dungeon in its later state and miss the
  heart container; progress itself continues. Safe way: enter the boss room together and each
  finish your own fight before anyone leaves the dungeon.
- Checked: *code*. The skipped-boss case is *open* (world-sync "Skipped boss recipe").

<!-- Sources: TSV 46, 50-57, 87, 130, 137, 494, 52/69; docs/world-sync.md "Main quest walk" risk 5,
"Dungeons" row, "Dungeon tools" row; test_story_policy.py PATH_GATES and ENCOUNTER. -->

## 3. Eldin Volcano and Earth Temple

- Shared: the five key pieces (each dig counts once for everyone), the Digging Mitts, Bomb Bag,
  Earth Temple map and boss key, the Eldin light pillar.
- Yours: the Earth Temple boss and heart container; the first key-piece and door cutscenes.
- Note: "all key pieces collected" only lands for you once your own counter shows five. A spot a
  teammate dug still looks whole until you reload the area.
- Risk: same skipped-boss rule as Skyview.
- Checked: *code*.

<!-- Sources: docs/world-sync.md "Earth Temple key pieces" row, "Current limits" (key pieces), gate
120 in "Late joiner story application"; TSV 47, 120, 183. -->

## 4. Lanayru Desert, Mining Facility and Temple of Time

- Shared: the Mining Facility rising, its small keys, map, boss key, the Hook
  Beetle and Gust Bellows, and the Harp.
- Yours: the boss and heart container, and resettable puzzle state in your own game.
- Note: the Lanayru light pillar is not on the shared list. Everyone owns the Amber Tablet, so
  each player may have to place it themselves. That is a repeated step, not a blocker.
- Checked: *code*; the Lanayru pillar is *open*.

<!-- Sources: TSV 8, 92, 107, 129, 190, 731-733; docs/world-sync.md "Main quest walk" risk 6;
sst_world_flag_allowed (Harp 16, tablets 177-179). -->

## 5. Sealed Grounds, first Imprisoned, windmills and the Thunderhead

- Shared: the Ballad of the Goddess, Groose's arrival, Scrapper's repair, the propeller pickup,
  the windmill repair, the Light Tower and the Thunderhead opening.
- Yours: the Imprisoned fight.
- Risk (Gate of Time): the gate flags are known but not shared; see segment 7.
- Risk (propeller): if the player who had Scrapper pick up the propeller quits before the
  windmill is fixed, teammates have the "picked up" step without having done it. Whoever picks it
  up should fly it home and finish with Jakamar in the same sitting. Once anyone finishes the
  repair, 325 and 661 reach everyone, so the risk is only a collector who leaves for good first.
- Checked: *code*. With the opt-in hold `SST_QUEST_HOLD=324`, the flag order is *code*
  (`world_test`: the collector sends nothing before the repair, and after a teammate's own
  pickup and repair the returning collector ends repaired with nothing lost). Whether the pickup
  is still there for that teammate is *open* (the hold does not hold scene switches), so the hold
  is not recommended yet. With the default (hold off), whether Jakamar accepts a teammate who has
  324 but never did the pickup is *open*. Both halves are
  [recipe 2](world-sync.md#carried-quest-items-per-case). Gate of Time is *open*.

<!-- Sources: TSV 49, 140, 141, 194, 321-325, 661, 662; docs/world-sync.md "Gate of Time: what is
known", "Carried quest items: per case" (324) and live check 2. -->

## 6. Songs, Silent Realms and the three flames

Isle of Songs, then Faron trial -> Lake Floria -> Ancient Cistern, Lanayru trial -> Sand Sea ->
Sandship, Eldin trial -> Volcano Summit -> Fire Sanctuary.

- Shared: each song once one player learns it, each finished trial with its reward (Water
  Dragon's Scale, Clawshots, Fireshield Earrings), the Lake Floria steps, the sea chart, Skipper's
  quests and the Sandship appearing, dungeon keys, maps, boss keys, the Whip, Bow and Mogma Mitts,
  the water basin and frog steps, and each sword upgrade.
- Yours: the trial run (tears, Guardians and timer are local, and nothing reaches you until you
  leave it), every boss and heart container, the song and flame cutscenes.
- Note: only one player has to finish each trial. A teammate who received the completion can
  probably no longer enter it (inferred from the randomizer's re-entry patch: the game removes a
  finished trial's gate); nothing inside
  is needed. If you want to play it, go in before a teammate finishes.
- Sacred Water: the water is bottle content and personal, but the dragon only checks that she
  asked and that you carry it (code). A teammate whose partner left can scoop their own.
- Risk (water basin): Scrapper carries it for the player who collected it. That player should
  finish the escort and water the frog without quitting in between. If they leave, a teammate
  borrows the basin from the Water Dragon again (code; one live look left).
- If your sword looks like the old tier, reload the area.
- Checked: *code*. A trial reward reaching a teammate was seen *live* for the Hylia trial only
  (test command).
  Sacred Water and the basin hand-over are *code* (event flows, 2026-12-16): no lock, the
  basin is at worst borrowed again. The full song-teaching routes are *open*.

<!-- Sources: docs/world-sync.md "Silent Realm completion" row and trial paragraph, "Permanent song
ownership (protocol 41)" ("Full teaching routes remain unverified"), "Carried quest items: per
case" (64, 677) and live checks 3-4, "Checked sword progression"; docs/protocol.md "Silent Realm
completion receipts"; TSV 16-21, 64-66, 71-73, 187, 265-280, 583, 677; engine patch 0001
grant_trial; validation/windows-live-20261212.json story_gate_22. -->

## 7. Gate of Time, second Imprisoned and the True Master Sword

- Shared: the True Master Sword (sword tier and its story step) and the steps around Zelda in
  the past.
- Yours: raising the gate, the Imprisoned fight and walking through the gate.
- What is known: story 340 marks the gate raised, 341 opened. Playing the Ballad at the gate sets
  340 and 796, which starts the second Imprisoned fight; beating it sets 132 and the gate opens.
  None of these is shared yet. Sharing 340 alone could leave a teammate with a raised gate but no
  fight, so it must not be shared alone. Whether to share them together is undecided until the
  live check (queue item 25). `SST_SHARE_GATE=1` (off by default, every player sets it) is the
  prepared option that shares 340, 132 and 341 as one group; a receiver then skips that fight.
- Risk (pedestal): playing the Ballad at the gate also raises a Sealed Temple scene switch
  (most likely Sealed Grounds bit 21), and live scene switches are shared. If a teammate's harp
  pedestal reads that switch as done, the teammate cannot start their own raise. Nobody has
  checked this ([gate live check](world-sync.md#gate-of-time-what-is-known), first live-check list, step 4).
- What to do now: back up saves, and have each player play the Ballad at the gate in their own
  game, beat the Imprisoned and walk through. If a player cannot (for example the pedestal does
  nothing after a teammate raised their gate), stop, restore that player's backup and report it.
- Checked: *code*. Gate flags decoded from game data; the live check is *open*.

<!-- Sources: docs/world-sync.md "Main quest walk" risk 1 and "Gate of Time: what is known";
validation/windows-live-20261212.json build_317605a (pending item 25); TSV 349, 350. -->

## 8. Song of the Hero

- Shared: all three dragon parts and the finished song, the Tadtone quest start and its
  completion, the Life Tree steps.
- Yours: the Thunderhead boss and any Imprisoned fight, the Tadtone count, the Life Tree seedling and fruit, your items in
  the Bokoblin Base. Levias' first talk (200) and the soup delivery (368) are shared, but a
  teammate's copy lands only after you opened the Gate of Time and beat the second Imprisoned, and
  once the Fire Dragon's part or the finished song is known to you; until then you can meet Levias
  yourself. Without 200 the Thunder Dragon and the third Imprisoned never appear.
- Risk (Tadtones): the count is personal, the result is shared. If two players each collect some
  groups, it is possible that neither can reach the full count. **One player collects all of
  them**; the others wait. Once one player has them all, a teammate with fewer can still get the
  song part from the Water Dragon: she checks only the shared "all collected" flag (code).
- Risk (Life Tree): the seedling and fruit are personal items and the dig spot may be used up for
  everyone. **The player who digs the seedling also plants it, picks the fruit and takes it to
  the Thunder Dragon**, without quitting in between. Others should not dig. An optional guard,
  `SST_QUEST_HOLD=750,794` on every player, keeps the dig and the grown tree from reaching
  teammates until the dragon is healed; it is off by default and only for recipe 5.
- Risk (Bokoblin Base): while your items are taken away, a teammate's story steps are held and
  arrive when you have your gear back. This hold has not been seen live; to be careful, teammates
  wait with other big steps until you are out.
- Thunder Dragon's Lightning Round: its heart piece is per player. The Hylian Shield is covered by
  the shared first-shield reward; that route has not been seen live.
- Checked: *code*. With `SST_QUEST_HOLD=750,794` the flag order is *code* (`world_test`: nothing
  of the chain is sent before 21/462; then 21, 462, 750, 794 in that order). The Water Dragon
  deciding by 18, not the count, is *code* (static, decompilation and flow). Tadtones split
  between players, the Life Tree hand-over (dig spot and fruit) and the Bokoblin Base hold are
  *open*.

<!-- Sources: docs/world-sync.md "Main quest walk" risks 2 and 4, "Tadtones recipe", "Carried quest
items: per case" (750/794) and live check 5; TSV 16, 18, 19, 21, 80, 81, 170, 200 and 368 (shared, held), 369,
462, 511 (local), 512, 750, 794; "Protocol 34" shield receipts (items 116-125); docs/beedle-purchases.md (Hylian Shield 125,
receipt 5378). -->

## 9. Hylia's trial, Sky Keep and the Triforce

- Shared: the Hylia trial completion with the Stone of Trials, Sky Keep appearing, Sky Keep's
  small keys and map (through chests), the room-visit markers, the three Triforce pieces and the
  finished Triforce.
- Yours: the trial run, the minibosses, moving the rooms, and Sky Keep's doors and switches
  (its scene table is not shared, since 2026-12-16, so a teammate's room layout cannot open
  doors in yours). Open your own locked doors with the keys you receive.
- Note: after one player finishes the trial, everyone receives the Stone of Trials, and Sky Keep
  opens for each player once they hold it. That is by design (owner decision, 2026-12-13).
- Checked: the Stone reaching a teammate, and Sky Keep not opening for a team without it:
  *live* (test command). The check on the receiving player's side is *code*. Six of seven
  room-entry steps reached a teammate *live*; one (696, the Fire Sanctuary room) did not arrive in
  that run. The sharing policy treats 696 exactly like the other six (`world_test`). D003_x is
  Sky Keep (Fire Sanctuary itself is D201/D201_1); 696 is Sky Keep's Fire Sanctuary-themed room,
  paired with D003_2 "Power Room" by elimination (warps into the other six rooms account for
  694/695/697/698/699/701, which reached the guest in all eight live runs; 696 never did). `storydump defs` shows 696 is a plain bit (word
  37, bit 2). The negative result is a test artefact, not proof: warp 255 (D003_2 layer 0 entrance
  0) spawns Link at y=-2500 with no floor, and he falls into the void and respawns in a loop for
  the whole step (host log y -2500 to -23000, action 16/55/20; screenshot shows free fall), so he
  never stood in the room. What sets 696 in normal play is still unconfirmed (no game data was
  read for this); it only marks a visited room. The Triforce pieces and the room-moving puzzle with two players are *open*.

<!-- Sources: docs/world-sync.md gate 22 in "Late joiner story application", "Later-game story
policy audit" (17/728-730, 694-701, 420 need live checks; live result 694-701 with 696 missing);
validation/windows-live-20261211.json story_skykeep; validation/windows-live-20261212.json
story_gate_22; client/src/sst_chest.c sst_chest_key_table (table 20). -->

## 10. The ending

- Shared: 484 (by name the Goddess Statue falling onto the Sealed Grounds after the Triforce)
  and 798 (the talk with Groose after Zelda is taken). Both come before the gate. They reach a
  teammate wherever they are, also mid-dungeon; by name they only change the Sealed Grounds and
  the Sealed Temple, not dungeons.
- Yours: Zelda's awakening and capture in the Sealed Temple, the gate (132/340/341 are local
  unless `SST_SHARE_GATE=1`), Hylia's Realm, Ghirahim, Demise, the ending and the credits.
  By name, none of the 360 shared story IDs is an ending step (342/345, below, are the temple state
  after Sky Keep, before the gate). Hylia's Realm (F403), the
  lowered statue (F406) and Demise's arena (B400) are boss areas: scene switches set there are
  dropped, catch-up and reload refuse them, and story flags are not read there. After B400 the
  boss latch keeps this until the host is out of cutscenes with Link free to move again (code;
  not seen live), so the ending scenes are covered too. A shared ID set in a boss area would
  still be sent after that; by name there is none.
- Shared, held until the gate (engine 0144): 342 moves the Sealed Temple to its last layer (7,
  Groose present, side door to the statue map) and 345 is "Ghirahim attacks the Sealed Temple after
  Sky Keep". Static evidence (2026-12-16): one event sets both, in F407 (the temple cutscene
  stage), room 0 EVNT 2 and 3 (story 345/342). In the stages read (F000, F400-F407, D003_0-8),
  the only exits into F407 layer 14 follow the 484 statue scenes (F000 room 0 EVNT 28, F401 room 1
  EVNT 15, F406 room 1 EVNT 1). So 342
  rises at the end of one cutscene chain after the third Triforce piece: statue falls (484), then
  Ghirahim's attack (345/342), then the temple, where the Groose talk (798) follows on layer 7. It is
  not the Groose talk, and the F402 layer 6 objects have no event trigger for the attack scene.
  The randomizer blanks story_flag2 of exactly those two F407 entries ("Sky Keep CS remove
  Storyflag"), so story_flag2 is set too, as 796 is beside 340.
- A finished save (completion mark, Hero Mode) is per player: the mod never copies save files,
  only shared story flags, the item list, scene switches and reward receipts.
- Risk (real, static): a teammate who gets 17, 728-730 and 484 by sharing never plays that chain,
  so before 0144 they never got 342: their temple stayed on layer 4-6 (6 with 133: Zelda's crystal, Impa),
  Hylia's Temple (F404) on layer 1 instead of 2, and the statue map and Horde scene need 342.
  Holding 484/798 until 342 is set locally would wait forever, since the chain cannot start once
  17 has arrived. Fix: 342 and 345 travel like 484/798, and a teammate's copy is written only once
  341 (gate opened) is set in the receiver's own save, so a player who has not reached the gate
  keeps layers 2-4 (harp, closed gate, strike). Waiting for 133 (third Imprisoned) instead would
  also keep that fight; owner call, not done. Not seen live. A held copy lives in session memory;
  after a restart it comes back with the host's or relay's catch-up, so a pre-gate receiver needs
  a teammate (or the relay cache) with 342 when they open the gate. Released on the tick 341 is
  set, so their first trip to Hylia's Temple loads layer 2, not 1 (F404 LYSE 342→2, 341→1); the
  only F404 EVNT story flag is 350 (shared), so nothing required is lost as far as read
  statically.
- Note: **Sync and catch up** to a teammate in the past Temple of Hylia (F404) is allowed and
  loads their layer. Do not catch up to someone who is further ahead in this segment.
- Checked: *code* for the list above. Nothing in this segment has been seen in a live run.

Live check (copies of saves, `SST_TRACE=1`, debug data on for `storyflag` and `storydump`):

1. Where 342 rises, one client, normal play from a save before the third Triforce piece:
   `storydump` after the third piece, after the statue scene, on entering the Sealed Temple and
   after the capture scene. Note the step at which 342 (and 345) first appear.
2. Quick, one client: a save with the gate open in your own game (132, 341) but before Sky
   Keep. `storyflag 17 1`, `728 1`, `729 1`, `730 1`, `484 1`, `798 1`, then warp to the Sealed
   Temple (F402 room 2). Note `game selected story layer N`. Expected from the static read: no
   capture scene (it plays in F407, after the statue scene) and layer 4-6. Then `storyflag 342 1`
   and `345 1`, reload: pass if the layer is 7, Groose stands there and the gate leads to the
   past (Hylia's Temple layer 2). Record any difference.
3. Two clients: the receiver is inside a dungeon before Sky Keep. The host takes the third
   Triforce piece and talks to Groose. Pass: the receiver logs `applied kind=0 id=` 17, 728-730,
   484 and 798, and never 132, 340 or 341; 342 and 345 only if their own gate is open (341),
   otherwise `story 342 held until the gate is open (341)`; their dungeon still works.
4. The host plays the gate, the fights and the credits, then leaves the session before loading
   its finished file again (a fresh Hero Mode file in the session is the segment 1 late-joiner
   case). Pass: from entering B400 to the title the host logs no `sent kind=2` (story flags
   have no send line), the receiver no `applied kind=0` and no `received kind=2`; catch-up shows "Boss fight" while
   the host is in F403 or B400; at the receiver's next title screen its file has no completion
   mark.
5. The receiver finishes on their own: Sealed Temple (layer 7 after `applied kind=0 id=342`),
   gate, fights, credits and their own finished save. Fail at any step: restore the receiver's
   backup and report the layer and the step.

<!-- Sources: TSV 484, 798 (342, 345 have no row); client/src/sst_world.c
sst_world_flag_allowed (bitmap only), sst_world_boss_stage (B*, F403, F406),
sst_world_catchup_request_allowed; engine runtime/hle/sst_world.c logical_flags (story walk
skipped in boss areas), boss_latch, tables (encounter rises absorbed), valid_stage and reload (teammate
layer); docs/world-sync.md "Static data read 2026-12-14" (F402 LYSE 342->7, EVNT #9 345/342,
F401 EVNT 484) and the 342 rerun (Groose on layer 7); scripts/tests/test_story_policy.py
ENDGAME_PAIR; client/tests/world_test.c "Endgame temple pair"; engine 0144 (342/345 wait for local
341). Setter of 342: https://github.com/lepelog/skywardsword-tools at 3567e74 (StageHD F407, F406,
F401, F000 and F402 room.bzs EVNT/SCEN/LAY, stage.bzs LYSE, read in a scratch folder, nothing
copied), https://github.com/ssrando/ssrando at 6ccbac7 (patches.yaml F407 "Sky Keep CS remove
Storyflag", EVNT 2/3 story_flag2), https://github.com/zeldaret/ss at e11b51b
(include/d/flag/storyflag_map.h 342 "Set after beating Sky Keep ...", 345; EVNT layout in
include/d/d_bzs_types.h; d_a_obj_door.cpp isLeavingSealedTempleSideDoorPostSkyKeep reads 342). -->

## Side content that stays per player

- Heart pieces without a shared reward: Pumm's harp job at the Lumpy Pumpkin and the Thunder
  Dragon's Lightning Round. Play these yourself. Chest heart pieces, the five lying in the world,
  Beedle's and Batreaux's are shared.
- Pumm and Kina's job chain: each player works through it in order.
- Gratitude Crystal rewards: the crystals reach everyone, but each quest's own choices (Cawlin's
  letter, Parrow's bottle) are yours. A reward that needs a free pouch slot waits until you have
  one.
- Beedle's insect cage: if the player holding the cage leaves for good, teammates may be unable
  to finish that quest. The holder should hand it to Beedle. An optional guard exists for this:
  start every player's game with `SST_QUEST_HOLD=476`. It is off by default and only `476` is
  recommended; the other values can make main-quest steps worse.

<!-- Sources: docs/world-sync.md "Later-game story policy audit" local table, "The held flags",
"NPC Gratitude Crystal packs" row, "Carried quest items: per case" and the SST_QUEST_HOLD
paragraph; TSV 292-296, 476, 477, 511, 688. -->

## If something is stuck

1. **ESC -> Multiplayer -> Resync and reload area.**
2. **Sync and catch up** next to a teammate who is in an ordinary area.
3. If a step is done for you but the world does not match, restore the save backup made before
   the session (launcher: "Restore a save backup") and report it; see
   [playing.md](playing.md#reporting-a-bug).

## Open before a full playthrough

Review of 2026-12-15. Category **b** needs a live check, **c** an owner decision. Nothing here
can be closed from the tree alone. "Block" means a player could be stuck; "repeat" means a step
is played twice or a per-player reward may be lost.

| Segment | Open item | Cat. | Impact | Recipe |
| --- | --- | --- | --- | --- |
| 1 | Fresh save joining a far-ahead team | b | block? | CPU 2026-12-16 (`joiner_deadlock_test`, [deadlock audit](world-sync.md#late-joiner-story-application-audit-2026-12-11)): full burst from a team past Fire Sanctuary, past Sky Keep or finished, default, `SST_SHARE_GATE=1` and `SST_QUEST_HOLD=all`; every hold releases and the receiver's ceremony, first dive, gate raise, Imprisoned 2, gate and ending stay playable by the LYSE rows. Fixed: 36 never landed after 17/22 (no ceremony on Skyloft 6-9), so the receiver could not dive; it now lands once 17/22 is set here. Left for live: [Late joiner](world-sync.md#late-joiner-story-application-audit-2026-12-11) check 1, plus the test's assumptions: a 17 receiver gets 36, the Sky on layer 2 and Fi's dive talk (198) without its ceremony; flying needs only 27; the Ballad pedestal raises the gate for a receiver of 141; trial grant, key pieces and 477 reach a late joiner |
| 2, 3, 4, 6 | Skipped boss, later dungeon layer | b | heart container | [Skipped boss recipe](world-sync.md#carried-quest-items-per-case) (owner session E1) |
| 4 | Lanayru light pillar (48 unconfirmed) | b | repeat | `storyflag 48 1` on a save without the pillar ([risk 6](world-sync.md#main-quest-walk-risks)). Live queue 26 (2026-12-15): the guest applies 48; F300_1 then reloads on layer 1 instead of 0 and Link arrives by sailcloth from the sky (pillar landing) instead of at the save statue, so 48 acts as the opened pillar. Left: a receiver who never opened it lands from the sky without repeating the step (hand check) |
| 5 | Propeller: hold off (Jakamar with 324 only), then hold on (pickup still there) | b | block? | [Carried quest items](world-sync.md#carried-quest-items-per-case) recipe 2, both halves (E4) |
| 5, 7, 10 | Gate of Time: raise, fight, open for each player | b, then c | block? | [Gate live check](world-sync.md#gate-of-time-what-is-known) first live-check list, steps 1-4 (E3); then the owner picks: keep local or `SST_SHARE_GATE=1` |
| 7 | Teammate's harp pedestal after a shared raise switch | b | block? | Gate live check, first live-check list, step 4 |
| 6 | Water basin escort | b | repeat | Static 2026-12-16 ([quest flows](world-sync.md#carried-quest-items-per-case)): a receiver has 677 but not the carry flag 186, a state vanilla reaches; the dragon lends the basin again. Left: recipe 3 (a) and (b), the re-borrow (E4). |
| 6 | Sacred Water hand-over | b | none | Static 2026-12-16: the dragon reads 64 and the pouch only, the scoop is not story-gated. Left: one look, recipe 4 (E4). |
| 6 | Entering a trial a teammate already finished | b | none | Inferred 2026-12-16 from ssrando's re-entry patch: vanilla removes a finished trial's gate (probably by 206-209, granted to all). Save copy; host finishes the Faron trial, joiner (gets `[sst-trial] granted`) goes to the gate. Pass: gate gone or inert, no hang; the completion and Scale are there. |
| 6 | Full song-teaching routes | b | repeat | In normal play, each receiving player notes whether the song's teaching scene plays once, is skipped, or hangs ([song ownership](world-sync.md#permanent-song-ownership-protocol-41)). |
| 8 | Tadtones split between players | b | block? | [Tadtones recipe](world-sync.md#carried-quest-items-per-case) (E2); until then one collector |
| 8 | Life Tree seedling and fruit | b | block? | Recipe 5 (E4), one run with expected lines; hold `750,794` if it fails; the most serious carried item |
| 8 | Bokoblin Base hold | b | block? | [Risk 2](world-sync.md#main-quest-walk-risks) |
| 8 | Soup for the rainbow island after the song arrived; Levias' first talk (200) | b | fixed, live check left | Static 2026-12-16 ([quest flows](world-sync.md#carried-quest-items-per-case)): 200 picks the Thunder Dragon (F302) and Imprisoned 3 (F401) layers and the Water Dragon's song talk, and is set only by Levias' first talk, unreachable after 19/369. Fix: 200 and 368 shared; 200 lands once 341 and 132 are set locally and 19 or 369 is known, 368 after 200 (world_test "Levias pair", engine 0146). Left: the world-sync live check (receiver with 341/132 gets 200/368 when 19 arrives; no Bilocyte, Pumm normal, Thunder Dragon and Imprisoned 3 present). |
| 8 | Hylian Shield via the Lightning Round | b | side | Host finishes it; joiner logs the shield receipt and keeps its own heart piece (511 local). |
| 9 | 696 (Fire Sanctuary room marker) | b | none | Partly done (live queue 27, 2026-12-15): `storydump defs` lists 696 as a plain bit (word 37 bit 2); a dev-warp into D003_2 plus a walk does not set it. Left: find what sets it in normal play (walking in from the Sky Keep map, not a warp). |
| 9 | Triforce pieces and moving rooms with two players | b | block? | Code audit 2026-12-16: the layout is save array `skykeep_puzzle[9]`, never copied; the panel's door scene flags (table 20) are no longer shared (`check_sky_keep_scene_local`). Recipe, `SST_TRACE=1`, save copies, both in Sky Keep with the map: (1) A slides two rooms. Pass: A logs no `sent kind=2 ... table=20` line and B no `received` or `applied` line with `table=20`; B opens the panel, its layout is unchanged, and every door B walks through matches B's layout. (2) B stands in a room other than the piece's; A takes a piece. Pass: B logs `applied kind=0` for 728, 729 or 730 and item 95/96/97 with no hang, B's panel shows the piece's colour, B can still slide rooms and leave the room it stands in. (3) B then enters the room of that piece. Note whether the piece is still there (a second pickup cutscene) or gone; either is safe if B can leave. (4) After A's third piece B logs 17; B leaves Sky Keep and reaches the ending sequence. Fail: any door into void, a stuck panel, or a room B cannot exit. |
| 9 | 696 (Sky Keep Fire Sanctuary room marker) | b | none | Plain bit (word 37 bit 2), shared like 694-701. Likely set like its six siblings, on entering Sky Keep's Fire Sanctuary-themed room (D003_2 by elimination); unconfirmed. The earlier "warp does not set it" result is void: warp 255 (e0) drops Link into a fall/void loop and he never lands (live queue 27 and all eight `story_skykeep` runs). Recipe (untested): Sky Keep save, `warp 256` (D003_2 L0 e1; try 257-259 if he falls again) or walk in through the door from a neighbouring room, stand 5 s, `storydump`; pass = 696 in the set list and `applied kind=0 id=696` on the teammate. |
| 9 | Triforce pieces and moving rooms with two players | b | block? | Two players in Sky Keep: A moves rooms, B checks its own layout still works; each piece: B logs `applied kind=0` for 728/729/730, then 17, and can still reach the ending. |
| 10 | Ending and credits for each player | b | block? | [Segment 10 live check](#10-the-ending) steps 1-5. Code audit 2026-12-16: by name no ending step is shared. 342 (Sealed Temple layer 7) is set with 345 by the F407 scene the 484 statue scene exits into (static: F407 EVNT 2/3, the randomizer strips exactly that 342), so a receiver of 17/484/798 never set it; now shared and held until the receiver's own 341 (engine 0144; static, not seen live). Watch: `applied kind=0` for 17/728-730/484/798, and 342/345 once 341 is set (else the `held until the gate is open` line), `game selected story layer 7` after, no completion mark before the receiver's own credits. |
| Side | Beedle's cage; Pumm 292/294 | b | side | Recipe 1; [held flags](world-sync.md#the-held-flags) |
| All | Two PCs, 3-4 players, cutscenes, prop events, reconnect, re-host, Linux | b | various | [COOP-REMAINING.md](../COOP-REMAINING.md) priorities 1, 2, 3, 5, 6, 7, 7a, 7c, 7d, 7f, 7g, 8 |
| All | Save binding default; signing the update feed | c | - | [COOP-REMAINING.md](../COOP-REMAINING.md) 7a, 7d |
