Skyward Sword Together (SST) game package, protocol47, SkyRecomp 2.0.2

What this is
This folder is one SST version: the co-op build of SkyRecomp (skyrecomp.exe on Windows,
skyrecomp on Linux), the network helpers sst-session-host and sst-network-check, the
files that build the game code library on first setup, and notices.
It contains no console keys, game files, precompiled game code or saves.
SST is an experimental co-op prototype; use a backed-up save.

How to play
Players normally do not open this folder. Open SST Update and Play.exe (Linux: Start SST.sh)
from the SST launcher ZIP and press Update & Play. The launcher installs and updates this
package, starts the game and offers Host & Play, Join & Play and Connect by address.
READ-ME-FIRST.txt next to the launcher (docs/playing.md in the source) is the player guide.

The game folder
Choose your own prepared Skyward Sword HD v1.0.0 folder: it must hold an exefs folder with
main, sdk, subsdk0 and subsdk1 inside and a packed romfs.bin next to it. See "The game folder"
in READ-ME-FIRST.txt (docs/playing.md). SST never includes or downloads game files.

Protocol
Everyone must use protocol47. Everyone in a session needs the same SST build; a different
build is refused with "Update the mod: protocol mismatch (you N, host M)". Update & Play
fetches the current build. Hosting by address uses TCP 7623 (required) and UDP 7623
(optional movement; TCP is used automatically when UDP is blocked). See docs/hosting.md
in the SST source.

Logs and diagnostics
- In the launcher, Report a problem > Save diagnostics writes one ZIP with game-launch.log,
  skyrecomp.log, the launcher log, version and protocol, and basic PC info. Saves and game
  files are never included and nothing is uploaded. Save it before starting the game again,
  because skyrecomp.log starts over on each launch.
- In the game, ESC > Developer > Copy diagnostics copies a connection report to the clipboard.
- sst-network-check checks a host before playing; add --udp to check the movement channel.

Troubleshooting and support
- "If the first start fails" in READ-ME-FIRST.txt covers folder permissions, long paths,
  OneDrive, antivirus, the game folder, the update server and missing Windows components.
- Use Settings > Video > Frame rate > 60 FPS on every PC for co-op.
- Report bugs as "Reporting a bug" in READ-ME-FIRST.txt describes, with the diagnostics ZIP,
  to whoever runs your group's builds.
- Known limits: "Known limits and untested areas" in READ-ME-FIRST.txt. Separate-PC internet
  play and a full co-op campaign are still untested.

Advanced: run skyrecomp.exe directly
Still supported for testing without the launcher (room codes need the launcher). Open
skyrecomp.exe, choose the prepared game folder and use Set up game files; first setup can
take tens of minutes and later starts reuse skygame.dll. Then press PLAY, open
ESC > Multiplayer and use Host game or Join game with the host's address and port 7623.
Started this way, saves and settings stay next to skyrecomp.exe unless LARECOMP_DATA_ROOT
names another folder. Test details: docs/windows-testing.md in the SST source.
