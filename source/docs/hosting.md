# Four-player hosting

The game has a built-in host. One player hosts and up to three friends connect to that player's PC.
Traffic between guests passes through the hosting game; this is a player-hosted star topology.
No Node.js process or dedicated server is needed. Full mesh networking, automatic NAT traversal and
host migration are not implemented.

Set **Settings -> Video -> Frame rate -> 60 FPS** on all PCs before testing co-op.
The only two-PC internet session so far (2026-10-29, an old build) reported better
running/stamina timing and smoother remote movement after both players selected 60 FPS. Experimental 120 FPS
is not validated for this session. Small pots replicate: peers see pickup, carry,
put-down, throws and breaks. A normal barrel's remote carry was seen live once; big pots use the same path but
have not been tested live yet. Quest barrels stay local on purpose.

1. Start SST from the launcher (**Update & Play**; from a source build, `scripts/play.sh`) and open
   **ESC -> Multiplayer**.
2. Enter your **Name**. In the built-in host, a blank Room and `public` select the same default room.
   Other room names remain case-sensitive and must match exactly. Team values must also match.
3. The host presses **Host game**. The default port is **7623** (TCP, with optional UDP movement).
   The tab then says which address to send: this PC's LAN address for the same network (shown,
   such as `192.168.1.20:7623`; Tailscale addresses are marked; only on this PC, never sent or
   logged), the public IP (router WAN address) with TCP and UDP of that port forwarded for the
   internet, or a room code.
4. Friends enter the host's reachable IPv4 address, such as `192.168.1.50:7623`, in **Host address**
   and press **Join game**.
5. Load your own saves and enter the same stage, room and scene layer to see each other.

For LAN play, use the host PC's LAN address. Across the internet, the host address must be reachable
through a VPN or a forwarded TCP port. For UDP movement, allow/forward **UDP on that same port**
as well. Multiplayer's **Use UDP for movement** option defaults on; the status shows UDP or TCP.
If UDP is blocked or stops responding, movement falls back to TCP and retries UDP automatically.
Story progress, rewards, damage and recovery always use TCP. The mod does not open router ports automatically.
Disconnecting the host ends the session. Guests can reconnect while the host is still running.

**Host controls.** While hosting, the Multiplayer tab lists the players. **Remove** disconnects a
player, stops their automatic reconnect and refuses them (same name and team) for 3 minutes; they
see `Removed by the host`. **Lock session to new players** refuses newcomers with `Session locked by
the host`; players already in the session can still reconnect or join again. Players who share a
name (everyone without one is `Player`) stay separate: removing one does not refuse the others,
and under lock a newcomer cannot enter under the name of a player who is connected and active. A
player whose link died silently can press Join again: once their old connection has been quiet
for 12 s (more than two of the client's 5 s pings) it is replaced (same player ID); sooner, the join
is refused and pressing Join again after that works. A client on a loading screen still pings, so
it is never replaced. The standalone
relay has no host controls.

## First internet session checklist

Ports: **TCP 7623 is required** (join, progress, rewards, and movement when UDP is off). **UDP 7623
is optional** and only smooths movement, with the in-game host and the Node relay alike: forward the
UDP port too when the relay hosts. Movement datagrams are at most 192 bytes (240 with IPv6 and UDP
headers), far below any real link MTU (IPv6 guarantees 1280), so they do not fragment, even
through a VPN.

**Plan B, agreed before the call:** if direct hosting fails, the host uses **Host & Play** in the launcher
and shares the room code (see [Launcher room codes](#launcher-room-codes)). It needs no router setup and
works behind carrier-grade NAT, double NAT and IPv6-only lines. Movement then uses TCP (`Movement: TCP`);
that is expected. A VPN such as Tailscale on both PCs also works: join the host's `100.x.y.z` address.

Host, before inviting anyone:

1. Both PCs run the same SST build (protocol 47). Set both to 60 FPS.
2. **Check that you can host directly.** Open the router's status page and note its **WAN** (or
   **Internet**) **IPv4** address. Then open any "what is my IP" website and note the IPv4 it shows.

   | Router WAN address | Meaning |
   | --- | --- |
   | Same public address as the website | Port forwarding can work. Guests use this address. |
   | `100.64.x.x` to `100.127.x.x` | Carrier-grade NAT: forwarding cannot work. Use Plan B (or ask the ISP for a public IPv4). |
   | `10.x`, `172.16-31.x` or `192.168.x` | Double NAT: a modem router sits in front. Forward on both, bridge the modem, or use Plan B. |
   | Public, but different from the website | Carrier-grade NAT, or a VPN on this PC: turn the VPN off and compare again. |
   | No IPv4 at all (IPv6 only, DS-Lite) | The in-game host listens on IPv4 only. Use Plan B. |

3. Optional, for players with the SST source and Node 18+: close the game, then run
   `node server/relay.js --selftest --wan WAN-IP --public WEBSITE-IP` on the host PC. It binds TCP and UDP 7623, completes a local handshake, answers a UDP
   movement probe, labels this PC's addresses (home network, VPN, public) and gives the router verdict
   from the table above. Nothing leaves the PC. `RESULT: PASS` means this PC can host on that port.
   `RESULT: FAIL` after a `FAIL ROUTER:` line means direct hosting cannot work: use Plan B.
   Under WSL it checks WSL's ports, not Windows'.
   Without Node, skip this step: use the table, and **Host game** reports port problems in the Multiplayer tab.
4. On the router, forward TCP 7623 (and UDP 7623) to this PC's home network address (`192.168.x.x`
   or similar; the self-check names it). Give the PC a fixed address (DHCP reservation) so the forward
   keeps pointing at it.
5. Press **Host game**. A line about UDP being unavailable means another program holds UDP 7623;
   co-op still works over TCP.
6. **Windows Firewall.** The first time the game hosts, Windows asks about `skyrecomp.exe`. Click
   **Allow** (older Windows: tick **Private** and **Public** first). The prompt can hide behind the game:
   press Alt+Tab. It returns after each launcher update, because each version installs to a new folder.
   - Clicked **Cancel**? Open **Windows Security > Firewall & network protection > Allow an app through
     firewall** and tick both boxes for every `skyrecomp.exe` entry.
   - The self-check runs `node.exe` over loopback, which the firewall never filters, so its PASS says
     nothing about the game's firewall rule.
7. **Test from outside.** While you host, your friend enters `PUBLIC-IP:7623`, Room and Team under
   **Connect by address** in the launcher and clicks **Test connection** (or runs
   `sst-network-check.exe PUBLIC-IP:7623 "Room" "Team" --udp`, omitting blank Room/Team). The checker stops after about 5 s on a closed port and 12 s at most; the launcher waits up to 25 s.
   - `PASS` plus `UDP PASS` is ideal; `PASS` with `UDP unavailable` can still play.
   - `timed out` with a public WAN address in step 2: the forward or the firewall (step 6) is wrong.
   - A **Note** under the result flags addresses that cannot work over the internet: home network,
     loopback, `169.254`, IPv6, or `100.64` (VPN or carrier-grade NAT).
   - SST has no outside probe service. To test alone, run Test connection from a second PC (or a
     laptop) on a phone hotspot, or use a web open-port checker on TCP 7623 while you host. Testing your
     own public IP from inside your network often fails even when forwarding works (no NAT loopback).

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
| `relay stopped answering` / `relay closed the connection` | The link dropped after joining (the wording is the same for the host and the relay). The game gives up after 20 s of silence and reconnects automatically. The host and the relay drop a player they have heard nothing from for 30 s, so a teammate whose PC or link vanished leaves everyone's list within 30 s. |
| `Movement: TCP` while **Use UDP for movement** is on | UDP is blocked or not forwarded. Play continues over TCP. The checker says whether UDP is `blocked` (forward UDP 7623) or not `offered` (the host's or relay's UDP port is busy, or an older TCP-only relay). |

Through the Node relay, a wrong Room or Team cannot be rejected, because any name opens a new
room. The guest shows **Online** with zero other players. The relay console then prints a `note:` line
naming the likely typo. A full relay answers `Session full (relay has no free player slots)`.

Collecting logs to send back (both players, right after the problem):

1. In the launcher, click **Save diagnostics** (under **Report a problem**) and send the ZIP it
   names. It goes to your Desktop, or Downloads, unless you choose a folder. The launcher shows
   its path and size. It holds the latest game logs (`game-launch.log`, `skyrecomp.log`), the launcher
   log and status, `sst-netdiag.log` (transition-only network log), the installed manifest, version and
   protocol, and the OS, RAM and GPU name.
   Home folders become `~`. Emails, room codes and session tokens are removed, and IP addresses keep
   only their last octet. Saves, `sst-backups`, game files (romfs/exefs) and `skygame*` are never
   included. The launcher checks the ZIP with the package guard and refuses to write it if anything
   is blocked. Nothing is uploaded. Save it before relaunching the game, because `skyrecomp.log`
   starts over on each launch. On Linux, `python3 sst_launcher.py --save-diagnostics` in the
   launcher folder does the same from a terminal.
2. A screenshot of **ESC -> Multiplayer** showing the status line, its message and the hint.
3. **ESC -> Developer**: a screenshot of the connection section and recent events (for example
   `movement transport: UDP blocked (6 probes unanswered); using TCP`), then **Copy diagnostics**
   pasted into a text file. That report is not stored on disk, so it is not in the ZIP.
   That copy holds the phase and failure IDs, attempt counts and UDP counters, but omits addresses,
   error text and event text, so the screenshots matter too.
   Setting `SST_TRACE=1` before launch adds transport changes to the game log, such as
   `[sst] UDP blocked: no reply to 6 probes; movement uses TCP`, plus other trace lines.
4. The full output of `sst-network-check` and, if used, `relay.js --selftest` or the relay console.
   These are not redacted: replace the public IP (and, for the self-check, this PC's addresses and
   adapter names) before sharing them outside the two players. Send the ZIP, not raw log files: raw
   logs can hold home folder paths.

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
Two full clients have been played on one native Windows PC, including through the relay with
simulated delay and loss. Separate-PC internet play remains unverified. See
[Windows setup and internet testing](windows-testing.md) for the ZIP and checker.

## Launcher room codes

**Host & Play** in the launcher creates an online room and shows a six-character code such as `K7QM3X`.
Friends type it into **Room code from a friend** and click **Join & Play**. Codes use letters and the digits 2-9, never 0, 1, I or O.
Case, spaces and dashes are ignored, and so are full-width (IME) letters and the invisible characters
some chat apps add when you copy a code. No router setup is needed. The host PC still runs the game's host.
A room ends when the host leaves or 6 hours after it was created; then the host creates a new one.
Joined codes appear under **Recent sessions** with their age for one-click **Join again**; the
launcher keeps only the code and join time in its own settings (`launcher-config.json`).

**Join & Play** checks the code with the room server before the game starts, so a bad code
never launches the game:

| Launcher message | Meaning and fix |
| --- | --- |
| `No open room has this code...` | A typo, or a room that expired (rooms last 6 hours). Check the code with the host. |
| `This room has closed: the host left or it expired...` | The host left or the room expired. The host presses **Host & Play** again and shares the new code. |
| `This room is full (the host plus 3 guests).` | Four players are already in. Wait for someone to leave. |
| `The host has not finished opening this room...` | The host's launcher is still connecting. Try again in a moment. |
| `Too many room connections from this network...` | The service's rate limit. Wait a minute. |
| `The host left the room...` / `The room expired (rooms last 6 hours)...` | Shown after joining when the room ends. Create a new room. The host's own launcher words each room closure for the host and always ends with creating a new room. |
| `The room server uses a different room version...` | Update SST through the launcher. |
| `The SST room server could not be reached...` / `The SST room server refused...` | No internet, or a firewall, proxy or antivirus web filter blocks it (a refused room code can also be full, closed or expired). Nothing was started. Fix the connection and click the button again, or play by address (**Connect by address**). |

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

### Keeping team progress across relay restarts

By default the relay keeps each Team's shared progress (story flags, chest claims and pickup
receipts) in memory only, so a crash, update or reboot loses a long campaign's shared progress and
a late joiner can no longer catch up. Give it a directory to keep that progress on disk:

```sh
node server/relay.js --state-dir /var/lib/sst-relay 7623
SST_RELAY_STATE_DIR=D:\sst-relay-state node server/relay.js
```

| Option | Environment variable | Default | Meaning |
| --- | --- | --- | --- |
| `--state-dir DIR` | `SST_RELAY_STATE_DIR` | off | directory for team files (created if missing) |
| `--state-interval SEC` | `SST_RELAY_STATE_INTERVAL` | 5 | a changed team is written at most this often |
| `--state-days N` | `SST_RELAY_STATE_DAYS` | 30 | a team file unused for N days is deleted (0: never) |
| `--state-max-files N` | `SST_RELAY_STATE_MAX_FILES` | 10000 | at most N team files (0: no cap) |
| `--state-max-mb N` | `SST_RELAY_STATE_MAX_MB` | 256 | at most N MiB of team files (0: no cap) |

- **What is kept.** One JSON file per Room and Team holds the merged flags, chest claims, pickup
  receipts and the pickup epoch counter. Poses, names, session tokens and addresses are never written.
  The file name is a SHA-256 hash of the Room and Team bytes, so a Room name never becomes a path.
  Room and Team match byte for byte, like the in-game host: two names that are not valid UTF-8 are
  two Teams. (Older relays merged such names; their file is still read, under its old name, until
  the Team's next save writes its own.) The file also stores both names, and a file whose names do
  not match its hash is rejected.
- **When it is written.** A changed Team is written at most once per interval. It is also written
  at once when its last player leaves, and on Ctrl+C, `SIGTERM` or `SIGHUP`. A crash loses at most
  the last interval. Each write goes to a temporary file, is flushed with fsync, then renamed over
  the old file, so a crash mid-write leaves the previous file intact. Leftover temporary files are
  removed at startup. A Team that only joined and looked around, with no flags, chests or receipts,
  gets no file.
- **When it is read.** A Team is read the first time one of its players joins and the relay holds
  nothing for it in memory: after a restart, or after it dropped out of the 64 idle Teams kept in
  memory. The file is validated strictly: exact fields and version, matching names, every flag and
  chest checked as the wire handlers check it, receipts checked like live pickup claims, and a size
  limit of 8 MiB (or the `--state-max-mb` cap if lower). One entry that this build no longer accepts
  (for example a flag or chest whose catalogue entry changed in an update) is dropped alone with a
  `state: dropped ...` log line, and the rest loads; the original file is first copied to
  `<name>.json.bad`. A corrupt, truncated, oversized or foreign file is moved to `<name>.json.bad`
  with a `state: ignored ...` log line, and the Team starts empty. An existing `.bad` is never
  replaced (the next one is `.bad.2`, `.bad.3`, ...; numbers only rise) and only the three newest
  per file are kept; if the copy cannot be made, the relay does not save over that file. `.bad`
  files are left for the operator: restore one by renaming it back while the relay is stopped.
- **Names that are not valid UTF-8.** Room and Team names group byte-exact. A file saved by an older
  relay under such a name's lossy (U+FFFD) text is adopted once by a Team with no file of its own;
  its first save writes its own file and the old one is kept as `<name>.json.legacy`. A valid name
  that holds U+FFFD records its raw bytes (`raw`) in its file, so an invalid name never adopts it;
  files of such names written before this are unmarked until their next save.
- **Same answers as without a restart.** Flags still OR-merge exactly as before, and a late
  joiner's world replay is identical to one from a relay that never restarted. Pickup receipts are
  written but not revived on load: the relay ends an area's receipts when the last teammate leaves
  it, so a Team with nobody connected holds none on a relay that never restarted either. Only the
  saved epoch counter continues, so new areas get the epochs they would have had. A crash inside
  the write interval, or a Team with no file, restarts from the last saved counter.
- **Failed writes.** A write that fails (a locked file, a full disk) is logged and retried after the
  interval. A Team whose state is over the size limit is logged and not written.
- **Housekeeping.** Expiry and the caps run at startup, hourly and after each write. They remove
  the oldest files first and never touch a Team with a connected player. Files the relay did not
  write (any name other than `<64 hex>.json`) are left alone.

Back the directory up like any save data. Deleting a Team's file while the relay is stopped
resets that Team's shared progress on the relay; each player's own save is not affected.

The Multiplayer tab includes host/relay round trip, last-packet age and send-queue size for
connection diagnosis.

For a connection check without game files, run `client/build/network_check HOST:7623 ROOM TEAM --udp`
on Linux, or `sst-network-check.exe HOST:7623 ROOM TEAM --udp` from the Windows ZIP. Omit Room and
Team when blank. The optional UDP result reports bidirectional reachability or TCP fallback.
`scripts/avatar-peers.py --udp` can exercise three simulated teammates alongside one game;
these simulated peers do not play quests or prove a four-person campaign.

When stuck, use Multiplayer > **Resync and reload area**. The host first confirms its cached
shared progress; recovery then waits for queued progress and rewards, and for normal gameplay.
Full-pouch, shop and choice rewards stay queued. Close the map or inventory and return from
temporary inventory; bosses and trials remain local. If a request times out or the connection
changes, a late reply cannot reload you; request again when the connection is stable.
