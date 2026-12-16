# Playing Skyward Sword Together

A short guide for first-time players. SST is a co-op prototype: each player runs their own copy of
Skyward Sword HD with their own save, and the mod shares progress, rewards and enemies between up to
four players. It has not been tested in a full playthrough or between separate PCs over the
internet yet (see [Known limits](#known-limits-and-untested-areas)).

<!-- Sources: docs/world-sync.md (intro: "Each player keeps their own save and game simulation";
"not verified support for a complete four-player playthrough"); docs/hosting.md ("Each player keeps
their own save"); COOP-REMAINING.md priority 1 ("A real two-PC internet session has not been run yet"). -->

## Install and update

1. Extract the whole `SST-Launcher-Windows.zip` once and open **SST Update and Play.exe**.
   On Linux, extract `SST-Launcher-Linux.zip` and open `Start SST.sh` (needs Python 3). First
   setup on Linux also needs `clang` (for example `sudo apt install clang`) and the Python modules
   capstone 5.0.9, unicorn 2.1.4 and lz4 4.4.5. If they are missing, the launcher prints the
   one-time command that installs them into a `gen-python` folder next to the launcher (Debian and
   Ubuntu also need `sudo apt install python3-venv` for it). Linux first
   setup has not been tried on a real game folder yet.
2. Under **Game folder & settings**, choose your **Prepared game folder** (see
   [The game folder](#the-game-folder)) and a **Save and settings folder**. Game files are never
   downloaded or included. To keep older SST saves, choose the existing SST folder that holds
   `skyrecomp.ini` and `save/`. If the folder is wrong, the launcher says what is wrong right under it.
3. Press **Update & Play**. The first run builds the game code in the SST window, which can take
   tens of minutes. Fewer compiler jobs (**First-time setup speed**) use less memory. Later starts
   reuse it.
4. Later, **Update & Play** fetches the newest build. **Play without updating** works when the
   update server is offline. **Go back to previous version** (under **Game folder & settings**)
   returns to the previous build; it never restores or deletes saves.

### The game folder

SST needs your own copy of Skyward Sword HD version 1.0.0 (without updates). The folder you choose
must contain exactly these two things side by side:

- an `exefs` folder with the files `main`, `sdk`, `subsdk0` and `subsdk1` inside it (copy the whole
  folder; first setup builds the game code from all four);
- a file named `romfs.bin` (the packed romfs as one file, not a `romfs` folder).

Choose that folder itself, not the `exefs` folder and not the folder above it. The launcher does
not accept an `.nsp` or `.xci` file or an extracted `romfs` folder in its place. SST does not
provide or download game files, and it includes no tools or instructions for dumping your copy:
prepare the folder from your own copy of the game with your own tools. (The SkyRecomp upstream
repository, which described this step, has been offline since 2026-12-10.) A path copied with
Explorer's Copy as path can be pasted as it is, quotes included. First setup writes the game
code library (`skygame.dll` on Windows, `skygame.so` on Linux) into this folder.

### If the first start fails

The launcher says what went wrong in one sentence. The usual causes:

- **Not allowed to write here:** SST is in Program Files, a read-only folder, or still inside the
  ZIP. Move the whole SST folder to a short folder you own, such as `C:\Games\SST`.
- **Path too long for Windows:** the update would need paths over 260 characters. Move SST to a
  short folder. The launcher checks this before it downloads anything.
- **OneDrive:** a launcher inside OneDrive says so on start. OneDrive can lock or offload files
  while it syncs; pause it or move SST outside OneDrive.
- **Another program is using a file / quarantined:** antivirus is scanning or removed an SST file.
  The launcher retries short locks. Otherwise add the SST folder as an antivirus exclusion and
  press **Update & Play** to repair.
- **Game folder:** the message names the fix, for example "one folder deeper", "you chose the
  exefs folder" or "copy the whole exefs folder". The folder must hold `exefs` (with `main`, `sdk`,
  `subsdk0`, `subsdk1`) and `romfs.bin`.
- **The update server could not be reached:** no internet, or a firewall, proxy or antivirus web
  filter blocks GitHub. **Update & Play** still starts the build you already have; updating waits
  until the connection works.
- **Closed right away / Windows component missing:** install the Microsoft Visual C++ 2015-2022
  Redistributable (x64), pending Windows updates and a current graphics driver.

Everyone must run the same build. A different build is refused with
`Update the mod: protocol mismatch (you N, host M)`.

In the game, set **Settings -> Video -> Frame rate -> 60 FPS** on every PC. 120 FPS is not
validated for co-op.

<!-- Sources: launcher/README.txt ("Players" section: ZIP names, Python 3 on Linux, game files never
included, existing folder with skyrecomp.ini and save/, compiler jobs, rollback never alters saves,
"Play installed build is available when the channel is offline", renamed "Play without updating" in the launcher, 60 FPS);
launcher/build_bundle.py (SST-Launcher-Windows.zip, SST-Launcher-Linux.zip, "SST Update and Play.exe",
"Start SST.sh"); launcher/sst_launcher.py line ~683-689 (button labels "Update & Play",
"Play without updating", "Game folder & settings", "Save and settings folder", "Go back to previous version",
text "Going back changes the SST version only. It never restores or deletes your saves.");
client/src/sst_host.c:399 (protocol mismatch text); docs/hosting.md (60 FPS, 120 FPS not validated). -->

## Ways to play together

Close the game before starting a session from the launcher.

**Room code (easiest).** The host clicks **Host & Play** and shares the six-character code (for
example `K7QM3X`). Friends type it into **Room code from a friend** and click **Join & Play**.
If the room server cannot be reached, the launcher says so and nothing starts; check the internet
connection or play by address instead. No router setup is needed. Keep the
launcher running while you play. A room ends when the host leaves or after 6 hours; then the host
makes a new one. **Leave room** ends the online connection; the game can continue offline.
**Close launcher** also closes the room (it asks first while a room is open).

**Recent sessions** (a fold-out section). The launcher lists the last 8 room codes you joined and direct hosts that
passed **Test connection**, with how long ago. **Join again** rejoins a room code (codes older than
6 hours have expired); **Use again** fills in a direct address. **Forget** and **Clear list** remove
entries. Only the code or address and the time are kept, in the launcher settings: no names, Room,
Team or passwords.

**Direct host or join (in game).** Open **ESC -> Multiplayer**. Everyone enters a name; Room and
Team must match the host exactly (case-sensitive; a blank Room is the same as `public`).
The host presses **Host game** (default port 7623). Friends type the host's address, such as
`192.168.1.50:7623`, into **Host address** and press **Join game**. On a LAN use the host's LAN address; over the
internet the host must forward ports or use a VPN such as Tailscale. Before joining, a friend can
enter the host's address, room name and team name under **Connect by address** in the launcher and click **Test
connection**: it runs the bundled network checker (with the UDP check) and shows its PASS/FAIL lines
and hint. It works while the game is running.

**Host controls.** The in-game host sees a player list in **ESC -> Multiplayer**. **Remove**
disconnects a player; the host refuses that player (same name and team) for 3 minutes. **Lock
session to new players** refuses newcomers; players already in can still reconnect. A standalone
relay has no host controls.

**Relay.** A standalone relay (`node server/relay.js`) can run on any reachable PC. Everyone uses
**Join game** with the relay's address. It is mainly for development and compatibility.

After connecting, load your own saves and go to the same area to see each other. If the host
disconnects, the session ends; guests can reconnect while the host is still running.

<!-- Sources: docs/hosting.md sections "Launcher room codes" (Host & Play, Join & Play, six-character
code, no router setup, 6 hours), main steps 1-5 (name, Room/Team match, blank Room = public, Host game,
port 7623, example address, LAN/VPN/forwarding, load your own saves), "Disconnecting the host ends the
session", "Optional standalone relay"; launcher/README.txt (close the game first, leave the launcher
running, Leave room ends that online connection while the game can continue offline);
engine/runtime/ui/multiplayer_tab.mm:69-90 (field and button labels; restored from engine-patches);
engine-patches/0108 and 0116 (Remove, Lock session to new players, tooltips);
client/src/sst_host.h SST_HOST_KICK_HOLD_MS 180000; docs/protocol.md Rules (relay has no host controls). -->

### Where are my teammates?

The **Players** table in the Multiplayer tab lists each teammate with:

- **Area**: the place name, for example `Knight Academy, Skyloft`. Hover it for the raw stage and
  room. An area missing from the catalogue shows as `F001r room 200`.
- **Here, N m away** under the area when they are in the same room as you. Distances are rough
  (about 100 game units per metre).
- **Status**: `Playing`, `Carrying an object`, `In a cutscene or menu`, `Boss fight`,
  `Silent Realm trial`, `Defeated`, `No updates (reconnecting or loading)`, `In another area`,
  `Not in game`, or `Your link is reconnecting` when your own connection is down.

Live status is only known for teammates in your room: the game sends movement only within an area.
For a teammate elsewhere you see their area and `In another area` (or `Boss fight` /
`Silent Realm trial` when the area is a boss arena or trial). A cutscene and an open map or inventory look the same
to teammates. `No updates` means no movement for 3 seconds from someone in your room: their link
dropped and has not timed out yet, they are reconnecting, or they are loading. A teammate who
fully disconnects leaves the list and a notice says so. The host's own player list uses the same
area names.

<!-- Sources: client/src/sst_teammate.c (status rules, 3 s silence, 100 units/m),
client/src/sst_destinations.c sst_destination_area_name (room-zone names), engine-patches/0111
(Players table Area/Status columns, host list), docs/protocol.md equip_flags bits 6/7 and
area-scoped pose streaming. -->

## Ports to forward (direct host or relay only)

- **TCP 7623: required.** Joining, progress, rewards and damage use TCP.
- **UDP 7623: optional.** It only makes movement smoother. If UDP is blocked, movement falls back
  to TCP automatically.

Room codes need no forwarding. The mod does not open router ports for you. See
[hosting.md](hosting.md) for the full checklist, the network checker and what each error means.

<!-- Sources: docs/hosting.md "First internet session checklist" ("TCP 7623 is required", "UDP 7623 is
optional and only smooths movement"), main section ("falls back to TCP", "Story progress, rewards,
damage and recovery always use TCP", "does not open router ports automatically"), "Launcher room codes"
("No router setup is needed"). -->

## Up to four players

A session holds four players at most (the host plus three guests). A fifth player sees
`Session full (4 players)` and keeps retrying until a slot frees. In the launcher, a full room says
`This room is full (the host plus 3 guests).`

<!-- Sources: docs/hosting.md (intro "up to three friends", "Session full (4 players)" row, launcher
table "This room is full (the host plus 3 guests)."); client/src/sst_host.c:433 ("Session full (4
players)"); client/src/sst_host.h:11 (SST_COOP_PLAYERS 4); COOP-REMAINING.md priority 7c (host, relay
and room worker all cap at 4). -->

## What is shared and what stays yours

Each player keeps their own save. The mod copies certain things between games; everything else
stays local. Each kind of sharing can be switched off in **ESC -> Multiplayer**.

| Thing | What happens |
| --- | --- |
| Story progress | 358 reviewed story flags are shared. 37 flags tied to rewards travel only with that reward, so each player still gets their own. 12 are never shared: Pumm/Kina quest steps (292, 293, 294, 296, 368, 688), the free diving-game try (399), the Thunder Dragon heart piece (511), Mallara's 20 rupees (581), and menu settings or counters (840, 846, 1087). Boss completion is never shared. |
| Story progress | 355 reviewed story flags are shared. 37 flags tied to rewards travel only with that reward, so each player still gets their own. 12 are never shared: Pumm/Kina quest steps (292, 293, 294, 296, 688), Levias' soup delivery (368), the free diving-game try (399), the Thunder Dragon heart piece (511), Mallara's 20 rupees (581), and menu settings or counters (840, 846, 1087). Boss completion is never shared. |
| Joining late | A fresh save joining a further-along team receives every shared story flag at once, when it is safe to apply them. Use saves from the same campaign. |
| Chests and rewards | Supported rewards reach everyone: heart pieces, small keys, dungeon maps, boss keys, most tools and traversal items, medals, pouch upgrades, Gratitude Crystals and NPC crystal rewards. A chest never pays twice. Dungeon items arrive when you enter that dungeon. Rupees and materials from chests stay with the player who opened it; teammates only see it as opened. Boss heart containers and unsupported chests stay personal. |
| Pickups | Supported items lying in the world (rupees, hearts, arrows, bombs, materials and similar) go only to the player who picks them up and disappear for teammates. Dropped items are still being added. |
| Pots and barrels | Small pots are shared: teammates see you pick up, carry, put down, throw and break them. If two players grab the same pot, the host gives it to one and the other puts it down. Barrels use the same path and were checked once live; big pots are not verified yet. Quest barrels stay local. |
| Enemies | Regular enemies share damage and defeats. In each area one player drives enemy movement and the others follow; this passes to someone else when that player leaves. Bosses, minibosses and Silent Realm trials stay separate: each player plays their own. A finished trial still gives the whole team its reward and completion. |
| Your death | Your death and Continue screen happen in your own game. A pot you were carrying is put down for teammates. You can't catch up to a teammate who is currently defeated. |
| Songs and sword | Learned songs are shared. Sword progress keeps your strongest earned tier. Story cutscenes for them stay local. If your sword model looks old, reload the area. |
| Shop | Beedle's Life Medal, heart piece and Bug Medal, pouch upgrades, extra wallets, and the first shield and spare-ammo pouch of each type are shared once. Everyone keeps their own rupees. Other purchases stay personal. Shared shop rewards arrive after you leave the shop or Bazaar. |
| Looks | Teammates currently appear with your own outfit and equipment. |

For the main quest in order, with what to watch out for in each part, see the
[co-op playthrough guide](co-op-playthrough.md).

Rewards wait while a menu, map, dialogue or cutscene is open, or while you are in a boss fight or
Silent Realm. The Multiplayer tab shows what is waiting. If something looks stuck, use
**Resync and reload area**, or **Sync and catch up** next to a teammate to load their area.

<!-- Sources: docs/story-sync-policy.tsv (358 shared, 37 reserved-reward, 12 local rows; local IDs and
reasons); docs/world-sync.md "Shared state" table, "Late joiner story application" (fresh save receives
every shared story ID; applied when safe), "Later-game story policy audit" (local table), boss section
("Each player completes their own bosses"), "Recovery controls"; docs/hosting.md ("Use matching builds
and saves from the same campaign", "remote Links use the local character's outfit/equipment");
docs/protocol.md "CHEST rewards", "Collected pickups (items59)" (collector-only, 42 item IDs),
"Object lifecycle and arbitration (0x36)"; engine-patches/0005-Keep-resource-rewards-with-their-native-collector.patch
and engine/runtime/hle/sst_world.c:1430 (rupee/material chest receipts marked without paying peers);
client/src/sst_chest.c:5 (collector-only items); engine/runtime/ui/multiplayer_tab.mm:96-192 (toggle
labels, reward/shop/sword/song texts, "Currency and ordinary treasures stay with the collector",
"Boss heart containers stay personal", "Dropped items ... still being added", "Sync and catch up");
COOP-REMAINING.md priorities 2 (death while carrying sends DROP; native death and continue prompt),
3 (sticky enemy owner; boss/miniboss per-player), 4 (pots live, contested pickup, big pot/barrel fix,
quest barrels excluded), 7a (catalogued vs uncatalogued chests); docs/world-sync.md "Recovery
controls" (catch-up rejects defeated players); docs/beedle-purchases.md (recipients keep rupees,
wait until leaving the shop). -->

## Multiplayer tab settings

Every box in **ESC -> Multiplayer**, as it is labelled there. Each choice is saved.

| Setting | Default | What it does |
| --- | --- | --- |
| **Reconnect automatically** | on | Retries after a dropped link or a full session. |
| **Use UDP for movement** | on | Smoother movement; falls back to TCP. Applies on the next connection. |
| **Lock session to new players** | off | Host only, not saved. Refuses newcomers; players already in can reconnect. |
| **Show player names** | on | Name tags above teammates. |
| **Show remote characters** | on | Draws teammates in your game. |
| **Hide teammates during my cutscenes** | off | See [below](#hiding-teammates-during-your-cutscenes). |
| **Show connection notices** | on | The [in-game notices](#in-game-notices). |
| **Share carried pots and barrels** | on | Pots and barrels row above. |
| **Sync collected pickups** | on | Pickups row above. |
| **Share story and permanent world progress** | on | Story, chests, rewards, songs and shop rows above. |
| **Only share progress with the save file I joined with** | off | See [Save safety](#save-safety). |
| **Share regular enemy damage and defeats** | on | Enemies row above. |
| **Share regular enemy movement** | on | One player drives each area's enemies. |
| **Sync enemy animations** | on | See [below](#enemy-animation-sync). |
| **Also match animation speed** | off | Only while animation sync is on. |

<!-- Sources: engine/runtime/ui/multiplayer_tab.mm (Checkbox labels and tooltips; Lock is
sst_host_lock, not in settings_save); client/src/sst_game.c g_sst defaults and settings keys.
scripts/check-ui-strings.py fails when a tab checkbox is missing here or worded differently. -->

### Starting with a switch

A few options are switches such as `SST_TRACE=1` or `SST_HIDE_PEERS_IN_EVENTS=1`. The game gets
them from the launcher, so set them before the launcher starts. Click **Close launcher** first: an
open launcher keeps the switches it started with. Then:

- Windows: open Command Prompt in the SST folder and run `set SST_TRACE=1`. In the same window,
  type the launcher's name, SST Update and Play.exe, in double quotes and press Enter.
- Linux: in a terminal in the SST folder, run `env SST_TRACE=1 ./Start\ SST.sh`.

Logs such as `skyrecomp.log` are in your **Save and settings folder** (on Windows by default
`user-data\skyrecomp` inside the SST folder).

## In-game notices

Short messages appear on screen for about 4 seconds during gameplay. They wait while a menu,
cutscene, dialogue or the death screen is up, then show. Problems are listed above other news.
You can turn them off with **Show connection notices** in **ESC -> Multiplayer**.

| Notice | Meaning |
| --- | --- |
| `NAME joined the session.` / `NAME left the session.` | A teammate arrived or left. |
| `NAME is back.` | A teammate who left in the last 10 seconds rejoined. |
| `Co-op link lost: REASON. Reconnecting...` | Your connection dropped; the game is retrying on its own. |
| `Co-op link lost: REASON.` | Your connection dropped and automatic reconnect is off. Rejoin from the Multiplayer tab. |
| `Co-op link restored.` | You are back in the session after a drop. |
| `Co-op link dropped briefly and is back.` | Your connection dropped for under a second. Further quick drops in the next 30 seconds show nothing. |
| `Co-op reconnect stopped: REASON.` | Reconnecting gave up, for example because the host refused you. |
| `Co-op join failed: REASON. HINT Retrying...` | Your first join didn't work yet and is retrying. The hint suggests a fix, such as `Check the address and the host's TCP port forward.` |
| `Co-op join rejected: REASON.` | The host refused you for good, for example a wrong Room or Team, or a different build. |
| `Co-op connected.` | You got in after an earlier failed attempt. |
| `Co-op movement uses TCP: the host never answered UDP. Host: forward UDP on the game port.` | You are playing fine, but movement may be less smooth. The host can forward UDP 7623. |
| `Catching up with your team...` | After a join or reconnect, the team's progress is still arriving after 1.5 seconds of gameplay. It stays up until the catch-up ends. |
| `Caught up (N story flags, M chests).` | That catch-up finished: the counts are what the host replayed, not only what was new to you. |
| `Co-op progress paused: this is not the save file you joined with. Load it or rejoin.` | Only with the save-file option on (see [Save safety](#save-safety)). Load that file again, or disconnect and join again. |
| `Co-op progress sharing resumed.` | Sharing is back after that pause. |

A quick catch-up, or one that finishes on the title screen, shows nothing. If the link drops during a
catch-up its notice disappears without a "Caught up"; the reconnect starts a fresh catch-up.

A link loss waits 1 second before it shows, so a quick drop does not flash "lost" then "restored".
A teammate who drops and rejoins within 1.5 seconds shows nothing. The UDP notice shows once per
session, not after every reconnect. A normal first join and a deliberate Disconnect show no notice.
The link-lost notice has been seen in a live session. Waiting out cutscenes, the "dropped briefly"
merge and `NAME is back` are tested without the game only.

<!-- Sources: client/src/sst_notice.c (all notice texts and hints: "%s joined the session.",
"%s left the session.", "Co-op link lost: %s. Reconnecting...", "Co-op link lost: %s.",
"Co-op link restored.", "Co-op link dropped briefly and is back.", "%s is back.",
"Co-op reconnect stopped%s%s.", "Co-op join failed: %s. %sRetrying...", "Co-op join %s: %s." with
"rejected"/"failed", "Co-op connected.", the UDP text; intentional
Disconnect is silent); client/src/sst_notice.h (SST_NOTICE_SHOW_MS 4000, LINK_GRACE_MS 1000, FLAP_QUIET_MS 30000,
LEAVE_SETTLE_MS 1500, REJOIN_MS 10000; roster notices only in game; `held` set by engine patch 0113);
engine/runtime/ui/multiplayer_tab.mm:98 ("Show connection notices"; added by
engine-patches/0091-In-game-co-op-notices-link-lost-reconnecting-restore.patch);
docs/hosting.md failure table (Room/Team and protocol mismatch are final);
client/src/sst_notice.c save-binding notices; engine-patches/0107 (passes diag.catchup);
validation/windows-live-20261211.json notices (link-lost toast seen live). -->

## Hiding teammates during your cutscenes

By default teammates stay visible during your cutscenes and NPC dialogue. To hide them, tick
**Hide teammates during my cutscenes** in **ESC -> Multiplayer**, or start the game with
`SST_HIDE_PEERS_IN_EVENTS=1` (see [Starting with a switch](#starting-with-a-switch)). Either one
turns it on.

- It only changes your screen. Teammates still see you, and nothing else about the session changes.
- Teammates disappear at once when your cutscene or dialogue starts and come back on the first frame
  after it ends. There is no fade.
- It also hides them during NPC dialogue. A recorded session on 2026-12-13 did not find a way to
  tell cutscenes from dialogue, so there is no cutscene-only choice yet.
- The game also reported an event for about 3 seconds after arriving in an area by warp, and for
  the camera sweep on first arriving outside. Teammates are likely hidden for that long after a
  load. Read from recorded values, not yet watched on screen.
- The map, inventory and Silent Realm trials do not hide teammates.
- If the game stops reporting the event, for example during a loading screen or a disconnect,
  teammates come back within half a second. A teammate can never stay hidden after the event.
- A pot a hidden teammate is carrying goes back to where it last rested until they reappear.

Not yet tried in a live session.

<!-- Sources: client/src/sst_remote.h (sst_remote_set_event_hide, SST_REMOTE_EVENT_HIDE_MS 500, filter
in sst_remote_network_sample); client/src/sst_game.c (sst_game_hide_peers_in_events,
sst_hide_peers_in_events setting); engine-patches/0112 (engine/runtime/hle/sst_world.c reports
event && !trial each tick (fail-open read) and false on offline/loading ticks; SST_TRACE "[sst-event]" words; carried pot of an undrawn carrier parks at its rest pose in
engine/runtime/hle/sst_prop_bridge.h prop_display_pose caller for a
future cutscene/dialogue split; engine/runtime/ui/multiplayer_tab.mm checkbox);
client/tests/remote_frame_test.c event_hide, client/tests/unit.c test_settings;
docs/streamed-skeletons.md "Event words" (live-queue-results/20261213T163518/15-event_trace). -->

## Developer travel tools

Every player has the travel tools in ESC -> Developer, with no setting or switch to turn on:

- Moon jump and Noclip / free flight (with a Flight speed slider). Both start off each session.
- Teleport anywhere: pick an arrival from the list, then press Teleport to selected arrival.

Teleport to player in the Multiplayer tab is separate and unchanged.

Using them can move story progress for the whole team. Story progress is shared, so a story step
you reach early with a teleport or noclip reaches your teammates too, and they cannot undo it. Agree
with your team before using them in a real playthrough.

<!-- Sources: owner decision 2026-12-13; client/src/sst_dev_tools.c (sst_dev_tools_unlocked always
true); engine-patches/0011 and 0028 (Developer tab labels), 0125 (tab and game thread ask the client);
docs/debug-switches.md "Developer travel tools". -->

## Enemy animation sync

On by default. Each enemy's animation frame follows the player who drives that area's enemies, so a
Bokoblin moves in step on every screen. The box is **Sync enemy animations** in **ESC ->
Multiplayer** (under enemy movement sharing, which must be on). The **Also match animation speed**
box under it, off by default, also copies how fast each animation plays.

- Leave it on for everyone. A player with it off neither sends nor follows; if that player drives
  the enemies, the others' enemies animate on their own again within a second. Nothing breaks.
- A settings file from an older build, where this was off by default, is switched on once. If
  you turn it off after that, it stays off.
- Only Bokoblins are covered so far. Enemies still choose their own attacks on each screen.
- You can turn it on or off during play. It takes effect at once. An enemy may keep a copied
  speed until its next move.
- `SST_ENEMY_ANIM=1` / `SST_ENEMY_RATE=1` turn it on for one session, and `=0` turns it off,
  whatever the box says. The saved choice is not changed.

Not yet tried on two separate PCs.

<!-- Sources: client/src/sst_game.c (sst_game_enemy_anim, sst_game_enemy_anim_rate, sst_game_env_switch;
settings sst_sync_enemy_anim, sst_sync_enemy_anim_rate); client/src/sst_enemy_anim.c (sst_anim_reset,
sst_anim_rate_forget); engine-patches/0119 and 0129 (engine/runtime/hle/sst_world.c enemy_anim reads both per tick;
engine/runtime/ui/multiplayer_tab.mm checkboxes); docs/enemy-animation-sync.md "How to run";
client/tests/unit.c test_settings, client/tests/enemy_anim_test.c test_runtime_toggle. -->

## Save safety

- **Automatic backup.** Before the first shared progress is written into your save in a game
  session, SST copies your save folder to
  `<Save and settings folder>/sst-backups/save_0/YYYYmmdd-HHMMSS/`. If the backup fails, sharing
  waits and retries; your save is not touched. A new player with no save yet is not held up: there is
  nothing to back up, so no backup is made and sharing goes ahead.
- **The pre-co-op copy is kept forever.** The newest 20 backups are kept, plus the oldest one, which
  is your save from before your first co-op session.
- **Launcher rollback never changes saves.**

To restore a backup, use the launcher:

1. Close the game. The launcher refuses to restore while SST is running.
2. Open **Restore a save backup** and click **Show backups**. Each backup shows its time, size and save
   files. The one the game never prunes (normally the oldest) is marked **before co-op**.
3. Click **Restore** on the backup you want. The launcher lists every save file it will replace or
   add, then asks you to confirm.
4. The launcher first copies your current `save/save_0/` into a new backup in the same folder, so
   you can undo the restore by restoring that one. It then copies the backup's save files. Each copy
   goes to a temporary file and is checked by size and SHA-256 before any file is replaced. If a copy
   fails, nothing is replaced.
5. The result names each replaced or added file with its old and new size and hash, and the folder
   holding your previous save.

The launcher never copies `unsaved-world.bin`, a diagnostic memory capture rather than a save. It
deletes nothing: files in your save folder that the backup does not have are kept, and no backup is
removed. It refuses backups and save folders that are links (symlinks or junctions).

Rejoining a session shares the team's progress into the restored save again. Progress also carries
into a different save file loaded while connected. To stop that, turn on "Only share progress with
the save file I joined with" in the Multiplayer tab (off by default). Loading another file then
pauses progress sharing for you, with an in-game notice, until you load the first file again or
disconnect and join again.

<!-- Sources: docs/world-sync.md "Recovery controls" (backup path, atomic .partial-* staging, newest
twenty plus oldest, failed backup blocks and retries, unsaved-world.bin is a memory capture);
client/src/sst_backup.c (YYYYmmdd-HHMMSS[-NN] names, oldest backup kept as baseline, suffix after the
highest used); client/src/sst_backup.h (retention, baseline never pruned);
engine/runtime/hle/sst_world.c:190-209 (relative "sst-backups/save_0", keep 20, "Sync waiting: save
backup failed"); engine/runtime/paths.c rt_paths_init (chdir to data root, honours LARECOMP_DATA_ROOT);
launcher/sst_launcher.py:917 (sets LARECOMP_DATA_ROOT to the Save and settings folder);
engine/runtime/services/fs.c:21 (save dir "save"); launcher/sst_launcher.py:1478 (rollback text);
launcher/sst_launcher.py list_backups, restore_preview, restore_backup and _safety_backup (running
check, confirmation, safety backup named after the newest, staged and verified copies, links refused,
nothing deleted); launcher/tests/test_save_restore.py; docs/world-sync.md "Late join/recovery" (host
replays admitted progress); COOP-REMAINING.md 7a ("team progress still carries into a different save
file loaded while connected"). -->

## Known limits and untested areas

All live testing so far used two game clients on one PC, including through a relay with simulated
lag. Not yet tested live:

- A real session between two PCs over the internet.
- Windows user names or save folders with characters outside the system's own language set
  (for example a Cyrillic or Japanese name, or an emoji, on an English system). The game now asks
  Windows for UTF-8 paths (Windows 10 version 1903 or later) and starts in its save folder
  through Unicode calls, but this has only been compiled, not run. On Windows older than 1903 only
  the start-up is covered: keep the SST folder and the game folder in plain-letter paths there.
- A real 3 or 4 player session.
- Cutscenes with a teammate; walking through a loading zone, pausing, a bomb blast or a void-out
  while carrying a pot. (Dying or warping while carrying was checked live.)
- Long quest and save sequences across players, and a full playthrough.
- Uncatalogued chests: a teammate's opened chest now pays you when you visit that area, not at once.
- Switches flipped while disconnected being sent on reconnect.
- The save-file option, hiding teammates during cutscenes, and the teammate Area/Status table.

Also:

- Story flags 292, 293, 294 and 581 stay unshared until they are checked live. 296 and 399 stay
  per-player for good.
- Each Windows client used about 3.9 GB of memory in older builds. Every PC now uses a lighter
  mode by default; in one live test it cut a client to about 1.1 GB at the same frame rate.
- Windows Smart App Control can block unsigned SST builds.
- The connection is not encrypted and has no accounts. Room names are not passwords.

<!-- Sources: COOP-REMAINING.md header ("two full clients on one PC", relay with netem 80±20 ms, "A real
two-PC internet session has not been run yet"), priorities 2 (cutscenes and death transitions not live
tested), 5 (room and event changes while carrying not live tested), 6 (relay blackout tests on one PC),
7 (campaign progress untested live; flags 292/294/296/399/581 open; offline scene catch-up needs a live
check), 7a (uncatalogued chest behaviour change), 7b (~3.9 GB importing; copies on every PC by default),
7c (3-4 player session needs live), 7e/7h (live checks: death and warp while carrying, link-lost
toast, copied vertices ~1069 MiB), 10 (Smart App Control); docs/hosting.md ("Neither transport
currently provides encryption or account authentication. Room names separate groups; they are not
passwords."). -->

## Reporting a bug

1. Right after the problem, use **Save diagnostics** in the launcher.
2. Write down what you were doing, which area you were in, and the exact text of any notice or
   Multiplayer tab message.
3. Ask your teammates to do the same, and send everything to whoever runs your group's builds.

See [hosting.md](hosting.md) for more on collecting logs.

<!-- Sources: launcher "Save diagnostics" (COOP-REMAINING.md 7d);
docs/hosting.md log collection section (screenshots of the Multiplayer tab, both players). -->
