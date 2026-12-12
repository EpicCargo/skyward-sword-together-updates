# Four-player hosting

The game has a built-in host. One player hosts and up to three friends connect to that player's PC.
Traffic between guests passes through the hosting game; this is a player-hosted star topology.
No Node.js process or dedicated server is needed. Full mesh networking, automatic NAT traversal and
host migration are not implemented.

Set **Settings -> Video -> Frame rate -> 60 FPS** on all PCs before testing co-op.
The first real two-PC internet session reported better running/stamina timing and
smoother remote movement after both players selected 60 FPS. Experimental 120 FPS
is not validated for this session. Small pots replicate: peers see pickup, carry,
put-down, throws and breaks. A normal barrel's remote carry was seen live once; big pots use the same path but
have not been tested live yet. Quest barrels stay local on purpose.

1. Launch `scripts/play.sh` and open Multiplayer in the settings menu.
2. Enter your name. In the built-in host, a blank Room and `public` select the same default room.
   Other room names remain case-sensitive and must match exactly. Team values must also match.
3. The host presses **Host game**. The default port is **7623** (TCP, with optional UDP movement).
4. Friends enter the host's reachable IPv4 address, such as `192.168.1.50:7623`, and press **Join game**.
5. Load your own saves and enter the same stage, room and scene layer to see each other.

For LAN play, use the host PC's LAN address. Across the internet, the host address must be reachable
through a VPN or a forwarded TCP port. For UDP movement, allow/forward **UDP on that same port**
as well. Multiplayer's **Use UDP for movement** option defaults on; the status shows UDP or TCP.
If UDP is blocked or stops responding, movement falls back to TCP and retries UDP automatically.
Story progress, rewards, damage and recovery always use TCP. The mod does not open router ports automatically.
Disconnecting the host ends the session. Guests can reconnect while the host is still running.

## First internet session checklist

Ports: **TCP 7623 is required** (join, progress, rewards, and movement when UDP is off). **UDP 7623
is optional** and only smooths movement, with the in-game host and the Node relay alike: forward the
UDP port too when the relay hosts.

Host, before inviting anyone:

1. Both PCs run the same SST build (protocol 47). Set both to 60 FPS.
2. Close the game, then run `node server/relay.js --selftest` on the host PC (needs Node 18+). It binds
   TCP and UDP 7623, completes a local handshake, has the relay answer a UDP movement probe and prints
   the LAN address plus what to forward.
   `RESULT: PASS` means this PC can host on that port. Under WSL it checks WSL's ports, not Windows'.
   Without Node, skip this step: **Host game** reports the same port problems in the Multiplayer tab.
3. On the router, forward TCP 7623 (and UDP 7623) to the LAN address it printed, and allow the game
   through the PC firewall. Or use a VPN such as Tailscale and give its address instead.
4. Press **Host game**. A line about UDP being unavailable means another program holds UDP 7623;
   co-op still works over TCP.
5. While you host, your friend enters `PUBLIC-IP:7623`, Room and Team under **Connect by address** in the
   launcher and clicks **Test connection** (or runs `sst-network-check.exe PUBLIC-IP:7623 "Room" "Team" --udp`,
   omitting blank Room/Team). The button shows the checker's lines and hint and gives up after 25 s. `PASS` plus `UDP PASS` is ideal; `PASS` with `UDP unavailable` can still play.
   The self-check cannot see your router, public IP or carrier-grade NAT; this check can.

What the guest sees (Multiplayer tab status, the hint under it, and in gameplay a short notice
such as `Co-op join failed: ... Retrying...` or `Co-op join rejected: ...`):

| Message | Meaning and fix |
| --- | --- |
| `connect IP:PORT: Connection refused` | Nothing listens there. The host has not pressed Host game, or the port or address is wrong. Retries while **Reconnect automatically** is on (default). |
| `connect IP:PORT: timed out` | Packets are dropped: wrong public IP, no TCP forward, a firewall, or carrier-grade NAT. Use a VPN if forwarding is impossible. |
| `Host accepted TCP but sent no co-op welcome within 10000 ms` | Something other than SST answered on that port, or the host is frozen. |
| `Update the mod: protocol mismatch (you N, host 47)` | Different builds. Both install the same release. Final, no retry. |
| `Room does not match the host` / `Team must match the host` | Room and Team are case-sensitive and must match the host. Blank Room equals `public`. Final. |
| `Session full (4 players)` | Four players are connected, or a crashed guest's old slot is still being freed. Keeps retrying (with **Reconnect automatically**, the default) and joins once a slot frees. |
| `relay stopped answering` / `relay closed the connection` | The link dropped after joining (the wording is the same for the host and the relay). The game reconnects automatically. |
| `Movement: TCP` while **Use UDP for movement** is on | UDP is blocked or not forwarded. Play continues over TCP. The checker says whether UDP is `blocked` (forward UDP 7623) or not `offered` (the host's or relay's UDP port is busy, or an older TCP-only relay). |

Through the Node relay, a wrong Room or Team cannot be rejected, because any name opens a new
room. The guest shows **Online** with zero other players. The relay console then prints a `note:` line
naming the likely typo. A full relay answers `Session full (relay has no free player slots)`.

Collecting logs to send back (both players, right after the problem):

1. In the launcher, click **Save diagnostics** (under **Report a problem**) and send the ZIP it
   names. It goes to your Desktop, or Downloads, unless you choose a folder. The launcher shows
   its path and size. It holds the latest game logs (`game-launch.log`, `skyrecomp.log`), the launcher
   log and status, the installed manifest, version and protocol, and the OS, RAM and GPU name.
   Home folders become `~`. Emails, room codes and session tokens are removed, and IP addresses keep
   only their last octet. Saves, `sst-backups`, game files (romfs/exefs) and `skygame*` are never
   included. The launcher checks the ZIP with the package guard and refuses to write it if anything
   is blocked. Nothing is uploaded. Save it before relaunching the game, because `skyrecomp.log`
   starts over on each launch. On Linux, `python3 sst_launcher.py --save-diagnostics` in the
   launcher folder does the same from a terminal.
2. A screenshot of **ESC -> Multiplayer** showing the status line, its message and the hint.
3. **ESC -> Developer**: a screenshot of the connection section and recent events (for example
   `movement transport: UDP blocked (6 probes unanswered); using TCP`), then **Copy diagnostics**
   pasted into a text file. Network diagnostics are not stored on disk, so they are not in the ZIP.
   That copy holds the phase and failure IDs, attempt counts and UDP counters, but omits addresses,
   error text and event text, so the screenshots matter too.
   Setting `SST_TRACE=1` before launch adds transport changes to the game log, such as
   `[sst] UDP blocked: no reply to 6 probes; movement uses TCP`, plus other trace lines.
4. The full output of `sst-network-check` and, if used, `relay.js --selftest` or the relay console.

The Multiplayer tab now shows whether this PC is hosting or joining and how many other
players are present. **Online** with zero other players does not prove your friend joined
the same host. **ESC -> Developer** shows connection and avatar diagnostics; Copy diagnostics
copies a bounded report to your clipboard for troubleshooting. It does not upload anything.

This is a prototype: remote Links use the local character's outfit/equipment. Observed locomotion
and finite sword poses can replay independently; unobserved poses still use local animation.
Casual and hero-tunic bodies have been verified, including Goddess/True Master Sword captures.
Filtered story/equipment progress, area switch changes and
ordinary enemy damage now feed each player's game. Each player keeps their own save. Bosses and
minibosses remain independent, and full-game synchronization is incomplete. Use matching builds and
saves from the same campaign. See [world-sync.md](world-sync.md) for coverage, backups and recovery.

Enemy movement follows one player in each area and passes to another when that player leaves or
enters a cutscene. **Share regular enemy movement** can be toggled separately in Multiplayer.
All players need the updated protocol 47 build; earlier protocols are rejected during connection.
The full Windows runtime test package now builds and opens its Vulkan multiplayer menu under Wine.
Windows gameplay has been tested under Wine. Separate-PC internet play and an actual Windows PC
remain unverified. See [Windows setup and internet testing](windows-testing.md) for the ZIP and checker.

## Launcher room codes

**Host & Play** in the launcher creates an online room and shows a six-character code such as `K7QM3X`.
Friends type it under **Join & Play**. Codes use letters and the digits 2-9, never 0, 1, I or O.
Case, spaces and a dash are ignored. No router setup is needed. The host PC still runs the game's host.
A room ends when the host leaves or 6 hours after it was created; then the host creates a new one.
Joined codes appear under **Recent sessions** with their age for one-click **Join again**; the
launcher keeps only the code and join time in its own settings (`launcher-config.json`).

**Join & Play** checks the code with the room service before the game starts, so a bad code
never launches the game:

| Launcher message | Meaning and fix |
| --- | --- |
| `No open room has this code...` | A typo, or a room that expired (rooms last 6 hours). Check the code with the host. |
| `This room has closed: the host left or it expired...` | The host left or the room expired. The host presses **Host & Play** again and shares the new code. |
| `This room is full (the host plus 3 guests).` | Four players are already in. Wait for someone to leave. |
| `The host has not finished opening this room...` | The host's launcher is still connecting. Try again in a moment. |
| `Too many room connections from this network...` | The service's rate limit. Wait a minute. |
| `The host left the room...` / `The room expired (rooms last 6 hours)...` | Shown after joining when the room ends. Create a new room. |
| `The online room service uses a different room version...` | Update SST through the launcher. |

## Optional standalone relay

The original Node relay remains available for development and compatibility:

```sh
node server/relay.js            # TCP and UDP port 7623
PORT=9000 node server/relay.js  # another port (TCP and UDP 9000)
```

Enter its address with **Join game**. The four-player limit applies to the built-in host and the
relay alike: the relay admits four players per Room and Team (a fifth gets `Session full (4 players)`
and keeps retrying), while one Room may still hold several Teams. Like the in-game host, the relay
offers optional UDP movement on the **same port number**: forward **TCP and UDP** (for example 7623)
to the relay machine and allow node through its firewall for both. Its startup line says
`UDP movement on udp://...` when UDP is bound, or `TCP only: UDP port unavailable` (then movement
uses TCP). UDP movement only reaches teammates; another Team in the same area still sees the reliable
10 Hz pose copy over TCP.
`node server/relay.js --selftest [PORT]` checks the port binding and prints what to forward (see the checklist above). Neither transport currently provides encryption or account
authentication. Room names separate groups; they are not passwords.

An internet-facing relay limits connections so a flood or a slow sender cannot exhaust its file
descriptors or hold slots. Every open TCP connection counts, whether or not it has joined yet:

| Option | Environment variable | Default | Limit |
| --- | --- | --- | --- |
| `--max-connections N` | `SST_RELAY_MAX_CONNECTIONS` | 256 | open connections in total |
| `--max-per-ip N` | `SST_RELAY_MAX_PER_IP` | 16 | open connections from one IPv4 address (or IPv6 /64) |
| `--hello-timeout SEC` | `SST_RELAY_HELLO_TIMEOUT` | 10 | seconds a new connection has to send its join request |

A flag overrides its environment variable, and `0` turns a limit off (without a join deadline the
30 s idle timeout still applies). Over a connection limit the relay answers `Session full (relay at
its N-connection limit)` or `Session full (N connections from your address)` and closes; like any
`Session full`, the game keeps reconnecting until a slot frees. A connection that sends no join
request in time is closed without a message, like the built-in host's 5 s pre-join drop. Players
behind one NAT share an address, so raise `--max-per-ip` if more than 16 game copies join from one
network. For example:
`node server/relay.js --max-connections 64 --max-per-ip 8 7623`. The startup line prints the
limits in force; `node server/relay.js --help` lists every option.


The Multiplayer tab includes host/relay round trip, last-packet age and send-queue size for
connection diagnosis. Paused map/inventory screens hold recovery until they close. If a recovery
request times out, close the game menu and request it again.

For a connection check without game files, run `client/build/network_check HOST:7623 ROOM TEAM --udp`
on Linux, or `sst-network-check.exe HOST:7623 ROOM TEAM --udp` from the Windows ZIP. Omit Room and
Team when blank. The optional UDP result reports bidirectional reachability or TCP fallback.
`scripts/avatar-peers.py --udp` can exercise three simulated teammates alongside one game;
these simulated peers do not play quests or prove a four-person campaign.


Since protocol 37, the host confirms its cached shared progress before native resync, reload or
catch-up. Use Multiplayer > Resync and reload area when stuck. Recovery waits for a
matching acknowledgement and drained progress/reward queues, then normal gameplay.
Full-pouch, shop and choice rewards stay queued. Close the map and return from temporary
inventory; bosses/trials remain local. If a request times out or the connection changes,
a late reply cannot reload you; request again when the connection is stable.
Validation:24 new controlled native cases on Linux and Windows/Wine; Linux also repeats
137 earlier regressions (161 total). Full C,38 relay tests,21 mixed-platform network
cases,50 patches and a six-minute four-player replay pass. Actual Windows hardware,
full natural campaign and separate-PC internet remain unverified. These counts are from
the protocol 37 validation; the current build uses protocol 47. Evidence: build/verification/recovery37-batch/.
