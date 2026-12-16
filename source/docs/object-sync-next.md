# Object sync: throws, breaking, contention and room changes

Last reviewed 2026-12-13. Current status: COOP-REMAINING item 4.

This note covers the CPU-side object lifecycle added on top of the existing
CARRY/PLACE prop stream, and lists exactly what the engine bridge still has to
read or write natively before any of it shows up in game. Engine patch 0062
wires the parts that need no new native offsets into the prop bridge (see
"Wiring status" below). Throw, break and contested pickup have since run live
(patches 0077 to 0083, noted below).

## What the client code now does

All of this lives in `client/src/sst_props.{h,c}`, `sst_net.c` and `sst_host.c`.

- **Lifecycle phases**: `SST_PROP_THROW` (an in-flight sample with velocity),
  `SST_PROP_BREAK` (destroyed), `SST_PROP_DROP` (the holder left the area while
  holding it) and the host-only `SST_PROP_REVOKE` (this lift lost arbitration).
  They travel only in the optional reliable message 0x36. The legacy 0x32/0x34
  codecs still accept only CARRY/PLACE, so an old host or peer never sees them.
- **Receiver state** (`sst_props_update`): only the current holder can throw or
  drop the object. Nobody can lift it, throw it or break it while it is in the
  air. A BREAK is a tombstone for that area load. It survives the breaker
  leaving, being forgotten or being retired from the roster. Only a new
  `sst_props_begin` (a reload) clears it. A THROW stream goes stale 1.5 s after
  its last sample, or 4 s after the throw started. `sst_props_get` still returns
  only CARRY/PLACE, so the current bridge behaves exactly as before.
  `sst_props_get_any` returns every phase.
- **Host arbitration** (`SstPropArbiter`, embedded in the host): there is one
  holder per team, area and key. A fresh holder keeps the object. A lower-ID
  CARRY that arrives within 250 ms of the acquisition takes it over, which is
  the same lowest-ID rule receivers already apply. Every losing CARRY or THROW
  is suppressed, so other players see only the winner, and the loser gets a
  REVOKE from sender 0, resent at most every 250 ms. A PLACE, DROP or BREAK
  from someone who isn't the holder is suppressed while the object is held. The
  host remembers each key's settled PLACE or BREAK and sends it (sender 0) to
  anyone who arrives in the area. A holder's SCENE change or disconnect
  releases its holds at once. Everything for an area is forgotten when nobody
  is left there, because native objects respawn on reload. The arbiter is
  bounded (128 keys). When it is full it lets events through untracked, which
  falls back to the old receiver rule.
- **Sender ledger** (`SstPropLocal`): `sst_prop_local_outgoing` must approve
  each own event. After a REVOKE it blocks the loser's CARRY/THROW until the
  native release. It also blocks the loser's PLACE/DROP/BREAK, so the loser
  can't move or destroy the winner's object, and that block ends the revoked
  acquisition. `sst_prop_local_revoke` returns true once per acquisition. A
  stale REVOKE for an earlier acquisition is ignored.
  `sst_prop_local_leave` creates one DROP per object still held or in the air
  in the old area.
- **Transport**: `sst_net_send_prop_event` puts THROW under the 30/s carry
  allowance and DROP/BREAK under the 16/s placement allowance.
  `sst_net_poll_prop_events` is a separate queue, so `sst_net_poll_props`
  never yields the new phases. A DROP or BREAK that has arrived survives its
  sender's later SCENE, LEAVE or JOIN. Peers can't send REVOKE or PLACE on
  0x36, and the host can't send THROW or DROP on it.

## Bridge wiring (game thread, existing prop callback)

1. Pass every own event through `sst_prop_local_outgoing` before sending it.
   CARRY/PLACE still go out with `sst_net_send_prop`, and THROW/BREAK/DROP with
   `sst_net_send_prop_event`.
2. Before `sst_net_send_scene` for a different area, call
   `sst_prop_local_leave` and send each DROP. On disconnect or return to title,
   call it with `next = NULL` only to clear the ledger. Refresh `pose_tick` and `origin` from the current local pose first:
   the host rejects a DROP whose tick is more than 45 ticks from the latest
   POSE.
3. After `sst_props_begin`, and before the next roster refresh, drain
   `sst_net_poll_prop_events`:
   - `REVOKE` goes to `sst_prop_local_revoke(&local, e, sst_net_my_id())`. On
     true, release natively (hook 4).
   - A sender-0 `PLACE` or `BREAK` goes to `sst_props_snapshot`.
   - Everything else goes to `sst_props_update(state, e->from, e->presence_generation, e, now)`.
4. Present with `sst_props_get_any`: THROW goes to hook 2, BREAK to hook 3 and
   DROP to the existing rest restoration. Today's expiry path already does the
   DROP case: `pose = b->rest.pose; parked = true`.

### Wiring status (patch 0062, `sst_prop_bridge.h`)

All of it sits behind the existing props-sharing setting and the online check.

- Step 1 is wired. `prop_send` asks the ledger before its local `sst_props_update`,
  so a revoked CARRY reaches neither the wire nor local state. A refused putdown
  PLACE also clears `local_placed`, because the ledger forgets the acquisition
  after refusing once and the periodic re-announcement would otherwise send it.
  If the local state update fails, the ledger is rolled back, so it never
  records an event that wasn't sent. The ledger is bound to the transport
  generation.
- Step 2 is wired. The render thread's SCENE change calls
  `sst_game_set_scene_leave`'s callback right before `sst_net_send_scene`. The
  game thread also calls `sst_prop_local_leave` as soon as `prop_tick`, an
  actor callback or `prop_send` sees a different area, and whichever runs first
  sends the DROPs. Each DROP gets the current `sst_game_pose_tick()`. Its origin
  and matrix stay those of the last held sample, because the new pose is in the
  new room's coordinates. A DROP that transport refuses (it has already
  announced the new area) is counted, not retried.
- Step 3 is wired. Events drain after discovery and before the roster refresh.
  A DROP or BREAK is usually followed at once by its sender's SCENE, and the
  refreshed roster would otherwise retire the sender before its last event
  lands. A queued legacy CARRY older than an accepted DROP then loses to the
  sequence watermark. Events also drain while paused (state and ledger only),
  so a host snapshot that arrives during an entry cutscene is kept. To allow
  that, `sst_props_begin` now runs before the pause branch. Two windows remain.
  An actor callback's own roster refresh (`prop_callback_context`) can still
  retire a sender between ticks. A peer event on the first tick in a new area
  arrives before that area has a roster.
- Step 4 is wired for PLACE, DROP and BREAK through one `prop_target` view, which
  the execute decision and the presentation guard share. A guard flag replaces
  the old `from != 0` test, so sender-0 snapshots present. DROP and BREAK never
  present the holder's in-hand matrix. They reuse the rest restoration when
  this actor was showing a remote carry. Otherwise native simulation resumes.
  THROW is treated as absent, as in the legacy view.
- REVOKE on the local holder (patches 0082/0083, on by default,
  `SST_PROP_REVOKE_PUTDOWN=0` disables it): the loser's next object callback calls
  the event put-down command at main+0xa15318. Verified live on 2026-12-09 through
  a 300 ms delayed relay: the loser went carry 64, put-down 66, then idle, and each
  view showed one pot. It runs `setActionPutDown` (main+0xa5ea68,
  action 0x42), and the object enters its gentle Put state, never a throw or a
  break. The instant drop at main+0xa192e8 was found too but isn't used. With
  it disabled, the loser still holds the object locally (log
  `[sst-prop] revoke ... kept in hand locally`). The ledger refuses the revoked loser's PLACE, DROP and BREAK,
  so its copy can't move or delete the winner's object on other clients.
- BREAK is done (patches 0078/0079). The thrower sends BREAK when a released
  object's actor disappears within 4 s (of its last movement since 0120), and the receiver deletes its copy once
  with the native delete request. The tombstone blocks later lifts. Verified
  live: a thrown pot that shatters removes the guest's copy.
- Counters live in `sst_prop_lifecycle_stats`. The `[sst-props]` trace line is
  unchanged.
- Fixtures: `tests/prop_bridge_lifecycle_test.c`, modes 1 to 11, and
  `tests/prop_bridge_carry_events_test.c`, modes 1 to 14 (see the audit below), and
  `tests/prop_bridge_bigobject_test.c`, modes 1 to 9 (big pots and barrels, below).

## Carry endings other than a put-down (audit 2026-12-12, engine 0109)

Every path was checked on three sides: the carrier's ledger, the host arbiter and the observers'
bridge. Fixtures: `tests/prop_bridge_carry_events_test.c` (actual bridge, modes 1 to 14) and
`client/tests/carry_events_test.c` (ledger, host and receivers together).

| Path | What ends the carry for peers | Status |
|---|---|---|
| Loading zone, warp, save-statue or sky transition | DROP before SCENE; the host also releases on SCENE | Covered; a warp ran live on 2026-12-11 |
| Same-area respawn or reload (void-out, Continue) | DROP before SCENE. New in 0109: the game thread sends it too if it sees the new player instance first | CPU |
| Defeat | DROP on the tick health reaches 0 (0092) | Live 2026-12-11 |
| Natural release in play (bomb blast, knockback, ledge grab, water) | The same PLACE, THROW or BREAK as a put-down or throw, from the actor callback | CPU; needs a live check that each of these really releases the object |
| Cutscene/event, item pouch, map, pause | Nothing is sent. Peers park the object when the last CARRY is 1.5 s old; the host hold goes stale at the same time | Expiry only, by design: a DROP on pause entry would flicker the object on every short menu |
| Pause ends, still holding | CARRY resumes. If a teammate lifted the parked object meanwhile and the resumed carrier's CARRY reaches the host (it has the lower ID), the host revokes it and it puts the object down natively. With the higher ID its own state refuses the CARRY, so no REVOKE comes. **Fixed in 0132:** the bridge then yields the claim itself (`sst_prop_local_yield`) and runs the same native put-down a REVOKE does, once; its put-down PLACE is not sent (`SST_PROP_REVOKE_PUTDOWN=0` keeps the object in hand, as for REVOKE). **0134:** only a claim older than the refused sample yields, so a fresh lift while a teammate's THROW is in flight is just refused and starts after the flight, as before 0132; a teammate's BREAK during the pause also yields, and the BREAK then deletes the put-down copy. **Review 7:** a fresh lift of an object a lower-ID teammate is carrying right now yields again (put-down, as in 0132; 0134 had left it in hand with nothing sent) | CPU (pause fixture modes 8-11, `prop_contention_test.c`); the put-down itself needs a live check |
| Object released or gone during a pause | PLACE (or BREAK if the actor is gone) on the first tick after the pause | CPU |
| Event ends in another area | Exactly one DROP, from the paused tick or the render thread | CPU |
| Boss/trial latch or a failed discovery while holding | **Fixed in 0109.** These wipe the bindings but not the ledger, so a release inside the window was never announced. After the next complete discovery the ledger hands each held key back to its actor (`prop_reclaim`): the CARRY continues or the release goes out. If the actor is gone, one DROP. If a teammate owns the object by then, the old claim ends silently. A claim its actor still follows is never ended this way, so a contested lift keeps waiting for the host's REVOKE (lifecycle mode 11) | CPU |
| Thrower disconnects, leaves or stalls mid-flight | **Fixed in 0109.** Observers used to leave the object at its last flight sample. A THROW now keeps the pre-lift floor, so a DROP, a roster exit or stream expiry parks it there, which is also what the host tells late arrivals. PLACE and BREAK endings are unchanged | CPU; needs a live check |
| Carrier disconnects while holding | The host releases; observers retire the sender and park | Live 2026-12-10 |

Live check 2026-12-16 (build 4d9ab67, relay, item 31 `throw_quit_relay`): the throw-and-quit
park works. The host presented 17 flight frames and parked the hall pot (parked 10 to 11, no
BREAK, carried flat, shots show the pot back in the cluster) in the status line stamped at host
frame 24509, while the harness check `host-parks-pot-after-quit` starts its window at the guest
exit frame minus 60 mapped onto host frames (24515), so it measured delta 0 and failed. The
`owner=` field of `[sst-props]` is the last presented sender (`last_owner`), a diagnostic that is
never reset when that sender leaves, so `owner=2` after the quit is expected. No client change:
the check should start its window at the throw (for example the exit offset minus 240, as
`host-presented-flight` does with minus 180), since the THROW stream ends with the guest exit and
counter rows are stamped with the preceding `[sst] frame=` line, up to about 60 frames early.

A BREAK sent as the breaker dies or enters an event used to be refused (only DROP skipped the
health and event checks) and was never retried, so teammates kept a ghost object at rest. BREAK
now skips those two checks as DROP does, on the host (`prop_eligible`), the relay
(`propEligible`) and receivers (`prop_source_current` in `sst_net.c`). Boss flag, area, freshness
and pose-tick checks still apply, THROW stays fully gated, and the arbiter still refuses a BREAK
for an object someone else holds. No protocol change.

Known limits, left as they are:

- A paused carrier yields only when a teammate's CARRY or THROW is the active hold in its own
  state at resume (higher ID), or the object is broken. If that teammate has paused too (its stream is stale), the
  resumed carrier's CARRY is accepted and it holds the object again, like any stale takeover.
- A paused carrier with the lower ID that resumes within 250 ms of a teammate's lift wins the
  ordinary contest rule and the teammate is revoked.
- When a held actor is gone after a pause, the bridge can't tell a break from an event that
  consumed the object and sends BREAK. After a binding wipe it sends DROP, because nothing was observed.

## Big pots and barrels (audit 2026-12-13, engine 0120)

Every prop_bridge fixture already runs each case for the small pot (0x1f0), the big pot (0x1f1)
and the normal barrel (0x209): remote carry, PLACE, DROP, BREAK, host snapshots, REVOKE and its
native put-down, pause, binding wipe, room change, reload, defeat and disconnect. The host
arbiter and receiver rules are profile-blind (`client/tests/prop_contention_test.c` and
`carry_events_test.c` run small/big/barrel). What was not covered, now in
`tests/prop_bridge_bigobject_test.c`:

| Mode | Case | Result |
|---|---|---|
| 1 | Quest barrels: params `(p >> 6) & 3 < 2` (hall chore barrels, ffffff30) or native type byte +0x1367 nonzero | Never bound, nothing sent, no BREAK when they vanish |
| 2 | Carrier throws or rolls: THROW samples at the carry cadence with velocity x30, then one PLACE where it settles | Was untested; passes |
| 3 | Thrown object shatters: one BREAK at the last flight sample | Was untested; passes |
| 4 | Barrel still rolling after 2 s | **Fixed in 0120.** THROW stopped at 2 s and became 500 ms PLACE jumps, and a break more than 4 s after the release was never sent, so peers kept a stray barrel. THROW now runs while it moves, up to 3.5 s (receivers drop a THROW stream at 4 s), and the BREAK window counts from the last movement (for at most 10 s after the release) |
| 5 | Flight sample outside the THROW envelope (over 3000 units from the thrower, or faster than 3000 units/s) | **Fixed in 0120.** Nothing was sent until the window ended; PLACE takes over on the next tick |
| 6 | Released object unloaded, not broken (gone from the tree last seen over 3000 units from Link: rolled out of range) | **Fixed in 0123.** The 0120 BREAK window (up to 14 s after the release) announced it as BREAK and it vanished for teammates; it now sends one resting PLACE at its last observed pose. A held object, or a released one that vanishes near Link (including a same-area cull within 3000 units), still sends BREAK. The 3000-unit bound is not measured live yet |
| 7 | Released pot breaks near where it was thrown while Link is suddenly far away (void-out or respawn inside the 4 s window) | **Fixed in 0128.** 0123 measured only from Link's current position and sent a resting PLACE, leaving a ghost for teammates. The object must now also be over 3000 units from where Link released it; otherwise BREAK |
| 8 | Out-of-range release whose resting PLACE is refused (invalid last pose, ledger or state refusal) | **Fixed in 0128.** Nothing was sent; it now falls back to BREAK |
| 9 | Host revoked the acquisition just before the released object unloads out of range | Test only (review5). The ledger refuses the resting PLACE and, because 0128 restores the ledger on that refusal, the fallback BREAK too: nothing is sent, the winner's object is neither moved nor destroyed |

Remote carry pose: big pots and barrels report the unsupported pose context (their lift is not
clip 431). `sst_remote.c` `carrying()` accepts any carry context when the source and the drawn
pose agree (`client/tests/remote_frame_test.c`). The object is drawn in hand only while the
carrier's streamed skeleton draws the body. Without it, the replay fallback has no big-carry
pose. It draws neutral idle (arms down) and the object stays parked on the floor. That is
deliberate, so it never floats in front of lowered arms.

Not provable on CPU: the THROW velocity field (+0x1e8) and the REVOKE put-down (main+0xa15318)
were seen live on small pots only, and the big pot's and barrel's native break and roll speeds
are unmeasured.

## Big pot and barrel live checklist

Two players, props sharing on, both with the same build. Watch the other screen for each step.
`SST_TRACE=1` logs `[sst-prop] throw/break sent/revoke` lines on the carrier.

1. **Find them.** Normal barrel: Academy hall, layer 2 (warp 3402, near 3392 -3090). Big pots:
   Academy room 6 (warp 3516, near 3251 -4300, never reached by the harness), or any BigTubo you
   can reach. The hall barrels on other layers are chore barrels and must NOT sync (step 9).
2. **Lift.** Player A lifts a big pot. B sees A's arms go up and the pot in A's hands within
   about 0.2 s, and the pot follows A while walking. If B sees arms down and the pot on the floor,
   note it: A's skeleton stream was not drawing.
3. **Put down.** A puts it down (ZR in button controls). B sees it at the same spot. B lifts it
   next and A sees it in B's hands.
4. **Throw.** A throws the big pot (hold the right stick down and click it in, R3). B sees it fly
   and land or shatter at the same place. If it shatters, it is gone on both screens, and only A
   gets any drops. Nobody can lift a shattered pot again until the room reloads.
5. **Barrel, same again.** Steps 2 to 4 with the barrel. For a roll, use the opposite stick tilt
   (up) with R3 or the game's motion controls; the roll input is not verified yet. A long roll
   should look smooth on B for about 3.5 s; after that B may see small jumps until it stops.
   If it breaks against a wall, B's copy disappears too.
6. **Contested lift.** A and B press A on the same big pot at the same moment. Exactly one of you
   holds it; the other puts it down at once. Each screen shows one pot. Try it twice with the
   roles swapped.
7. **Room change.** A carries the barrel through a loading zone. On B it goes back to its spot
   at once. When A comes back, the barrel is where B sees it. Also try a warp and a save-statue
   or sky transition while carrying.
8. **Death and disconnect.** A carries a big pot and is defeated: B sees the pot back on the floor
   straight away. A carries it and quits the game (or pulls the network): B sees it back on the
   floor within about 1.5 s. A throws it and quits mid-flight: B sees it back at its starting spot.
9. **Quest barrels.** Lift a hall chore barrel on layer 0/1 (the Academy chore). B sees A's arms
   up but the barrel stays where it was on B's screen. That is expected: those barrels stay local.
10. **Menus.** A carries the big pot and opens the pause menu for 3 s: B sees it parked on the
    floor, and in A's hands again when A closes the menu.

Report for any failure: step number, who carried, what each screen showed, and the log lines
from both players.

## Native reads and writes still needed

Status 2026-12-12: hooks 1 and 2 are done for small pots (THROW streaming, 0077, seen live), hook 3
is done (0078/0079, seen live) and hook 4 is done (0082/0083 put-down, seen live). The text below
is the original list; what is still open is named in each item and under "Live acceptance".

1. **Throw detection (sender).** The bridge has to tell a throw apart from a
   putdown when the held object is released. Patch 0023 reads the actor state
   at `actor+0x368` (0 = Wait, 3 = unlinked release). The state value(s) for
   "thrown, airborne" still have to be observed for 0x1f0, 0x1f1 and normal
   0x209. While that state lasts, send THROW at the carry cadence with the
   actor's world matrix, position and **world velocity**. The velocity offset
   is still unknown; it is probably the same field the putdown path already
   clears. Velocity units on the wire are world units per second, so convert
   from per-frame if the native field is per frame.
2. **Flight presentation (receiver).** Apply THROW samples in world space, not
   relative to the hand: use the sample's matrix with its position replaced by
   `sst_prop_flight_position(sample, now, gravity, pos)`. The native gravity
   constant for these actors is still needed; until it's known, pass 0 for
   linear extrapolation over at most 100 ms. Native physics must not move the
   actor while it is presented, exactly as for CARRY.
3. **Break detection (sender) and application (receiver).** Done in 0078/0079
   (release-then-disappear detection, native delete request on receivers); see
   the live notes below. Original requirements: the sender needs a
   hook on the actor's break/destroy path for a bound reviewed key, so it can
   send BREAK. That has to be told apart from deletion by a room unload, a
   reload or bridge teardown. The receiver needs a native break that
   **spawns no drops**. Item drops stay collector-only and the pickup sync
   already covers dynamic drops by source token. It must also set no flags.
   Plain deletion is enough for a sender-0 BREAK snapshot, which has no effect.
   Still needed: the break routine's entry point, a way to suppress its drop
   table, and whether 0x1f1 and 0x209 share it.
4. **Revoked loser release (sender).** When a REVOKE is approved, the local
   player has to let go of the object on the game thread, without breaking or
   throwing it. The ledger then blocks the resulting native PLACE. Candidates:
   the player's damage-induced drop, or a forced transition out of the lift
   action while the carried-object getter (already read by the pose context
   code) is non-null. After the release, the object must stop being "native
   locally held" so the bridge presents the winner's CARRY. Still needed: the
   routine, its arguments and confirmation that it doesn't run the object's
   break.
5. **Landing (sender).** When a thrown object comes to rest unbroken, send an
   ordinary PLACE with its settled matrix. The existing `sst_prop_rest_observe`
   settle detector should do this once the state value from hook 1 is known.
6. **Room change (sender).** No native write is needed: the carrier's room
   unloads natively. Only the DROP from wiring step 2 is required. Whether a
   carried object goes through a loading zone (and is deleted or kept) has not
   been observed in SSHD. If the game keeps it in Link's hands across an area
   change under the same player instance (a seamless room boundary, or scene
   globals that switch before teardown), the old DROP is still sent and the
   bridge (engine 0136; 0137 keeps up to eight such records, so a later carry
   does not re-expose an earlier pot, and records only an object bound in the
   area being left, so a pot lifted just before a late-observed change still
   syncs in its own room) keeps that actor unbound in every other area, so it is
   never streamed under a new area's key; back in hand in its lifting area it
   binds as an ordinary carry (`tests/prop_bridge_loading_zone_test.c`; the
   held actor's room byte across a boundary is not observed yet).

## Live acceptance still pending

- Large pot (0x1f1) and normal barrel (0x209): native hand pickup, putdown and
  throw on both a warm and a cold observer. Observers never drew these in the
  carrier's hands until the client fix in `sst_remote.c` `carrying()` (the gate
  required the small-pot lift clip 431). After the fix the guest drew the
  Academy hall layer 2 barrel (warp 3402, place 3392 -3090) overhead in the
  host's hands (`barrel_carry_presented` in
  `validation/windows-skel59-live-20261209.json`). Still pending: barrel
  put-down/throw on observers, and any big pot (none reachable by the harness). The owner's
  playtest steps are in "Big pot and barrel live checklist" above.
- Throw and break on small pots: seen live (0077 to 0079, see the throw notes
  below). Still open: throws of barrels and big pots, and that drops from a
  break appear only for the breaker.
- Simultaneous A-press in the other ID order (one order verified live, see
  REVOKE above).
- Walking through a loading zone while carrying: observers restore the object
  at once, a late arrival gets the settled snapshot, and the carrier finds the
  object consistent with everyone else when it comes back. A warp while
  carrying ran live on 2026-12-11 (DROP sent before the area change); a walked
  loading zone has not.
- Old-peer mix: a props58/items59 host with new clients, and a new host with
  old clients. Neither disconnects anyone. Old clients ignore 0x36 and keep the
  previous lowest-ID behavior.

## Throw input findings (2026-12-09, live trace patch 0065 + static analysis)

- Throw/roll is player action 65, set in the item-use check (f_a5a290, 0xa5b1f0). Two gates must pass in
  the same tick: the swing trigger (bit 7 of player+0x63f1, read by f_a6be84 for the Pro Controller kind)
  and the carry tilt (f32 player+0x6534: >0.7 allows a throw, <0.3 a roll).
- Live: the right stick drives the tilt, inverted. Holding RSTICK_DOWN takes it to 1.00 (throw side) and
  RSTICK_UP to 0.00 (roll side), moving 0.1 to 0.2 per sample. It settles back to 0.50 at neutral. The carry
  anim is 0x1af (throw allowed) for the hall pot.
- Live: the trigger byte stayed 0x00 for every tried input while carrying: holds, a down flick after 2-4
  neutral frames, and left/right flicks right after a down hold. A/ZR put the object down (action 66).
  The writer of player+0x63f1 is still unknown. Next step: find it (or trace the byte during a sword flick,
  which does trigger attacks) before scripting throws.
- Thrown objects: the release state is at actor+0x358 (not 0x368; 1 = carried, 4 = released/unlinked) and
  the world velocity is the vec3 at actor+0x1e8 (units per frame), both from static analysis of the 0x1f0
  code. They are still to be confirmed live.
- Live (patch 0067 `throwpoke`): forcing bit 7 of player+0x63f1 while the tilt is 1.00 does not produce
  action 65. The trace shows trig=0x80 with tilt=1.00 for ~10 samples and the player stays in action 67.
  The game evidently rebuilds the trigger from its own gesture state before the check (no static writer
  exists, so it is likely a bulk copy), so the poke can't simulate a throw. Scripted throw tests need
  the gesture source first. Throws by real players are unaffected; receivers present the release through the
  existing DROP/PLACE rest path until THROW presentation (hook 2) exists.
- Live (patch 0072, recompiler site patch at main+0xa6be84): with throwpoke armed and tilt 1.00 the forced
  swing check is never called while carrying, so the throw branch (main+0xa5ab10 -> 0xa5b174) is not
  reached at all with scripted stick input. It is entered from main+0xa5a944/0xa5a974 after a vtable+0x158
  check (main+0xa5a934) whose input condition is still unknown. Next: trace which input makes vtable+0x158
  return 0 while carrying, or confirm the throw input in a human playtest and record it here.
- Live (patch 0071 gesture trace, L held + RSTICK flicks while carrying): the bytes at player+0x63f0, 0x63f4,
  0x63f8 and 0x63fc toggle 0x04 (one slot at a time, per flick), never bit 7 of 0x63f1, and no throw
  happens. Static analysis says the carry branch (a5a918 -> a5b174) runs every carrying frame and that
  0x638e == 3 (written at a5b164) is required by the A put-down that works, so f_a6be84 is reached and keeps
  returning 0. The 0x04 slots are the best lead for the button-mode gesture encoding.
- Note: recompiler site patches (tools/patches.py, e.g. 0072's THROW_GESTURE_SITE) only take effect in a game
  library generated by a skygen built from the patched tools. Installed runtimes ship a frozen skygen and a
  fixed GAMELIB_ID, so 0072 is inert until a release rebuilds skygen and bumps the id. The live "never called"
  result for 0072 says nothing about the game; the swing check likely does run every carrying frame.
- RESOLVED path for scripted throws (patch 0076): tools/patches.py PATCHES only ever applied to Link's
  Awakening (gen.py `is_las`); Skyward Sword now has `SKY_PATCHES`, applied to the SSHD main module. A
  private test game library built from the current tools (build/coop-skel59-20261208/tools/build-test-gamelib.py,
  loaded via LARECOMP_GAME_LIB, never touching the shared game folder) contains the 0072 throw site.
- Live (2026-12-09, run windows-pair-20261209T140348): with throwpoke + RSTICK_DOWN the host performed
  action 65 (throw/roll, tilt 1.0 path) and returned to idle. The bridge sent PLACE (phase 2) events, and the
  guest saw the pot leave the host, travel across the floor and come to rest. On the host it left view the
  same way. Throw/roll sync of a small pot is therefore visible to peers through the existing release path.
  THROW-phase in-flight samples (hook 2) are still not sent; the receiver shows the settled path, not
  a frame-exact arc.
- Live (patch 0077, run windows-pair-20261209T~1420, private test game library): the host threw the pot
  (action 65) and streamed THROW samples (speed ~28 units/frame). The pot shattered against the hall door
  on the host. The guest received the THROW samples (sequence 419-420), presented them, and ended with the
  same three pots left by the barrels as the host, with no stray copy. BREAK is still not sent explicitly
  (item 3); here the receiver's copy, driven along the same path, broke natively too.
- Patch 0078: when a released/thrown object's actor disappears within 4 s of the release, the thrower sends
  BREAK (last own pose). Receivers delete their copy once with the native deleteRequest (the same call
  used for opened chests and defeated enemies), and the BREAK tombstone blocks later lifts. Lifecycle
  fixture modes 8 and 9 now assert one delete request instead of the old floor restoration.
- Live (patches 0078/0079, throw_break scenario): the host threw the pot point-blank into the front door;
  it shattered, the host sent BREAK (`[sst-prop] break sent id=119`), and the guest logged `break id=119
  from=1: deleting the local copy`. The guest's hall shows the remaining pots and no stray copy.
- Live gesture trace (private test library, log-only site patches at main+0xa17aa8 sword gate and
  main+0xa6be84 carry check): during real button-mode sword attacks (action 109) the gate sees control kind
  11 at player+0x6404 and only the direction slots 0x63f0/4/8/c = 0x02, never bit 7 of 0x63f1/0x63f9. So
  button-mode attacks don't use that bit, and while carrying the check at a6be84 never sees a set byte
  under any tried flick combination. The button-mode throw is decided by a different routine that consumes
  the direction slots (0x02 sword / 0x04 carry). Real players throw with the game's own controls; the
  harness forces throws through throwpoke to exercise the sync, which is verified (flight, settle, BREAK).
- Live (big scenario, 2026-12-09): the host lifts, carries and puts down a Knight Academy hall Barrel
  (actions 63 -> 64 -> 67 -> 66). The hall barrels are p1=ffffff30/ffffff70, i.e. (params >> 6) & 3 < 2:
  quest barrels (the academy chore), which the adapter excludes on purpose, so no updates are sent. The
  guest sees the host's lifting pose without the barrel. The hall BigTubo at (3011, -3470) could not be
  reached by test placement (the player stops at z = -3288), so big-pot carry still needs a reachable big
  pot elsewhere.
- The hall's three BigTubo (layer 0: (2568,-4631), (2664,-4654), (3011,-3470)) sit beyond a wall at z ~ -3300.
  Test placement sweeps stop there from every approach tried, so big-pot carry needs a playtest or a
  reachable big pot elsewhere. Small pots, throws, breaks and quest-barrel exclusion are verified.
- The old skybarrel scenario was wrong: the Skyloft (F000 r0) barrels at (8765,-3717,-4833) exist only in
  layer 10. The harness now reaches a syncable normal barrel in the Academy hall on layer 2 (warp 3402,
  place 3392 -3090), and possibly big pots in Academy room 6 (warp 3516, place 3251 -4300, unverified).
- Live (2026-12-09, hall barrel, layer 2): the host lifted the barrel; the guest saw the host's arms up but
  the barrel stayed on the floor. Cause: the remote carry gate in `sst_remote.c` `carrying()` required the
  small-pot lift clip 431, so big pots and barrels (context UNSUPPORTED) were never drawn in hand. Fixed:
  any native carry context qualifies when the drawn and source contexts agree. Re-checked live after
  the fix (CI 48473774033, 937c327): the guest showed the barrel in the host's hands. Big pots are still
  unverified.
- Patch 0084 (trace only): logs the swing-check control mode byte (main+0x193235c) and player+0x6395. The
  throw check reads bit 7 of player+0x63f1 only in control modes 8/9, or 6 plus a flag; otherwise it reads
  player+0x6395 & 0xf. That explains why button-mode carries never saw bit 7.

## Throw input sweep (2026-12-10, patch 0084 trace)

Harness scenario `throwsweep` lifted the hall pot and tried, 90 frames apart: right-stick flicks (2 and 8
frames up, 2 frames down/left/right), B, X, Y, R, ZR, L, ZL plus a flick and running plus a flick. No throw
(action 65) happened. (The 0084 trace read the control mode byte from a wrong address, 0x710193235c;
patch 0086 reads main+0x193235c = 0x700193235c, so its 'mode=0' is void.) `player+0x6395` stayed 0. The mode
byte is latched from the controller object's style byte (+0x84) only when it is 6, 8 or 9; otherwise the swing
check takes the motion path. While carrying, flicks set direction bits 0x01-0x10 in
`player+0x63f1` (never bit 7). One button around R/ZR put the pot down (action 66). The real button-mode throw
input still needs a human playtest; the trace lines `[sst-throw] ... b6395= mode=` will show what it sets.

Patch 0086 rerun (2026-12-10, `throwsweep2`: held/diagonal/reversed right-stick gestures, ZL+flick, ZR+flick):
the control mode byte is **8** (button controls), so the swing check returns bit 7 of `player+0x63f1`. No
gesture set bit 7 (only direction bits 0x01-0x10), so no throw. ZR while carrying puts the object down
(action 66). The button-mode throw exists but its trigger is still unknown; a human throw with
`SST_THROW_TRACE=1` (on in the harness launcher) will show it.

**Answer (2026-12-10, verified live, no test patches):** in button controls (mode 8) a carried object is thrown by
**holding the right stick down and clicking it in (R3)**. The player update main+0xab7cf4 builds player+0x63f0 from a
16-entry controller mask table (main+0x139bb84): 0x63f1 bit 0x80 is the R3 press edge (Npad bit 5), bit 0x40 is L3.
The swing check main+0xa6be84 needs that 0x80 trigger while the right-stick tilt (player+0x6534) is past 0.75. Live
trace: tilt=1.00, buttons 0x20, trig=0x80, then action 65 on the next tick. R3 alone (no tilt) or L3 does not throw.
The `throwl3` harness scenario reproduces it.

**Carry display under lag (2026-12-10).** Through an 80 +- 20 ms relay the receiver shows the pot in the carrier's hands
0.1-0.2 s after the lift starts (8-12 refused samples). This is deliberate: `sst_remote_carry_displayed` only authorizes
the in-hand pose once the carrier's avatar is drawn in a carry context, so the pot never floats in front of an avatar
whose arms are still down. Until then the pot keeps its native floor pose.

