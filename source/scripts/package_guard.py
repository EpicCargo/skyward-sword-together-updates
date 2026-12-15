#!/usr/bin/env python3
"""Refuse any SST package, ZIP or CI artifact that carries game data or personal paths.

Scans folders and ZIP files (nested ZIPs included) for:
  * game data, console dumps and saves, by path name and extension
    (romfs, exefs, skygame.dll, NSO/NRO/NCA/NSP/XCI, saves, shader caches);
  * file headers (NSO0, NRO0, PFS0, HFS0, XCI HEAD, decrypted NCA, IVFC,
    NCZ, NAX0, Yaz0/SARC/U8/BFRES/BNTX/MSBT/BARS/BFSAR/BFSTM/BWAV/BFSHA game formats, NPDM META);
  * the NX key file format (prod.keys / title.keys lines, whatever the name);
  * game libraries renamed away from skygame*/lasgame*, by the DLL name in their PE export table;
  * symlinks, special files, unsafe ZIP names and unreadable archives;
  * personal info in ZIP metadata too (archive and member comments, extra fields);
  * personal info: home folders such as /home/<name>/ or C:\\Users\\<name>\\ (also behind
    \\\\PC\\c$ admin shares, UNC hosts, \\\\wsl.localhost\\<distro>\\home, WSL drive mounts
    (\\\\wsl$\\<distro>\\mnt\\c\\Users, /mnt/c/Users), URL-encoded or in UTF-16 text, BOM-less
    UTF-16 runs anywhere in a file included), and email addresses in first-party text files (a file
    whose only NUL bytes are such UTF-16 runs still counts as text).

Encrypted NCA files carry no readable header; they are refused by name only, as are
the types in NAME_ONLY (no reliable signature, or a generic format). A Linux game
library (skygame.so) is also refused by name only: it is linked without a SONAME.
Exit status 0 means clean, 1 means at least one blocking finding. Reads only;
nothing is extracted to disk except a nested ZIP into a private temporary file.
"""
import argparse
import os
from pathlib import Path, PurePosixPath
import re
import stat
import struct
import sys
import tempfile
import zipfile

# Folder names that only ever hold game data, saves or game-derived output.
FORBIDDEN_DIRS = {
    'romfs', 'exefs', 'extracted', 'generated', 'generated-x86_64', 'generated-aarch64',
    'save', 'saves', 'savedata', 'sst-backups', 'private-game', 'keys', 'nand', 'sdmc',
    'shader-cache', 'shadercache', 'shader_cache', 'pipeline-cache', 'pipeline_cache',
    # Also refused by fetch-windows-support.py: game texture packs.
    'textures', 'texturepack', 'texturepacks',
}
# make-playtest.py's numbered save slots (save_0, save_1, ...).
FORBIDDEN_DIR_PATTERN = re.compile(r'^save_\d+$')
# Engine cache folders: cache/shaders, cache/spirv hold game-derived shaders.
FORBIDDEN_CACHE_CHILDREN = {'shaders', 'spirv', 'pipelines'}
FORBIDDEN_FILES = {
    'prod.keys', 'title.keys', 'dev.keys', 'console.keys', 'keys.txt', 'keys.dat',
    'romfs.bin', 'romfs_metadata.bin', 'main.npdm', 'vk_pipelines.bin', 'vk_pipelines.bin.tmp',
    # Player settings carry the player's own game folder path.
    'skyrecomp.ini',
}
FORBIDDEN_PREFIXES = ('skygame', 'lasgame')
FORBIDDEN_SUFFIXES = {
    '.nca', '.ncz', '.nso', '.nro', '.nsp', '.nsz', '.xci', '.xcz', '.nax0', '.keys', '.sav',
    '.npdm', '.bfres', '.bntx', '.szs', '.sarc', '.msbt', '.bars', '.bfsar', '.bfstm', '.bwav',
    '.bfsha', '.arc',
    # Also refused by make-playtest.py / fetch-windows-support.py: compressed game
    # archives (ObjectPack.arc.LZ), game textures and cutscene video.
    '.lz', '.dds', '.webm', '.mp4',
}
# (offset, magic, description)
MAGIC = (
    (0x0, b'NSO0', 'NSO executable header'),
    (0x10, b'NRO0', 'NRO executable header'),
    (0x0, b'PFS0', 'PFS0/NSP container header'),
    (0x0, b'HFS0', 'HFS0 container header'),
    (0x100, b'HEAD', 'XCI cartridge image header'),
    (0x200, b'NCA3', 'decrypted NCA header'),
    (0x200, b'NCA2', 'decrypted NCA header'),
    (0x200, b'NCA0', 'decrypted NCA header'),
    (0x0, b'IVFC', 'IVFC RomFS header'),
    (0x4000, b'NCZSECTN', 'NCZ compressed NCA'),
    (0x0, b'META', 'NPDM program metadata'),
    (0x0, b'Yaz0', 'Yaz0 compressed game file'),
    (0x0, b'SARC', 'SARC game archive'),
    (0x0, b'FRES', 'BFRES game model'),
    (0x0, b'BNTX', 'BNTX game texture'),
    (0x0, b'MsgStdBn', 'MSBT game text'),
    (0x40, b'NAX0', 'NAX0 encrypted SD content header'),
    (0x0, b'U\xaa8-', 'U8 game archive (.arc)'),
    (0x0, b'BARS', 'BARS game audio archive'),
    (0x0, b'FSAR', 'BFSAR game sound archive'),
    (0x0, b'FSTM', 'BFSTM game music stream'),
    (0x0, b'BWAV', 'BWAV game audio'),
    (0x0, b'FSHA', 'BFSHA game shader archive'),
)
# Forbidden types the guard refuses by name only, with the reason there is no content check.
NAME_ONLY = {
    '.nca': 'encrypted NCA has no readable header (a decrypted one is caught by NCA3/NCA2/NCA0)',
    '.sav': 'save files have no common header',
    '.lz': 'LZ77 has only a one-byte type and a size, too weak to match safely',
    '.dds': 'generic texture format', '.webm': 'generic video format', '.mp4': 'generic video format',
}
# Archives this guard cannot look inside fail closed, like encrypted ZIP members.
OPAQUE_SUFFIXES = ('.7z', '.rar', '.tar', '.tgz', '.txz', '.tbz2', '.gz', '.xz', '.bz2', '.zst', '.lzma', '.cab')
OPAQUE_MAGIC = (
    (0x0, b"7z\xbc\xaf'\x1c", '7-Zip'), (0x0, b'Rar!\x1a\x07', 'RAR'), (0x0, b'\xfd7zXZ\x00', 'XZ'),
    (0x0, b'\x1f\x8b\x08', 'gzip'), (0x0, b'\x28\xb5\x2f\xfd', 'Zstandard'), (0x0, b'BZh', 'bzip2'),
    (0x101, b'ustar', 'tar'), (0x0, b'MSCF', 'CAB'),
)
HEAD_BYTES = 0x4010
KEY_SCAN_LIMIT = 4 * 1024 * 1024
KEY_LINE = re.compile(rb'^[ \t]*([A-Za-z0-9_]+)[ \t]*=[ \t]*([0-9A-Fa-f]{32,})[ \t]*\r?$', re.M)
KNOWN_KEY = re.compile(
    rb'^(header_key|header_kek_source|header_key_source|master_key_[0-9a-f]{2}|master_kek_[0-9a-f]{2}|'
    rb'titlekek_[0-9a-f]{2}|key_area_key_\w+|package[12]_key_[0-9a-f]{2}|eticket_rsa_kek\w*|'
    rb'aes_kek_generation_source|aes_key_generation_source|sd_card_\w+|tsec_\w+|keyblob\w*|'
    rb'mariko_\w+|bis_key\w*|save_mac\w*|secure_boot_key|device_key\w*|ssl_rsa_kek\w*)$', re.I)
RIGHTS_ID = re.compile(rb'^[0-9A-Fa-f]{32}$')

# Personal info. Build-farm and placeholder account names are not personal.
# Separators may be raw, doubled by escaping, or URL-encoded (C%3A%5CUsers%5Cname, %2Fhome%2Fname);
# Windows homes may also sit behind an admin share (\\\\PC\\c$\\Users\\name) or a UNC host (\\\\PC\\Users\\name).
_SEP = rb'(?:\\+|/|%5C|%2F)'
HOME_PATH = re.compile(rb'(?:(?:/|%2F)(?:home|Users)(?:/|%2F)'
                       # A WSL home seen from Windows: \\\\wsl.localhost\\<distro>\\home\\name (or \\\\wsl$\\...).
                       rb'|(?:\\{2,}|(?:%5C){2})wsl(?:\.localhost|\$|%24)' + _SEP + rb'[A-Za-z0-9._-]{1,64}' + _SEP + rb'home' + _SEP +
                       # A Windows home through a WSL drive mount, either side: \\wsl$\<distro>\mnt\c\Users\<name>, /mnt/c/Users/<name>
                       rb'|' + _SEP + rb'mnt' + _SEP + rb'[A-Za-z]' + _SEP + rb'Users' + _SEP +
                       rb'|(?:[A-Za-z](?::|%3A|\$|%24)|\\\\+[A-Za-z0-9][A-Za-z0-9._-]{0,62}|(?<![:/])//[A-Za-z0-9][A-Za-z0-9._-]{0,62}|(?:%5C){2}[A-Za-z0-9][A-Za-z0-9._-]{0,62})' + _SEP + rb'Users' + _SEP + rb')'
                       # A name may start with or contain non-ASCII letters (UTF-8 bytes): C:\\Users\\<accented or CJK name>.
                       rb'([A-Za-z0-9\x80-\xff][A-Za-z0-9._\x80-\xff-]{0,63})(?![A-Za-z0-9._-])', re.I)
GENERIC_USERS = {
    'runner', 'runneradmin', 'user', 'username', 'users', 'builder', 'build', 'builduser', 'abuild',
    'mockbuild', 'buildbot', 'jenkins', 'travis', 'circleci', 'appveyor', 'vsts', 'cloudtest',
    'docker', 'vagrant', 'ubuntu', 'root', 'admin', 'administrator', 'public', 'default',
    'default user', 'all users', 'shared', 'guest', 'me', 'you', 'name', 'yourname', 'your-name',
    'example', 'someone', 'player', 'codespace', 'vscode', 'runner-admin', 'x', 'xxx', 'foo',
    'linuxbrew', 'p', 'u',
    # Placeholder names in bundled documentation (SDL headers, Python's pydoc topics).
    'bob', 'alice', 'galahad', 'jdoe', 'johndoe', 'janedoe', 'jsmith', 'someuser', 'myuser',
    'yourusername', 'your_user', 'your-user',
}
# Documentation placeholders are no user name: a home folder written as an ellipsis (U+2026) or as a
# bracketed generic word (<name> never matches HOME_PATH; U+2039 name U+203A or U+00AB user U+00BB do).
_PLACEHOLDER_BRACKETS = {'\u2039': '\u203a', '\u00ab': '\u00bb', '\u3008': '\u3009', '\u27e8': '\u27e9', '\uff1c': '\uff1e'}


def placeholder_user(user, allowed=GENERIC_USERS):
    # Only ellipses: a legacy code-page name decodes to U+FFFD and must still count as a name.
    if user and all(c in '\u2026\u22ef' for c in user):
        return True
    # Brackets make no placeholder of a real name: the word inside must be a generic one.
    return len(user) > 2 and _PLACEHOLDER_BRACKETS.get(user[0]) == user[-1] and user[1:-1].strip().casefold() in allowed


_HEX_ESCAPE = re.compile(rb'x[0-9A-Fa-f]{2}')
_ESCAPED_NAME = re.compile(rb'(?:\\x[0-9A-Fa-f]{2}|[A-Za-z0-9._-])+')


def user_name(data, match):
    """The user name of a HOME_PATH match; a name written as C/Python hex escapes is decoded.

    An odd separator run of three or more backslashes before x and two hex digits is escaped
    backslashes and then the one that starts the escape: the name is the decoded escapes and the
    plain name characters after them (a bytes repr of C:\\Users\\<non-ASCII name>, or \\x51uinn).
    A single backslash (raw text) or an even run (escaped separators only) leaves the text as is.
    Returns None for a lone escaped character (client/tests/path_test.c writes one Cyrillic letter);
    like the one-letter placeholder names it is no user name.
    """
    start = match.start(1)
    run = start
    while run > 0 and data[run - 1:run] == b'\\':
        run -= 1
    backslashes = start - run
    if not (backslashes >= 3 and backslashes % 2 == 1 and _HEX_ESCAPE.match(data, start)):
        return match.group(1).decode('utf-8', 'replace').strip()
    raw = _ESCAPED_NAME.match(data, start - 1).group(0)
    name = re.sub(rb'\\x([0-9A-Fa-f]{2})', lambda m: bytes([int(m.group(1), 16)]), raw)
    user = name.decode('utf-8', 'replace').strip()
    return None if len(user) <= 1 else user


# "/home/" inside a URL (https://host/home/page) is a web page, not a home folder.
URL_BEFORE = re.compile(rb'(?:[A-Za-z][A-Za-z0-9+.-]*://|www\.)[^\s/"\'<>]+$')
# Public upstream build accounts already embedded in pinned official binaries. These
# are reported as warnings on every scan, never silently accepted.
UPSTREAM_USERS = {
    'derekharne': 'upstream builder path in the pinned official FFmpeg DLLs '
                  '(the same BUILD_ROOT windows-support-rebuild.yml reproduces)',
}
EMAIL = re.compile(rb'(?<![A-Za-z0-9._%+-])([A-Za-z0-9._%+-]{1,64})@([A-Za-z0-9-]{1,63}(?:\.[A-Za-z0-9-]{1,63})*\.[A-Za-z]{2,24})(?![A-Za-z0-9-])')
# Upstream notices legitimately list maintainers' addresses.
NOTICE_NAME = re.compile(r'(licen[cs]e|copying|notice|authors|credits|contributors|third[-_]?party|'
                         r'changelog|copyright|readme|metadata|record|wheel|patents)', re.I)
NOTICE_DIRS = {'licenses', 'license', 'licences', 'notices', 'third_party', 'third-party'}
# Bundled third-party trees (compiler headers, embedded Python, upstream setup tools)
# credit their authors by address; only first-party text is checked for emails.
THIRD_PARTY_DIRS = NOTICE_DIRS | {'compiler', 'include', 'lib', 'launcher-runtime', 'skygen', 'lasgen',
                                  'gamelib-src', 'site-packages', '_internal'}
EMAIL_DOMAINS_OK = re.compile(rb'(^|\.)(example\.(com|org|net)|example|invalid|localhost|test|'
                              rb'users\.noreply\.github\.com|noreply\.github\.com|anthropic\.com)$', re.I)
EMAILS_OK = {b'git@github.com', b'git@gitlab.com', b'git@bitbucket.org', b'noreply@github.com'}
TEXT_SUFFIXES = {'.txt', '.md', '.json', '.py', '.c', '.h', '.inc', '.ini', '.cfg', '.toml', '.yml',
                 '.yaml', '.sh', '.bat', '.cmd', '.ps1', '.mjs', '.js', '.html', '.csv', '.tsv', '.xml', '',
                 # Logs, configs and other plain text a package or CI artifact can carry.
                 '.log', '.out', '.err', '.conf', '.env', '.jsonl', '.ndjson', '.rst', '.htm', '.css', '.svg',
                 '.patch', '.diff', '.def', '.cpp', '.cc', '.cxx', '.hpp', '.hh', '.m', '.mm', '.ts', '.cmake',
                 '.mk', '.in', '.pyi', '.psm1', '.psd1', '.reg', '.vbs', '.lua', '.glsl', '.desktop', '.plist',
                 '.manifest', '.rc', '.iss', '.nsi', '.sql'}
CHUNK = 4 * 1024 * 1024
# Bytes kept from the PE export directory onwards; the DLL name normally follows it closely.
PE_EXPORT_WINDOW = 0x10000
OVERLAP = 256
MAX_NESTED_DEPTH = 4


class PackageGuardError(RuntimeError):
    pass


class Finding:
    __slots__ = ('location', 'reason', 'blocking')

    def __init__(self, location, reason, blocking=True):
        self.location, self.reason, self.blocking = location, reason, blocking

    def __str__(self):
        return ('BLOCK ' if self.blocking else 'WARN  ') + self.location + ': ' + self.reason

    def __repr__(self):
        return 'Finding(%r, %r, %r)' % (self.location, self.reason, self.blocking)


def name_reason(relative):
    """Return why this package path is forbidden by name, else None."""
    parts = [part for part in PurePosixPath(relative.replace('\\', '/')).parts if part not in ('', '/')]
    if not parts:
        return None
    lowered = [part.lower() for part in parts]
    for index, part in enumerate(lowered[:-1]):
        if part in FORBIDDEN_DIRS or FORBIDDEN_DIR_PATTERN.match(part):
            return 'game, key or save folder "' + parts[index] + '"'
        if part == 'cache' and lowered[index + 1] in FORBIDDEN_CACHE_CHILDREN:
            return 'game-derived shader cache folder'
    name = lowered[-1]
    if name in FORBIDDEN_FILES:
        return 'forbidden game, key or settings file "' + parts[-1] + '"'
    if name.startswith(FORBIDDEN_PREFIXES):
        return 'game library "' + parts[-1] + '"'
    suffix = PurePosixPath(name).suffix
    if suffix in FORBIDDEN_SUFFIXES:
        return 'game, console dump, key or save file type "' + suffix + '"'
    return None


def header_reason(head):
    for offset, magic, description in MAGIC:
        if head[offset:offset + len(magic)] == magic:
            return description + ' (' + magic.decode('ascii', 'replace') + ' at 0x%x)' % offset
    return None


class PeExports:
    """Find the DLL name a PE file records for itself (its export directory Name field).

    The name is set by the linker and survives renaming the file, so a skygame.dll
    shipped as runtime/helper.dll is still recognised. Bytes are collected while the
    file streams past; only an export name outside that window costs one seek.
    """

    def __init__(self, head):
        self.sections, self.start = [], None
        try:
            if head[:2] != b'MZ':
                return
            pe = struct.unpack_from('<I', head, 0x3c)[0]
            if head[pe:pe + 4] != b'PE\0\0':
                return
            count, optional_size = struct.unpack_from('<H', head, pe + 6)[0], struct.unpack_from('<H', head, pe + 20)[0]
            optional = pe + 24
            directories = optional + {0x10b: 96, 0x20b: 112}[struct.unpack_from('<H', head, optional)[0]]
            if struct.unpack_from('<I', head, optional + (92 if directories - optional == 96 else 108))[0] < 1:
                return
            export_rva = struct.unpack_from('<I', head, directories)[0]
            table = optional + optional_size
            for index in range(min(count, 96)):
                size, address, raw_size, raw = struct.unpack_from('<IIII', head, table + index * 40 + 8)
                self.sections.append((address, max(size, raw_size), raw))
            self.start = self.offset(export_rva) if export_rva else None
        except (struct.error, KeyError):
            self.sections, self.start = [], None
        self.window = bytearray()

    def offset(self, rva):
        for address, size, raw in self.sections:
            if address <= rva < address + size:
                return raw + rva - address
        return None

    def feed(self, position, block):
        if self.start is None or len(self.window) >= PE_EXPORT_WINDOW:
            return
        begin = max(self.start + len(self.window), position)
        if begin < position + len(block) and begin == self.start + len(self.window):
            self.window += block[begin - position:begin - position + PE_EXPORT_WINDOW - len(self.window)]

    def name(self, stream):
        if self.start is None or len(self.window) < 16:
            return None
        at = self.offset(struct.unpack_from('<I', self.window, 12)[0])
        if at is None:
            return None
        if self.start <= at < self.start + len(self.window):
            raw = bytes(self.window[at - self.start:at - self.start + 260])
        else:
            try:
                stream.seek(at)
                raw = stream.read(260)
            except (OSError, ValueError, AttributeError, zipfile.BadZipFile):
                return None
        return raw.split(b'\0', 1)[0].decode('ascii', 'replace') or None


def key_reason(data):
    known = rights = 0
    for match in KEY_LINE.finditer(data):
        if KNOWN_KEY.match(match.group(1)):
            known += 1
        elif RIGHTS_ID.match(match.group(1)) and len(match.group(2)) == 32:
            rights += 1
    if known:
        return 'NX key file content (%d console key line(s))' % known
    if rights >= 2:
        return 'NX title key file content (%d rights ID line(s))' % rights
    return None


def utf16_codec(head):
    """'utf-16-le'/'utf-16-be' for UTF-16 text (BOM, or mostly ASCII with alternating zero bytes), else None.

    Windows PowerShell 5 writes UTF-16 by default, which hides ASCII paths from the byte scan.
    """
    if head[:2] == b'\xff\xfe':
        return 'utf-16-le'
    if head[:2] == b'\xfe\xff':
        return 'utf-16-be'
    sample = head[:512]
    if len(sample) >= 16 and not len(sample) % 2:
        odd, even = sample[1::2], sample[0::2]
        if odd.count(0) == len(odd) and 0 not in even:
            return 'utf-16-le'
        if even.count(0) == len(even) and 0 not in odd:
            return 'utf-16-be'
    return None


# BOM-less UTF-16 runs anywhere in a file (text appended by PowerShell 5 to a UTF-8 log, or text whose
# start defeats utf16_codec): 8+ ASCII/Latin-1 code units (a home path prefix), then up to 64 more
# code units of any script, up to a NUL unit, so a Cyrillic or CJK user name is kept.
_WIDE_TAIL = rb'(?:(?!\x00\x00)..){0,64}'
WIDE_RUN = {'utf-16-le': re.compile(rb'(?:[\t\n\r\x20-\x7e\xa0-\xff]\x00){8,}' + _WIDE_TAIL, re.S),
            'utf-16-be': re.compile(rb'(?:\x00[\t\n\r\x20-\x7e\xa0-\xff]){8,}' + _WIDE_TAIL, re.S)}
# Bytes per file searched for such runs; whole-file decoding (BOM or detected UTF-16) has no cap.
WIDE_SCAN_LIMIT = 256 * 1024 * 1024


# Every HOME_PATH form contains "home" or "Users" and every address an "@": windows without
# one of them in UTF-16 (either byte order) skip the run search, which keeps binaries cheap
# ("@" only counts where emails are checked: first-party text).
WIDE_HINT = re.compile(rb's\x00e\x00r\x00s|o\x00m\x00e', re.I)
WIDE_HINT_EMAIL = re.compile(rb's\x00e\x00r\x00s|o\x00m\x00e|@\x00|\x00@', re.I)


def wide_runs(window, emails=False):
    """UTF-8 text of the BOM-less UTF-16 runs in window, one view per byte order (empty if none)."""
    views = []
    if not (WIDE_HINT_EMAIL if emails else WIDE_HINT).search(window):
        return views
    for codec, pattern in WIDE_RUN.items():
        runs = [match.group(0).decode(codec, 'replace') for match in pattern.finditer(window)]
        if runs:
            views.append('\n'.join(runs).encode('utf-8'))
    return views


# binary_head: the same runs with up to 64 code units of any script before them too, so a unit next
# to the run that holds a zero byte (U+4E00, U+3000) is part of the text.
_HEAD_RUN = [re.compile(_WIDE_TAIL + pattern.pattern, re.S) for pattern in WIDE_RUN.values()]
TEXT_SAMPLE = 8192


def binary_head(head):
    """True when the first TEXT_SAMPLE bytes hold a NUL byte outside BOM-less UTF-16 runs.

    Text with such a run stays text. Runs of both byte orders are found independently in the whole
    head (one order must not strand a byte of the other, and a run that starts just before the
    sample ends is still a run); only NUL bytes that no run covers make the file binary.
    """
    sample = bytearray(head[:TEXT_SAMPLE])
    for patterns in (WIDE_RUN.values(), _HEAD_RUN):
        if 0 not in sample:
            return False
        for pattern in patterns:
            for match in pattern.finditer(head):
                start, end = match.start(), min(match.end(), len(sample))
                if start < end:
                    sample[start:end] = b'\x01' * (end - start)
    return 0 in sample


def is_notice(relative):
    parts = PurePosixPath(relative.replace('\\', '/')).parts
    return bool(NOTICE_NAME.search(parts[-1])) or any(part.lower() in THIRD_PARTY_DIRS for part in parts[:-1])


class Scanner:
    def __init__(self, pii='fail', allow_users=()):
        if pii not in ('fail', 'warn', 'off'):
            raise ValueError('pii must be fail, warn or off')
        self.pii = pii
        self.allowed = {name.casefold() for name in GENERIC_USERS} | {name.casefold() for name in allow_users}
        self.findings = []
        self.files = 0

    def add(self, location, reason, blocking=True):
        self.findings.append(Finding(location, reason, blocking))

    def personal(self, location, reason):
        if self.pii != 'off':
            self.add(location, reason, self.pii == 'fail')

    # -- content -----------------------------------------------------------------
    def scan_stream(self, location, relative, stream, size, depth):
        self.files += 1
        head = stream.read(HEAD_BYTES)
        reason = header_reason(head)
        if reason:
            self.add(location, reason)
        opaque = next((kind for offset, magic, kind in OPAQUE_MAGIC if head[offset:offset + len(magic)] == magic), None)
        if opaque or relative.lower().endswith(OPAQUE_SUFFIXES):
            self.add(location, 'archive this guard cannot inspect (%s); ship ZIP or plain files'
                     % (opaque or PurePosixPath(relative).suffix))
        if head[:4] == b'PK\x03\x04' or relative.lower().endswith('.zip'):
            if depth >= MAX_NESTED_DEPTH:
                self.add(location, 'ZIP nested too deeply to inspect')
                return
            with tempfile.TemporaryFile(prefix='sst-guard-') as nested:
                nested.write(head)
                while block := stream.read(CHUNK):
                    nested.write(block)
                nested.seek(0)
                self.scan_zip_file(nested, location + '!', depth + 1)
            return
        wide = utf16_codec(head)
        text_like = PurePosixPath(relative).suffix.lower() in TEXT_SUFFIXES and (wide or not binary_head(head))
        check_email = self.pii != 'off' and text_like and not is_notice(relative)
        users, emails = set(), set()
        key_buffer = bytearray() if size <= KEY_SCAN_LIMIT else None
        exports = PeExports(head)
        tail = b''
        block = head
        position = 0
        while block:
            exports.feed(position, block)
            position += len(block)
            if key_buffer is not None:
                key_buffer += block
            window = tail + block
            # Every read block has an even size until the last, so UTF-16 code units stay aligned.
            views = [window] if not wide else [window, window[:len(window) & ~1].decode(wide, 'replace').encode('utf-8')]
            if not wide and self.pii != 'off' and position - len(block) < WIDE_SCAN_LIMIT:
                views += wide_runs(window, check_email)
            for view in (views if self.pii != 'off' else ()):
                for match in HOME_PATH.finditer(view):
                    if URL_BEFORE.search(view, max(0, match.start() - 256), match.start()):
                        continue
                    user = user_name(view, match)
                    if user is not None and user.casefold() not in self.allowed and not placeholder_user(user, self.allowed):
                        users.add(user)
                if check_email:
                    for match in EMAIL.finditer(view):
                        if match.group(0).lower() not in EMAILS_OK and not EMAIL_DOMAINS_OK.search(match.group(2)):
                            emails.add(match.group(0).decode('ascii', 'replace'))
            tail = window[-OVERLAP:]
            block = stream.read(CHUNK)
        if key_buffer is not None:
            reason = key_reason(bytes(key_buffer))
            if reason:
                self.add(location, reason)
        exported = exports.name(stream)
        if exported and exported.lower().startswith(FORBIDDEN_PREFIXES):
            self.add(location, 'game library by its PE export name "' + exported + '"')
        for user in sorted(users):
            note = UPSTREAM_USERS.get(user.casefold())
            if note:
                if self.pii != 'off':
                    self.add(location, 'home folder path for user "' + user + '": ' + note, blocking=False)
            else:
                self.personal(location, 'personal home folder path for user "' + user + '"')
        for email in sorted(emails):
            self.personal(location, 'email address "' + email + '"')

    def scan_metadata(self, location, data, emails=True, folders_only=False):
        """Home folders and email addresses in ZIP comments and extra fields; home folders in names.

        folders_only (member names): a home folder has children, so a file stored directly in a
        folder named home or Users is not a user name; a folder below one is still refused.
        """
        if self.pii == 'off' or not data.strip(b'\n'):
            return
        users = set()
        for match in HOME_PATH.finditer(data):
            if folders_only and b'/' not in data[match.end():]:
                continue
            if not URL_BEFORE.search(data, max(0, match.start() - 256), match.start()):
                user = user_name(data, match)
                if user is not None and user.casefold() not in self.allowed and user.casefold() not in UPSTREAM_USERS and not placeholder_user(user, self.allowed):
                    users.add(user)
        for user in sorted(users):
            self.personal(location, 'personal home folder path for user "' + user + '"')
        for match in (EMAIL.finditer(data) if emails else ()):
            if match.group(0).lower() not in EMAILS_OK and not EMAIL_DOMAINS_OK.search(match.group(2)):
                self.personal(location, 'email address "' + match.group(0).decode('ascii', 'replace') + '"')

    # -- containers --------------------------------------------------------------
    def scan_zip_file(self, file, prefix, depth):
        try:
            archive = zipfile.ZipFile(file)
        except (zipfile.BadZipFile, OSError, ValueError) as error:
            self.add(prefix.rstrip('!'), 'unreadable ZIP (%s); refusing to trust it' % error)
            return
        with archive:
            seen = set()
            self.scan_metadata(prefix.rstrip('!') + ' (ZIP comment)', archive.comment)
            for info in archive.infolist():
                name = info.filename
                location = prefix + name
                self.scan_metadata(location + ' (ZIP member name)', ('/' + name).encode('utf-8', 'replace'), emails=False,
                                   folders_only=True)
                self.scan_metadata(location + ' (ZIP member comment)', info.comment + b'\n' + info.extra)
                if (not name or '\0' in name or '\\' in name or name.startswith('/') or
                        re.match(r'^[A-Za-z]:', name) or any(part == '..' for part in name.split('/'))):
                    self.add(location, 'unsafe ZIP member name')
                    continue
                if name in seen:
                    self.add(location, 'duplicate ZIP member name')
                seen.add(name)
                mode = info.external_attr >> 16
                if info.create_system == 3 and stat.S_ISLNK(mode):
                    self.add(location, 'symlink stored in ZIP')
                    continue
                if info.is_dir():
                    continue
                reason = name_reason(name)
                if reason:
                    self.add(location, reason)
                if info.flag_bits & 0x1:
                    self.add(location, 'encrypted ZIP member cannot be inspected')
                    continue
                try:
                    with archive.open(info) as stream:
                        self.scan_stream(location, name, stream, info.file_size, depth)
                except (zipfile.BadZipFile, OSError, NotImplementedError, RuntimeError, EOFError) as error:
                    self.add(location, 'unreadable ZIP member (%s)' % error)

    def scan_folder(self, root):
        root = Path(root)
        for current, dirs, files in os.walk(root, followlinks=False):
            current = Path(current)
            kept = []
            for name in sorted(dirs):
                path = current / name
                relative = path.relative_to(root).as_posix()
                if path.is_symlink():
                    self.add(str(path), 'symlinked folder (could pull outside files into the package)')
                    continue
                # An empty folder carries no data (a playtest ships an empty
                # profile/saves); every file inside is judged by its full path.
                kept.append(name)
            dirs[:] = kept
            for name in sorted(files):
                path = current / name
                relative = path.relative_to(root).as_posix()
                info = path.lstat()
                if stat.S_ISLNK(info.st_mode):
                    self.add(str(path), 'symlink (could pull outside files into the package)')
                    continue
                if not stat.S_ISREG(info.st_mode):
                    self.add(str(path), 'special file')
                    continue
                reason = name_reason(relative)
                if reason:
                    self.add(str(path), reason)
                try:
                    with path.open('rb') as stream:
                        self.scan_stream(str(path), relative, stream, info.st_size, 0)
                except OSError as error:
                    self.add(str(path), 'unreadable file (%s)' % error)

    def scan(self, target):
        target = Path(target)
        if target.is_symlink():
            self.add(str(target), 'package path is a symlink')
        elif target.is_dir():
            self.scan_folder(target)
        elif target.is_file():
            reason = name_reason(target.name)
            if reason:
                self.add(str(target), reason)
            with target.open('rb') as stream:
                self.scan_stream(str(target), target.name, stream, target.stat().st_size, 0)
        else:
            self.add(str(target), 'package path does not exist')
        return self.findings


def scan(paths, pii='fail', allow_users=()):
    """Return (findings, files scanned) for one or more folders/files."""
    scanner = Scanner(pii, allow_users)
    for path in ([paths] if isinstance(paths, (str, os.PathLike)) else paths):
        scanner.scan(path)
    return scanner.findings, scanner.files


def enforce(paths, pii='fail', allow_users=(), label='package'):
    """Raise PackageGuardError if any blocking finding exists; return warnings."""
    findings, files = scan(paths, pii, allow_users)
    blocking = [finding for finding in findings if finding.blocking]
    if blocking:
        shown = '\n'.join('  ' + str(finding) for finding in blocking[:40])
        more = '' if len(blocking) <= 40 else '\n  ... and %d more' % (len(blocking) - 40)
        raise PackageGuardError('%s failed the game-data/personal-info guard (%d finding(s)):\n%s%s'
                                % (label, len(blocking), shown, more))
    for finding in findings:
        print('package-guard: ' + str(finding), file=sys.stderr)
    return findings


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    parser.add_argument('paths', nargs='+', type=Path, help='package folders, ZIPs or files to scan')
    parser.add_argument('--pii', choices=('fail', 'warn', 'off'), default='fail',
                        help='personal home paths/emails: fail (default), warn or off')
    parser.add_argument('--allow-user', action='append', default=[], metavar='NAME',
                        help='home-folder user name known to be public (repeatable)')
    args = parser.parse_args(argv)
    findings, files = scan(args.paths, args.pii, args.allow_user)
    for finding in findings:
        print(finding)
    blocking = sum(finding.blocking for finding in findings)
    status = 'FAIL' if blocking else 'PASS'
    print('package-guard %s: %d file(s) scanned, %d blocking, %d warning(s)'
          % (status, files, blocking, len(findings) - blocking))
    return 1 if blocking else 0


if __name__ == '__main__':
    sys.exit(main())
