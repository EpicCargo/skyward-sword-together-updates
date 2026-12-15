#!/usr/bin/env python3
"""Fetch the launcher publishing prerequisites into .deps/sst-launcher/ from official URLs.

Every download is checked against scripts/publish-deps.json (SHA256 and size, then the
SHA256 of the extracted tree) and moved into place only after all checks passed. A run
with everything already in place downloads nothing. An install that differs from its pin
is refused; --replace swaps it for the pinned one.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import stat
import sys
import tarfile
import tempfile
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]
PINS = ROOT / 'scripts/publish-deps.json'
# Official sources only: GitHub CLI releases, python.org FTP, curl.se dated CA extracts.
OFFICIAL = (re.compile(r'https://github\.com/cli/cli/releases/download/v[0-9.]+/[A-Za-z0-9._-]+'),
            re.compile(r'https://www\.python\.org/ftp/python/[0-9.]+/[A-Za-z0-9._-]+'),
            re.compile(r'https://curl\.se/ca/cacert-\d{4}-\d{2}-\d{2}\.pem'))
FORMATS = {'tar.gz', 'zip', 'file'}


class PublishDepsError(Exception):
    pass


def sha256_file(path):
    with open(path, 'rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def tree_digest_of(files):
    """SHA256 over 'sha256  path' lines of a {posix path: sha256} map, sorted by path."""
    return hashlib.sha256(''.join(f'{files[name]}  {name}\n' for name in sorted(files)).encode()).hexdigest()


def tree_files(folder):
    """{posix path: sha256} of every regular file; links and special files are refused."""
    files = {}
    for current, dirs, names in os.walk(folder, followlinks=False):
        for name in dirs + names:
            path = Path(current) / name
            if path.is_symlink() or not (path.is_dir() or path.is_file()):
                raise PublishDepsError(f'{path} is a link or special file.')
        for name in names:
            path = Path(current) / name
            files[path.relative_to(folder).as_posix()] = sha256_file(path)
    return files


def validate_pins(pins):
    if not isinstance(pins, dict) or pins.get('schema') != 1 or pins.get('dest') != '.deps/sst-launcher':
        raise PublishDepsError('publish-deps.json must have schema 1 and dest .deps/sst-launcher.')
    entries = pins.get('deps')
    if not isinstance(entries, dict) or not entries:
        raise PublishDepsError('publish-deps.json lists no deps.')
    for name, entry in entries.items():
        def bad(why):
            return PublishDepsError(f'publish-deps.json {name}: {why}')
        if not isinstance(entry, dict):
            raise bad('must be an object')
        if not isinstance(entry.get('url'), str) or not any(p.fullmatch(entry['url']) for p in OFFICIAL):
            raise bad('url is not an official pinned download URL')
        if entry.get('format') not in FORMATS:
            raise bad('unknown format')
        for key in ('sha256', *(('tree_sha256',) if entry['format'] != 'file' else ())):
            if not isinstance(entry.get(key), str) or not re.fullmatch(r'[0-9a-f]{64}', entry[key]):
                raise bad(f'{key} must be 64 lowercase hex digits')
        if not isinstance(entry.get('size'), int) or entry['size'] <= 0:
            raise bad('size must be a positive integer')
        target = entry.get('target')
        if not isinstance(target, str) or not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9._-]*', target):
            raise bad('target must be a plain name inside .deps/sst-launcher')
        root = entry.get('root', '')
        if not isinstance(root, str) or (root and not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9._-]*/', root)):
            raise bad('root must be empty or one folder name ending in /')
        executables = entry.get('executables', [])
        if not isinstance(executables, list) or not all(isinstance(e, str) and safe_name(e) for e in executables):
            raise bad('executables must be relative paths')
        if not isinstance(entry.get('pin_source'), str) or not entry['pin_source'].strip():
            raise bad('pin_source must say where the pin came from')
    return pins


def load_pins(path=PINS):
    try:
        return validate_pins(json.loads(Path(path).read_text(encoding='utf-8')))
    except (OSError, ValueError) as error:
        raise PublishDepsError(f'{path} is missing or unreadable: {error}') from None


def safe_name(name):
    """A relative POSIX member path with no '..', drive, backslash or empty part; else None."""
    if not name or '\\' in name or ':' in name or '\x00' in name or name.startswith('/'):
        return None
    parts = PurePosixPath(name).parts
    if not parts or any(part in ('', '.', '..') for part in parts):
        return None
    return '/'.join(parts)


def target_path(root, entry):
    return Path(root) / '.deps/sst-launcher' / entry['target']


def check_installed(root, name, pins=None):
    """None when dep `name` is in place exactly as pinned, else a sentence saying what is wrong."""
    pins = validate_pins(pins) if pins is not None else load_pins()
    entry = pins['deps'][name]
    path = target_path(root, entry)
    hint = 'run scripts/fetch-publish-deps.py'
    if path.is_symlink() or not path.exists():
        return f'{path} is missing ({hint})'
    if entry['format'] == 'file':
        if not path.is_file() or sha256_file(path) != entry['sha256']:
            return f'{path} differs from its pin in scripts/publish-deps.json ({hint} --replace)'
        return None
    try:
        actual = tree_digest_of(tree_files(path)) if path.is_dir() else None
    except PublishDepsError:
        actual = None
    if actual != entry['tree_sha256']:
        return f'{path} differs from its pin in scripts/publish-deps.json ({hint} --replace)'
    for relative in entry.get('executables', []):
        if not os.stat(path / relative).st_mode & stat.S_IXUSR:
            return f'{path / relative} is not executable ({hint} --replace)'
    return None


def download(url, path, size):
    """Stream `url` to `path`; at most size+1 bytes are read so an oversized reply fails the size check."""
    request = urllib.request.Request(url, headers={'User-Agent': 'sst-fetch-publish-deps'})
    with urllib.request.urlopen(request, timeout=60) as response, open(path, 'wb') as out:
        if not response.geturl().startswith('https://'):
            raise PublishDepsError(f'{url} redirected to a non-HTTPS location.')
        remaining = size + 1
        while remaining > 0:
            chunk = response.read(min(1 << 20, remaining))
            if not chunk:
                break
            out.write(chunk)
            remaining -= len(chunk)


def extract(entry, archive, folder):
    """Unpack only regular files below entry['root'] into folder; anything else is refused."""
    root = entry.get('root', '')
    executables = set(entry.get('executables', []))
    if entry['format'] == 'tar.gz':
        with tarfile.open(archive, 'r:gz') as tar:
            for info in tar:
                if info.isdir():
                    continue
                if not info.isfile():
                    raise PublishDepsError(f'{entry["target"]}: archive member {info.name} is a link or special file.')
                name = safe_name(info.name)
                if name is None or not name.startswith(root):
                    raise PublishDepsError(f'{entry["target"]}: unsafe archive member {info.name}.')
                write_member(folder, name[len(root):], tar.extractfile(info), name[len(root):] in executables)
    else:
        with zipfile.ZipFile(archive) as z:
            for info in z.infolist():
                if info.is_dir():
                    continue
                name = safe_name(info.filename)
                if name is None or not name.startswith(root) or stat.S_ISLNK(info.external_attr >> 16):
                    raise PublishDepsError(f'{entry["target"]}: unsafe archive member {info.filename}.')
                with z.open(info) as source:
                    write_member(folder, name[len(root):], source, name[len(root):] in executables)


def write_member(folder, relative, source, executable):
    if not safe_name(relative):
        raise PublishDepsError(f'unsafe archive member {relative!r}.')
    path = folder / relative
    if path.exists():
        raise PublishDepsError(f'duplicate archive member {relative}.')
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, 'wb') as out:
        shutil.copyfileobj(source, out, 1 << 20)
    path.chmod(0o755 if executable else 0o644)


def install(root, name, entry, download, replace):
    """Download, verify and move one dep into place; on any failure nothing at the target changes."""
    dest = Path(root) / '.deps/sst-launcher'
    dest.mkdir(parents=True, exist_ok=True)
    target = target_path(root, entry)
    with tempfile.TemporaryDirectory(prefix=f'.fetch-{name}-', dir=dest) as temporary:
        temporary = Path(temporary)
        blob = temporary / 'download'
        download(entry['url'], blob, entry['size'])
        size, digest = blob.stat().st_size, sha256_file(blob)
        if size != entry['size'] or digest != entry['sha256']:
            raise PublishDepsError(f'{name}: {entry["url"]} does not match its SHA256/size pin '
                                   f'(got {digest}, {size} bytes); nothing was installed.')
        if entry['format'] == 'file':
            staged = blob
            staged.chmod(0o644)
        else:
            staged = temporary / 'tree'
            staged.mkdir()
            try:
                extract(entry, blob, staged)
            except (tarfile.TarError, zipfile.BadZipFile, OSError) as error:
                raise PublishDepsError(f'{name}: archive could not be unpacked: {error}') from None
            if tree_digest_of(tree_files(staged)) != entry['tree_sha256']:
                raise PublishDepsError(f'{name}: the unpacked files differ from tree_sha256 in publish-deps.json; '
                                       'nothing was installed.')
            staged.chmod(0o755)
        old = temporary / 'old'
        if target.exists() or target.is_symlink():
            if not replace:
                raise PublishDepsError(f'{target} differs from its pin; move it away or run with --replace.')
            target.rename(old)
        try:
            staged.rename(target)
        except OSError:
            if old.exists() or old.is_symlink():
                old.rename(target)
            raise


def fetch_all(root=ROOT, pins=None, download=download, replace=False):
    pins = pins if pins is not None else load_pins()
    report = {}
    for name, entry in pins['deps'].items():
        problem = check_installed(root, name, pins)
        if problem is None:
            report[name] = 'already pinned'
            continue
        target = target_path(root, entry)
        if (target.exists() or target.is_symlink()) and not replace:
            raise PublishDepsError(f'{problem}. Nothing was changed; move it away or run with --replace.')
        install(root, name, entry, download, replace)
        if check_installed(root, name, pins) is not None:
            raise PublishDepsError(f'{name}: installed files do not verify.')
        report[name] = 'fetched'
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--replace', action='store_true', help='replace installs that differ from their pins')
    args = parser.parse_args()
    for name, state in fetch_all(replace=args.replace).items():
        print(f'{name}: {state}')


if __name__ == '__main__':
    try:
        main()
    except PublishDepsError as error:
        sys.exit('fetch-publish-deps.py: ' + str(error))
