Skyward Sword Together — Update & Play
Last reviewed 2026-12-12 (protocol 47). Current status: COOP-REMAINING.md.

Players
Extract the entire SST-Launcher-Windows.zip once and open SST Update and Play.exe.
On Linux, extract SST-Launcher-Linux.zip and open Start SST.sh (Python3 required).
The local launcher page has Update & Play, Play without updating, Open game setup,
and Go back to previous version. Choose the prepared game folder once; game files and game
code libraries are never included. First Windows setup happens in the native SST
window using the bundled compiler. No Python installation or GitHub account is
needed on Windows.

To retain older Windows SST data, choose the existing extracted SST folder containing
skyrecomp.ini and save/ as the save/settings folder. The updater does not move or
delete it. Do not choose a managed versions/ folder for game files or saves.
Linux defaults to the existing ~/.local/share/skyward-sword-together data location.

The launcher offers 1, 2, 4 or 8 compiler jobs under Game folder & settings. It defaults
to one compiler to keep memory use down. Suggested starting points: 8 GB RAM -> 1,
16 GB -> 2, 32 GB or more -> 4. More jobs also need enough CPU cores and available
memory; reduce the setting if the PC struggles. The advanced 8-job choice is for
32 GB+ PCs with at least 8 logical processors and enough available memory. More
jobs do not accelerate every stage: reading/code generation, a slow final file
and linking can still limit speed. Eight jobs have not been speed-benchmarked.
Save settings before Open game
setup. The choice applies when SST next starts, not to an already running build.
Existing completed game libraries are reused. If setup is interrupted normally,
completed objects with matching stamps can be reused from the same game's
.gamebuild folder; preserve that folder. No speedup factor has been benchmarked.

For co-op, use Settings -> Video -> Frame rate -> 60 FPS on every PC. The only
two-PC internet playtest so far (2026-10-29, an old build long before protocol 47)
reported improved running/stamina timing and smoother remote movement at 60 FPS.
No two-PC internet session has been run with current builds yet. Experimental
120 FPS is not validated for multiplayer.
Small pots share pickup, carry, put-down, throw and break (seen live). Normal
barrels and big pots use the same path: barrel carry was seen live once, big pots
are not verified live, and quest barrels stay local. Supported fixed
pickups disappear for everyone and reward only their collector. Dynamic drops and
many other object types are unfinished. A controlled Linux test verified independent
remote body animations and visible hands in the tested outfit. Other outfits and
independent sword equipment remain incomplete.

For room-code play, close the game first. The host clicks Host & Play and shares the
six-character code; friends enter it and click Join & Play. No router forwarding,
VPN, GitHub account or Cloudflare account is needed for this mode. Leave the launcher
running while playing; closing its browser tab is fine. Leave room or Close launcher
ends that online connection while the game can continue offline. Rooms expire after
six hours, and the free testing service has daily limits. A new room requires
starting from the launcher again. Existing direct Host/Join remains available.

The update channel is:
https://github.com/EpicCargo/skyward-sword-together-updates/releases/latest/download/sst-updates.json

The initial bundle includes a verified runtime. Future versions can download only
changed files when a compatible patch exists. Otherwise a full runtime is fetched
automatically. The old runtime remains available for rollback. Rollback never alters
or restores game saves. Keep the same runtime build/protocol as your friends.
Play without updating is available when the update server is offline. Room-code play uses
the configured SST online service; an update-channel outage does not erase saves.
If launcher-state.json (the installed-version record) is damaged, the launcher moves it to
launcher-state.json.damaged-<time>, starts with no install record and says so once; Update &
Play then installs the latest build again. A record that is only locked is left alone. Update
lists with NaN/Infinity or out-of-range numbers are rejected.

Publisher (after an SST batch has passed native verification)
One command builds the feed, full packages, small patch and fresh launcher bundles,
then publishes a draft release and makes it live after every asset is uploaded:

python3 launcher/release.py --verification-dir build/verification/YOUR-VERIFIED-BATCH --id YYYY.MM.DD-YOUR-BUILD --sequence YOUR-MONOTONIC-NUMBER --out build/updates/YOUR-NEW-OUTPUT --publish

Prerequisites: build/SST-Update-and-Play.exe, copied from the CI windows-runtime artifact (CI
builds it twice from launcher/bootstrap_windows.c and requires identical bytes: pinned
llvm-mingw 20261020, x86_64-w64-mingw32-clang -O2 -municode -mwindows -Wl,--no-insert-timestamp;
release.py refuses --publish unless it matches the verification's tested-binaries.json), the
pinned publishing tools in .deps/sst-launcher/ and the Linux runtime engine/build/skyrecomp.
Get the pinned tools with: python3 scripts/fetch-publish-deps.py
It downloads GitHub CLI 2.103.3, the Python 3.14.10 embeddable ZIP (python-windows) and a dated
curl.se CA bundle (ca-bundle.pem) from their official URLs, checks each against the SHA256 pins in
scripts/publish-deps.json and moves it into place only when every check passed. A second run
downloads nothing; an install that differs from its pin is refused (--replace swaps it).
build_bundle.py refuses a CA bundle or embedded Python that differs from its pin, so the launcher
ZIP bytes depend on the pins, not on this machine's CA store. To move to a newer CA bundle, edit
the url, sha256 and size of ca-bundle in publish-deps.json from curl.se's .sha256 file.
The verification folder comes from scripts/make-verification.py (CI artifact, live-queue
summary.json and the ZIP from build-windows.py --package-only --runtime-dir); the full numbered
sequence is in docs/windows-testing.md, Release sequence.
Omit --publish to prepare everything locally. Never reuse a published output folder
or tag. The script checks the input ZIP and Linux binary against saved verification.
It reuses GitHub CLI authorization; it never stages, commits or pushes this worktree.
Only public runtime/tools/source packages go into the release directory. Keep game
assets, keys, generated game libraries, saves, journals and local settings out.
Packages are reproducible: the same inputs give the same ZIP bytes (members use
1980-01-01 or SOURCE_DATE_EPOCH, and mode 0644 or 0755). READ-ME-FIRST.txt in the
launcher ZIPs is docs/playing.md as plain text; edit that file, not build_bundle.py.

Implementation/limits
Standard-library Python server bound only to 127.0.0.1; random per-window token and
same-origin checks protect actions. HTTPS is required for online update sources;
loopback HTTP is allowed for tests. Download and per-file SHA256 checks, path and
symlink rejection, versioned staging and atomic active-version switches preserve
previous installs. No package can target user data through the managed update path.
This is a testing launcher. Windows PE logic/bootstrap are tested under Wine. Two full
game clients have been played on one native Windows PC; a two-PC internet session
with current builds and complete campaign play remain unverified.
