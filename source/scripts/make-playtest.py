#!/usr/bin/env python3
"""Assemble a self-contained Windows playtest folder (and optional ZIP).

Inputs:
  --ci-artifact       a CI Windows runtime artifact folder (must contain skyrecomp.exe)
  --previous-runtime  a previous portable runtime version folder; everything in it except
                      skyrecomp.exe is copied (DLLs, fonts, licenses, skygen, gamelib-src, ...)
  --game-dir          the Windows path of the player's own game files, written into the .bat

Output layout:
  <output>/Play SST.bat          sets LARECOMP_DATA_ROOT/SETTINGS/SAVE_DIR to profile\\
  <output>/READ-ME.txt
  <output>/PLAYTEST-MANIFEST.json sha256 of every file, verified after copying
  <output>/profile/saves/        empty; saves are separate from any normal install
  <output>/runtime/...           previous support files + the CI skyrecomp.exe
  <output>/ci-receipt/...        the CI artifact's receipts and licenses, if present

Game files are never included: romfs/exefs folders, skygame.dll, save folders and
console dump formats are skipped wherever they appear. The output folder (and ZIP)
must not exist yet; the folder is built under a temporary name and renamed at the end,
so a failure leaves nothing behind. No game, compiler or network access is used.
"""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path, PureWindowsPath
import re
import shutil
import sys
import tempfile
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import package_guard  # noqa: E402

RUNTIME_EXE = 'skyrecomp.exe'
BAT_NAME = 'Play SST.bat'
README_NAME = 'READ-ME.txt'
MANIFEST_NAME = 'PLAYTEST-MANIFEST.json'
CI_RECEIPTS = ('BUILD-RECEIPT.json', 'ARTIFACT-SHA256.json', 'README-ci.txt')
CI_RUNTIME_FILES = (RUNTIME_EXE, 'skyrecomp.dll.a')

# Anything matching these is game data or player data and is never copied.
EXCLUDED_DIRS = re.compile(r'^(romfs|exefs|saves?|save_\d+|private-game)$', re.I)
# Only at the top of the previous runtime: a player's profile folder. (Nested folders
# with this name, such as the compiler's clang/include/profile headers, are kept.)
TOP_LEVEL_EXCLUDED_DIRS = {'profile'}
EXCLUDED_FILES = {'skygame.dll', 'skygame.pdb', 'skyrecomp.ini'}
EXCLUDED_SUFFIXES = {'.nsp', '.xci', '.nca', '.nso', '.nro', '.sav', '.arc', '.lz'}

DEFAULT_WHATS_NEW = """\
- Streamed skeletons: each player now sends their real Link pose, so other players
  should show their own walking, idle, carrying, sword and hand poses instead of a
  replay of your own. Standing still should no longer cause head nodding.
- First person: other players should stay visible while you aim or look around in
  first person. This part is still being fixed; please report what you see.
- Enemies: a follower's game keeps the enemy's own animation and only nudges it back
  into sync instead of overwriting its movement every frame.
- Networking: reconnect backoff, full-session retries and player ID reuse were fixed
  after a long automated connect/disconnect soak test.
"""

DEFAULT_CHECKS = """\
- The other player walking, running and standing still (no head nodding).
- The other player carrying a pot: arms should hold it, the pot should not float.
- Sword swings and hand shapes while moving.
- Go into first person (aim or look around): the other player should stay visible.
- Enemies you fight together: do they look less stiff and stay in roughly the same place?
- Anything that disconnects, freezes or crashes: note the time and what you were doing.
"""


class PlaytestError(Exception):
    pass


def sha256(path):
    digest = hashlib.sha256()
    with open(path, 'rb') as stream:
        for block in iter(lambda: stream.read(1 << 20), b''):
            digest.update(block)
    return digest.hexdigest()


def excluded(relative):
    """Return a reason string if this relative path is game/player data, else None."""
    parts = relative.parts
    if len(parts) > 1 and parts[0].lower() in TOP_LEVEL_EXCLUDED_DIRS:
        return 'player profile folder ' + parts[0]
    for part in parts[:-1]:
        if EXCLUDED_DIRS.match(part):
            return 'game or save folder ' + part
    name = parts[-1].lower()
    if name in EXCLUDED_FILES:
        return 'game or settings file'
    if Path(name).suffix in EXCLUDED_SUFFIXES:
        return 'game data file type'
    return None


def walk_files(root):
    """Yield (relative path, absolute path) for regular files; refuse links."""
    for current, dirs, files in os.walk(root, followlinks=False):
        current = Path(current)
        for name in sorted(dirs):
            if (current / name).is_symlink():
                raise PlaytestError('Refusing symlinked folder: ' + str(current / name))
        dirs.sort()
        for name in sorted(files):
            path = current / name
            if path.is_symlink() or not path.is_file():
                raise PlaytestError('Refusing link or special file: ' + str(path))
            yield path.relative_to(root), path



def source_date():
    """SOURCE_DATE_EPOCH as a UTC datetime, or None when unset."""
    epoch = os.environ.get('SOURCE_DATE_EPOCH', '')
    return datetime.datetime.fromtimestamp(int(epoch), datetime.timezone.utc) if epoch.isdigit() else None


def zip_add(archive, name, data):
    """Write a ZIP member with no build-machine metadata (fixed time and mode) so output is reproducible."""
    created = source_date()
    stamp = max(created.timetuple()[:6], (1980, 1, 1, 0, 0, 0)) if created else (1980, 1, 1, 0, 0, 0)
    info = zipfile.ZipInfo(name, stamp)
    info.create_system = 3
    info.external_attr = ((0o40755 << 16) | 0x10) if name.endswith('/') else (0o100644 << 16)
    archive.writestr(info, data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=6)


def copy_verified(source, target, manifest, key, origin):
    target.parent.mkdir(parents=True, exist_ok=True)
    expected = sha256(source)
    shutil.copyfile(source, target)
    actual = sha256(target)
    if actual != expected:
        raise PlaytestError('Copy verification failed for ' + key)
    manifest[key] = dict(sha256=actual, bytes=target.stat().st_size, source=origin)


def check_game_dir(text):
    if not text or text != text.strip():
        raise PlaytestError('--game-dir must be a non-empty path without surrounding spaces')
    if any(c in text for c in '"%!\r\n\t') or any(ord(c) < 32 for c in text):
        raise PlaytestError('--game-dir must not contain quotes, %, ! or control characters')
    windows = PureWindowsPath(text)
    if not (windows.drive and windows.root):
        raise PlaytestError('--game-dir must be an absolute Windows path such as D:\\Games\\SSHD')
    result = str(windows)
    if result.endswith('\\'):
        # "D:\" would end the quoted --play argument with \" and break argument parsing.
        raise PlaytestError('--game-dir must be a folder, not a drive root')
    return result


def bat_text(label, game_dir):
    lines = [
        '@echo off',
        'rem Skyward Sword Together - playtest build ' + label,
        'rem Uses its own profile folder; your normal SST install and saves are untouched.',
        'setlocal',
        'set "HERE=%~dp0"',
        'set "LARECOMP_DATA_ROOT=%HERE%profile"',
        'set "LARECOMP_SETTINGS=%HERE%profile\\skyrecomp.ini"',
        'set "LARECOMP_SAVE_DIR=%HERE%profile\\saves"',
        'set "GAME=' + game_dir + '"',
        'rem If your game files are somewhere else, change the GAME line above.',
        'rem No parenthesized blocks below: a ) or & in a path must not end a block early.',
        'if not exist "%HERE%runtime\\' + RUNTIME_EXE + '" goto :noruntime',
        'if not exist "%GAME%\\" goto :nogame',
        'if not exist "%HERE%profile\\saves" mkdir "%HERE%profile\\saves"',
        'cd /d "%HERE%profile"',
        '"%HERE%runtime\\' + RUNTIME_EXE + '" --play "%GAME%"',
        'endlocal & exit /b %ERRORLEVEL%',
        ':noruntime',
        'echo "runtime\\' + RUNTIME_EXE + '" is missing. Extract the whole playtest folder first.',
        'pause',
        'endlocal & exit /b 1',
        ':nogame',
        'echo Game folder not found: "%GAME%"',
        'echo Edit the GAME line in this file to point at your own game files.',
        'pause',
        'endlocal & exit /b 1',
    ]
    return '\r\n'.join(lines) + '\r\n'


def readme_text(label, whats_new, checks, exe_hash, source_commit):
    commit = source_commit or 'unknown (no BUILD-RECEIPT.json in the CI artifact)'
    text = f"""\
SST playtest {label}

This folder is a separate test copy of Skyward Sword Together. It does not change
your normal SST install. Game files are NOT included: you need your own game files.

What's new
{whats_new.rstrip()}

How to start
1. Double-click "{BAT_NAME}". If it says the game folder was not found, open the .bat
   in Notepad and change the GAME line to your own game folder.
2. Saves are separate: this build uses profile\\saves next to the .bat, not your
   normal saves. To use an existing save, COPY (do not move) your save folder into
   profile\\saves first and keep a backup. Do not start a New Game over a save you care about.

How to host or join
- Both players open ESC > Multiplayer and use the same Room and Team values.
- The host presses Host game (default port 7623, TCP; allow UDP on the same port too).
- The friend enters the host's reachable address, for example 192.168.1.50:7623,
  and presses Join game. Across the internet use a VPN or a forwarded port.
- Load your own saves and go to the same area to see each other.
- Set Settings > Video > Frame rate > 60 FPS on both PCs.

Both players need this same build
Everyone must run this exact playtest folder (same runtime\\{RUNTIME_EXE}). Older
builds may still connect, but they show the old avatars and miss these fixes.
runtime\\{RUNTIME_EXE} sha256: {exe_hash}
Source commit: {commit}

What to check
{checks.rstrip()}

This is an experimental test build. PLAYTEST-MANIFEST.json lists the sha256 of every
file in this folder so both players can confirm they have the same copy.
"""
    return text.replace('\n', '\r\n')


def guard(path, pii=None):
    """Refuse game data, keys, saves and personal paths in the playtest.

    The .bat and manifest intentionally carry the tester-chosen --game-dir, so
    personal-path findings in those two files are warnings; everything copied
    into runtime/ and ci-receipt/ must be free of them.
    """
    path = Path(path)
    try:
        if pii is not None:
            package_guard.enforce(path, pii=pii, label='Playtest ZIP')
            return
        for child in sorted(path.iterdir()):
            chosen = 'warn' if child.name in (BAT_NAME, MANIFEST_NAME) else 'fail'
            package_guard.enforce(child, pii=chosen, label='Playtest ' + child.name)
    except package_guard.PackageGuardError as error:
        raise PlaytestError(str(error)) from None


def read_optional_text(path, fallback):
    if path is None:
        return fallback
    return Path(path).read_text(encoding='utf-8')


def build(args):
    ci = Path(args.ci_artifact).resolve()
    previous = Path(args.previous_runtime).resolve()
    output = Path(args.output).absolute()
    game_dir = check_game_dir(args.game_dir)
    label = args.label
    if not re.fullmatch(r'[A-Za-z0-9._ -]{1,64}', label):
        raise PlaytestError('--label may only use letters, digits, space, dot, dash and underscore')
    if not (ci / RUNTIME_EXE).is_file() or (ci / RUNTIME_EXE).is_symlink():
        raise PlaytestError('CI artifact has no regular ' + RUNTIME_EXE + ': ' + str(ci))
    if not previous.is_dir():
        raise PlaytestError('Previous runtime folder not found: ' + str(previous))
    if os.path.lexists(output):
        raise PlaytestError('Refusing to overwrite existing output: ' + str(output))
    zip_path = output.with_name(output.name + '.zip') if args.zip else None
    if zip_path is not None and os.path.lexists(zip_path):
        raise PlaytestError('Refusing to overwrite existing ZIP: ' + str(zip_path))
    resolved_output = output.resolve()
    for source in (ci, previous):
        if resolved_output == source or source in resolved_output.parents or resolved_output in source.parents:
            raise PlaytestError('Output must not overlap an input folder: ' + str(source))
    whats_new = read_optional_text(args.whats_new, DEFAULT_WHATS_NEW)
    checks = read_optional_text(args.checks, DEFAULT_CHECKS)

    # Check the CI binary against its own inventory before anything is written.
    ci_inventory = {}
    if (ci / 'ARTIFACT-SHA256.json').is_file():
        ci_inventory = json.loads((ci / 'ARTIFACT-SHA256.json').read_text())
        listed = ci_inventory.get(RUNTIME_EXE)
        if listed is not None and listed != sha256(ci / RUNTIME_EXE):
            raise PlaytestError('CI ' + RUNTIME_EXE + ' does not match ARTIFACT-SHA256.json')
    source_commit = None
    if (ci / 'BUILD-RECEIPT.json').is_file():
        receipt = json.loads((ci / 'BUILD-RECEIPT.json').read_text())
        if isinstance(receipt, dict):
            for key in ('source_commit', 'commit', 'head'):
                if isinstance(receipt.get(key), str):
                    source_commit = receipt[key]
                    break

    output.parent.mkdir(parents=True, exist_ok=True)
    staging = Path(tempfile.mkdtemp(prefix='.' + output.name + '.partial-', dir=output.parent))
    files, skipped = {}, []
    try:
        runtime = staging / 'runtime'
        runtime.mkdir()
        ci_names = {name.lower() for name in CI_RUNTIME_FILES if (ci / name).is_file()}
        for relative, path in walk_files(previous):
            key = 'runtime/' + relative.as_posix()
            if len(relative.parts) == 1 and relative.name.lower() in ci_names:
                skipped.append(dict(path=key, reason='replaced by CI artifact'))
                continue
            reason = excluded(relative)
            if reason:
                skipped.append(dict(path=key, reason=reason))
                continue
            copy_verified(path, runtime / relative, files, key, 'previous-runtime')
        for name in CI_RUNTIME_FILES:
            if (ci / name).is_file():
                copy_verified(ci / name, runtime / name, files, 'runtime/' + name, 'ci-artifact')
        for name in CI_RECEIPTS:
            if (ci / name).is_file():
                copy_verified(ci / name, staging / 'ci-receipt' / name, files, 'ci-receipt/' + name, 'ci-artifact')
        if (ci / 'licenses').is_dir():
            for relative, path in walk_files(ci / 'licenses'):
                key = 'ci-receipt/licenses/' + relative.as_posix()
                copy_verified(path, staging / key, files, key, 'ci-artifact')
        (staging / 'profile' / 'saves').mkdir(parents=True)

        exe_hash = files['runtime/' + RUNTIME_EXE]['sha256']
        (staging / BAT_NAME).write_bytes(bat_text(label, game_dir).encode('ascii'))
        (staging / README_NAME).write_bytes(readme_text(label, whats_new, checks, exe_hash, source_commit).encode('utf-8'))
        for name in (BAT_NAME, README_NAME):
            files[name] = dict(sha256=sha256(staging / name), bytes=(staging / name).stat().st_size, source='generated')

        # Final guard: nothing that looks like game or save data may be present.
        for relative, _ in walk_files(staging):
            if relative.parts[0] == 'profile':
                raise PlaytestError('Unexpected file in profile: ' + relative.as_posix())
            reason = excluded(relative) if relative.parts[0] == 'runtime' else None
            if reason or relative.name.lower() == 'skygame.dll':
                raise PlaytestError('Game data reached the output: ' + relative.as_posix())
            if relative.as_posix() not in files:
                raise PlaytestError('Unlisted file in output: ' + relative.as_posix())
            if sha256(staging / relative) != files[relative.as_posix()]['sha256']:
                raise PlaytestError('Checksum changed after copy: ' + relative.as_posix())

        guard(staging)

        manifest = dict(
            format='sst-playtest-1',
            label=label,
            runtime_sha256=exe_hash,
            source_commit=source_commit,
            # Folder names only: the manifest is shared with other players.
            ci_artifact=ci.name,
            previous_runtime=previous.name,
            game_dir=game_dir,
            note='Files from the previous runtime are copied unchanged; inventories inside it '
                 '(for example SHA256.txt or installed-manifest.json) still describe that earlier '
                 'version. This manifest is the authority for this folder. No game files or saves are included.',
            skipped=skipped,
            files=dict(sorted(files.items())),
        )
        created = source_date()
        if created is not None:
            # Only from SOURCE_DATE_EPOCH: the same inputs must give the same bytes.
            manifest['created_utc'] = created.strftime('%Y-%m-%dT%H:%M:%SZ')
        (staging / MANIFEST_NAME).write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
        if os.path.lexists(output):
            raise PlaytestError('Output appeared while building; refusing to overwrite: ' + str(output))
        os.rename(staging, output)
    except BaseException:
        shutil.rmtree(staging, ignore_errors=True)
        raise

    zip_hash = None
    if zip_path is not None:
        partial = zip_path.with_name('.' + zip_path.name + '.partial')
        try:
            with zipfile.ZipFile(partial, 'x', zipfile.ZIP_DEFLATED) as archive:
                for relative, path in walk_files(output):
                    zip_add(archive, (Path(output.name) / relative).as_posix(), path.read_bytes())
                for directory in ('profile', 'profile/saves'):
                    zip_add(archive, output.name + '/' + directory + '/', b'')
            with zipfile.ZipFile(partial) as archive:
                if archive.testzip() is not None:
                    raise PlaytestError('ZIP verification failed')
            # Game data recheck of the exact ZIP; personal info was checked per file above.
            guard(partial, pii='warn')
            if os.path.lexists(zip_path):
                raise PlaytestError('ZIP appeared while building; refusing to overwrite: ' + str(zip_path))
            os.rename(partial, zip_path)
        except BaseException:
            if os.path.lexists(partial):
                os.unlink(partial)
            raise
        zip_hash = sha256(zip_path)
    return dict(output=str(output), zip=str(zip_path) if zip_path else None, zip_sha256=zip_hash,
                runtime_sha256=exe_hash, files=len(files), skipped=len(skipped))


def parse(argv):
    parser = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    parser.add_argument('--ci-artifact', required=True, help='CI Windows runtime artifact folder (contains skyrecomp.exe)')
    parser.add_argument('--previous-runtime', required=True, help='previous portable runtime version folder')
    parser.add_argument('--game-dir', required=True, help='Windows path of the game files, written into the .bat')
    parser.add_argument('--output', required=True, help='new playtest folder (must not exist)')
    parser.add_argument('--label', default='playtest', help='short build label shown in the .bat and READ-ME')
    parser.add_argument('--zip', action='store_true', help='also write <output>.zip (must not exist)')
    parser.add_argument('--whats-new', help='UTF-8 text file replacing the default "What\'s new" list')
    parser.add_argument('--checks', help='UTF-8 text file replacing the default "What to check" list')
    return parser.parse_args(argv)


def main(argv=None):
    args = parse(argv)
    try:
        result = build(args)
    except PlaytestError as error:
        print('make-playtest: ' + str(error), file=sys.stderr)
        return 2
    print(json.dumps(result, indent=2))
    return 0


if __name__ == '__main__':
    sys.exit(main())
