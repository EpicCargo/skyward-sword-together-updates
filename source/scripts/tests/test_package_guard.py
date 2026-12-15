"""Synthetic game data, keys, saves, links and personal paths must never pass the package guard.

Every fixture is generated here; no game, console dump or real key is used.
"""
import contextlib
import importlib.util
import io
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zipfile

SCRIPTS = Path(__file__).resolve().parents[1]
ROOT = SCRIPTS.parent


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


guard = load('sst_package_guard_tests', SCRIPTS / 'package_guard.py')

HEX = '0123456789abcdef' * 4


# This file ships inside co-op-source.zip, which the guard scans, so personal-looking
# paths and addresses are assembled at run time instead of written literally.
def home(user, kind='posix'):
    sep, root = {'posix': ('/', ['', 'home']), 'mac': ('/', ['', 'Users']), 'win': ('\\', ['C:', 'Users']),
                 'winfwd': ('/', ['C:', 'Users']), 'win2': ('\\\\', ['C:', 'Users'])}[kind]
    return sep.join(root + [user]).encode()


def mail(local, domain):
    return (local + chr(64) + domain).encode()


def at(offset, magic, size=0x4100):
    data = bytearray(b'\x11' * size)
    data[offset:offset + len(magic)] = magic
    return bytes(data)


def pe(export_name, name_distance=40, size=None):
    """Synthetic PE32+ DLL whose export directory names it export_name (no code, no game data)."""
    import struct
    raw, rva = 0x400, 0x1000
    span = name_distance + len(export_name) + 1
    data = bytearray(max(size or 0, raw + span + 0x10))
    data[:2] = b'MZ'
    struct.pack_into('<I', data, 0x3c, 0x80)
    data[0x80:0x84] = b'PE\0\0'
    struct.pack_into('<HH', data, 0x84, 0x8664, 1)
    struct.pack_into('<H', data, 0x94, 240)
    optional = 0x98
    struct.pack_into('<H', data, optional, 0x20b)
    struct.pack_into('<I', data, optional + 108, 16)
    struct.pack_into('<II', data, optional + 112, rva, 40)
    section = optional + 240
    data[section:section + 8] = b'.edata\0\0'
    struct.pack_into('<IIII', data, section + 8, span, rva, span, raw)
    struct.pack_into('<I', data, raw + 12, rva + name_distance)
    data[raw + name_distance:raw + name_distance + len(export_name)] = export_name.encode()
    return bytes(data)


class Fixture(unittest.TestCase):
    def setUp(self):
        self._folder = tempfile.TemporaryDirectory(prefix='sst-guard-test-')
        self.addCleanup(self._folder.cleanup)
        self.root = Path(self._folder.name)

    def put(self, name, data=b'public fixture'):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return path

    def blocking(self, target, **options):
        findings, _ = guard.scan(target, **options)
        return [f for f in findings if f.blocking]

    def assertBlocked(self, target, text=None, **options):
        found = self.blocking(target, **options)
        self.assertTrue(found, 'expected a blocking finding for ' + str(target))
        if text:
            self.assertTrue(any(text in f.reason for f in found), [str(f) for f in found])
        return found

    def assertClean(self, target, **options):
        self.assertEqual(self.blocking(target, **options), [])


class NameTests(Fixture):
    FORBIDDEN = (
        'pkg/romfs/Object/NX/ObjectPack.arc', 'pkg/RomFS/x.txt', 'pkg/exefs/main', 'pkg/skygame.dll',
        'pkg/SkyGame.PDB', 'pkg/lasgame.so', 'pkg/dump.nca', 'pkg/a.nso', 'pkg/a.nro', 'pkg/game.nsp',
        'pkg/game.xci', 'pkg/game.nsz', 'pkg/prod.keys', 'pkg/title.keys', 'pkg/my.keys', 'pkg/save/slot0.bin',
        'pkg/saves/x', 'pkg/savedata/x', 'pkg/sst-backups/save_0/a', 'pkg/cache/shaders/a.spv',
        'pkg/cache/spirv/a', 'pkg/vk_pipelines.bin', 'pkg/romfs.bin', 'pkg/main.npdm', 'pkg/skyrecomp.ini',
        'pkg/extracted/x', 'pkg/generated/x.c', 'pkg/keys/x', 'pkg/model.bfres', 'pkg/tex.bntx', 'pkg/a.szs',
        'pkg/a.sarc', 'pkg/a.msbt', 'pkg/game.sav', 'pkg/save_1/x', 'pkg/Object/NX/ObjectPack.arc.LZ',
        'pkg/textures/x.png', 'pkg/tex.dds', 'pkg/movie.webm', 'pkg/movie.mp4',
    )

    def test_each_forbidden_name_is_blocked_in_a_folder(self):
        for name in self.FORBIDDEN:
            with self.subTest(name=name):
                with tempfile.TemporaryDirectory(dir=self.root) as folder:
                    path = Path(folder) / name
                    path.parent.mkdir(parents=True)
                    path.write_bytes(b'synthetic')
                    self.assertBlocked(folder)

    def test_each_forbidden_name_is_blocked_inside_a_zip(self):
        for index, name in enumerate(self.FORBIDDEN):
            with self.subTest(name=name):
                archive = self.root / ('names%d.zip' % index)
                with zipfile.ZipFile(archive, 'w') as z:
                    z.writestr('Skyward Sword Together/README.txt', 'ok')
                    z.writestr(name, b'synthetic')
                self.assertBlocked(archive)

    def test_normal_runtime_layout_passes(self):
        for name in ('pkg/skyrecomp.exe', 'pkg/SDL3.dll', 'pkg/skygen/skygen.exe', 'pkg/gamelib-src/gamelib.h',
                     'pkg/compiler/lib/clang/23/include/profile/InstrProfData.inc', 'pkg/online/sst_online.py',
                     'pkg/licenses/LLVM-LICENSE.txt', 'pkg/READ-ME-FIRST.txt', 'pkg/cache/README.txt'):
            self.put(name, b'MZ public runtime fixture')
        self.assertClean(self.root / 'pkg')

    def test_empty_save_folder_carries_no_data(self):
        (self.root / 'play/profile/saves').mkdir(parents=True)
        self.put('play/READ-ME.txt', b'hello')
        self.assertClean(self.root / 'play')
        archive = self.root / 'play.zip'
        with zipfile.ZipFile(archive, 'w') as z:
            z.writestr('play/profile/saves/', b'')
            z.writestr('play/READ-ME.txt', b'hello')
        self.assertClean(archive)


class HeaderTests(Fixture):
    HEADERS = (
        (0x0, b'NSO0'), (0x10, b'NRO0'), (0x0, b'PFS0'), (0x0, b'HFS0'), (0x100, b'HEAD'),
        (0x200, b'NCA3'), (0x200, b'NCA2'), (0x0, b'IVFC'), (0x4000, b'NCZSECTN'), (0x0, b'Yaz0'),
        (0x0, b'SARC'), (0x0, b'FRES'), (0x0, b'BNTX'), (0x0, b'MsgStdBn'), (0x0, b'META'),
    )

    def test_disguised_console_formats_are_blocked_by_header(self):
        for offset, magic in self.HEADERS:
            with self.subTest(magic=magic):
                path = self.put('disguised/%s.dat' % magic.decode(), at(offset, magic))
                self.assertBlocked(path, magic.decode())
                archive = self.root / ('disguised-%s.zip' % magic.decode())
                with zipfile.ZipFile(archive, 'w') as z:
                    z.writestr('Skyward Sword Together/innocent.dll', at(offset, magic))
                self.assertBlocked(archive, magic.decode())

    def test_magic_at_the_wrong_offset_and_tiny_files_pass(self):
        self.assertClean(self.put('ok/a.bin', at(0x20, b'NSO0')))
        self.assertClean(self.put('ok/b.bin', b'NSO'))
        self.assertClean(self.put('ok/empty.bin', b''))


class KeyFileTests(Fixture):
    def test_prod_keys_format_is_blocked_whatever_the_name(self):
        text = 'header_key = %s\nmaster_key_00 = %s\n' % (HEX, HEX[:32])
        self.assertBlocked(self.put('k/notes.txt', text.encode()), 'console key')
        self.assertBlocked(self.put('k/crlf.cfg', text.replace('\n', '\r\n').encode()), 'console key')

    def test_title_keys_format_is_blocked(self):
        text = ''.join('%032x = %032x\n' % (n, n * 7) for n in range(1, 4))
        self.assertBlocked(self.put('k/list.txt', text.encode()), 'title key')

    def test_key_file_inside_nested_zip_is_blocked(self):
        inner = io.BytesIO()
        with zipfile.ZipFile(inner, 'w') as z:
            z.writestr('config/x.ini', 'header_key = ' + HEX + '\n')
        archive = self.root / 'outer.zip'
        with zipfile.ZipFile(archive, 'w') as z:
            z.writestr('pkg/co-op-source.zip', inner.getvalue())
        found = self.assertBlocked(archive, 'console key')
        self.assertIn('co-op-source.zip!config/x.ini', found[0].location)

    def test_single_checksum_lines_are_not_keys(self):
        self.assertClean(self.put('k/SHA256.txt', ('%s  skyrecomp.exe\nsha256 = %s\n' % (HEX, HEX)).encode()))


class ContainerTests(Fixture):
    def test_symlinked_file_and_folder_are_blocked(self):
        outside = self.put('outside/romfs-like.bin', b'synthetic')
        self.put('pkg/ok.txt', b'ok')
        os.symlink(outside, self.root / 'pkg/linked.bin')
        self.assertBlocked(self.root / 'pkg', 'symlink')
        os.unlink(self.root / 'pkg/linked.bin')
        os.symlink(outside.parent, self.root / 'pkg/linked-folder')
        self.assertBlocked(self.root / 'pkg', 'symlinked folder')

    def test_symlink_unsafe_and_duplicate_zip_members_are_blocked(self):
        archive = self.root / 'links.zip'
        with zipfile.ZipFile(archive, 'w') as z:
            info = zipfile.ZipInfo('pkg/link')
            info.create_system = 3
            info.external_attr = (0o120777 << 16)
            z.writestr(info, home('someone') + b'/game/romfs')
        self.assertBlocked(archive, 'symlink')
        archive = self.root / 'unsafe.zip'
        with zipfile.ZipFile(archive, 'w') as z:
            z.writestr('../escape.txt', 'x')
        self.assertBlocked(archive, 'unsafe')

    def test_archives_the_guard_cannot_open_fail_closed(self):
        import gzip, tarfile
        self.assertBlocked(self.put('opaque/a.bin', gzip.compress(b'x')), 'cannot inspect')
        self.assertBlocked(self.put('opaque/b.7z', b'anything'), 'cannot inspect')
        tar = self.root / 'opaque/c.dat'
        with tarfile.open(tar, 'w') as t:
            t.add(self.put('opaque-src/x.txt', b'x'), 'x.txt')
        self.assertBlocked(tar, 'tar')

    def test_corrupt_zip_fails_closed(self):
        self.assertBlocked(self.put('bad.zip', b'PK\x03\x04 not really a zip'), 'unreadable')

    def test_missing_target_fails_closed(self):
        self.assertBlocked(self.root / 'missing.zip', 'does not exist')


class PersonalInfoTests(Fixture):
    def test_home_paths_in_binaries_are_blocked(self):
        for text in (home('quinn') + b'/Projects/sst/x.c', home('Rowan', 'win') + b'\\Desktop',
                     home('carol', 'winfwd') + b'/x', home('dave', 'win2') + b'\\\\x', home('erin', 'mac') + b'/Library'):
            with self.subTest(text=text):
                path = self.put('pii/runtime.exe', b'MZ\0\0' + text + b'\0tail')
                self.assertBlocked(path, 'personal home folder')

    def test_unc_admin_share_and_url_encoded_home_paths_are_blocked(self):
        bs, q = b'\\', b'qu' + b'inn'   # assembled so this file passes the guard
        for text in (bs * 2 + b'DESKTOP-7Q' + bs + b'c$' + bs + b'Users' + bs + q + bs + b'x',
                     bs * 4 + b'PC' + bs * 2 + b'c$' + bs * 2 + b'Users' + bs * 2 + q,   # JSON-escaped
                     bs * 2 + b'fileserver' + bs + b'Users' + bs + q + bs + b'x',
                     b'//PC/c$/Users/' + q + b'/x', b'C%3A%5CUsers%5C' + q + b'%5Cx', b'c%3a%5cusers%5c' + q, b'C%3A%2FUsers%2F' + q,
                     b'?p=%2Fhome%2F' + q + b'%2Fx', b'%2FUsers%2F' + q, b'%5C%5CPC%5CUsers%5C' + q, b'%5C%5CPC%5Cc%24%5CUsers%5C' + q):
            with self.subTest(text=text):
                self.assertBlocked(self.put('pii/report.txt', b'path ' + text + b' end'), 'quinn')
        self.assertClean(self.put('pii/ok.txt', b'https://github.com/Users/' + q + b' ' + bs * 2 + b'PC' + bs + b'c$' + bs + b'Users' + bs + b'Public'
                                                + b' C%3A%5CUsers%5Crunner ' + bs * 2 + b'server' + bs + b'share'))

    def test_windows_side_wsl_home_paths_are_blocked(self):
        bs, q = b'\\', b'qu' + b'inn'
        for text in (bs * 2 + b'wsl.localhost' + bs + b'Ubuntu' + bs + b'home' + bs + q + bs + b'x',
                     bs * 2 + b'wsl$' + bs + b'Ubuntu-24.04' + bs + b'home' + bs + q,
                     bs * 4 + b'wsl.localhost' + bs * 2 + b'Ubuntu' + bs * 2 + b'home' + bs * 2 + q,   # JSON-escaped
                     b'//wsl.localhost/Ubuntu/home/' + q + b'/x', b'%5C%5Cwsl%24%5CUbuntu%5Chome%5C' + q):
            with self.subTest(text=text):
                self.assertBlocked(self.put('pii/report.json', b'"' + text + b'"'), 'quinn')
        self.assertClean(self.put('pii/ok.txt', bs * 2 + b'wsl.localhost' + bs + b'Ubuntu' + bs + b'home' + bs + b'runner'))

    def test_wsl_mounted_windows_home_paths_are_blocked(self):
        bs, q = b'\\', b'qu' + b'inn'
        for text in (bs * 2 + b'wsl$' + bs + b'Ubuntu' + bs + b'mnt' + bs + b'c' + bs + b'Users' + bs + q,
                     bs * 2 + b'wsl.localhost' + bs + b'Ubuntu' + bs + b'mnt' + bs + b'D' + bs + b'Users' + bs + q + bs + b'x',
                     bs * 4 + b'wsl$' + bs * 2 + b'Ubuntu' + bs * 2 + b'mnt' + bs * 2 + b'c' + bs * 2 + b'Users' + bs * 2 + q,   # JSON
                     b'//wsl$/Ubuntu/mnt/c/Users/' + q, b'/mnt/c/Users/' + q + b'/x',
                     b'%5C%5Cwsl%24%5CUbuntu%5Cmnt%5Cc%5CUsers%5C' + q, b'%2Fmnt%2Fc%2FUsers%2F' + q):
            with self.subTest(text=text):
                self.assertBlocked(self.put('pii/mnt.json', b'"' + text + b'"'), 'quinn')
        self.assertClean(self.put('pii/ok.txt', bs * 2 + b'wsl$' + bs + b'Ubuntu' + bs + b'mnt' + bs + b'c' + bs + b'Users' + bs + b'Public'))

    def test_bomless_utf16_home_path_late_in_a_file_is_blocked(self):
        # PowerShell 5 ">>" appends UTF-16 to an existing UTF-8 log; the head looks like ASCII.
        late = ('log ' + home('quinn', 'win').decode() + '\\x\r\n')
        for encoding in ('utf-16-le', 'utf-16-be'):
            with self.subTest(encoding=encoding):
                data = b'plain ascii line\r\n' * 2000 + late.encode(encoding)
                self.assertBlocked(self.put('pii/late-' + encoding + '.log', data), 'quinn')
                # Leading non-ASCII text defeats the head heuristic.
                data = ('\u4e2d\u6587 ' * 300 + late).encode(encoding)
                self.assertBlocked(self.put('pii/cjk-' + encoding + '.txt', data), 'quinn')
                # A non-Latin-1 name after the ASCII prefix (Cyrillic here).
                wide_name = 'log ' + home('\u0416\u0430\u043d\u043d\u0430', 'win').decode() + '\\x\r\n'
                data = b'plain ascii line\r\n' * 2000 + wide_name.encode(encoding)
                self.assertBlocked(self.put('pii/cyr-' + encoding + '.log', data), '\u0416')
        with mock.patch.object(guard, 'CHUNK', 64):
            self.assertBlocked(self.put('pii/split16.log', b'x' * 0x5000 + late.encode('utf-16-le')), 'quinn')
            self.assertBlocked(self.put('pii/split16c.log', b'x' * 0x5000 + wide_name.encode('utf-16-be')), '\u0416')
        self.assertClean(self.put('pii/ok-late.log', b'ascii\r\n' * 2000 + ('ok ' + home('runner', 'win').decode()).encode('utf-16-le')))

    def test_bomless_utf16_address_early_in_a_short_text_file_is_blocked(self):
        # A short UTF-8 note with a PowerShell 5 ">>" line: the UTF-16 run sits in the first 8 KiB,
        # so its NUL bytes must not make the file look binary and skip the address check.
        line = 'sent by ' + mail('quinn', 'gmail.com').decode() + '\r\n'
        for encoding in ('utf-16-le', 'utf-16-be'):
            with self.subTest(encoding=encoding):
                found = self.assertBlocked(self.put('pii/early-' + encoding + '.txt', b'plain ascii line\r\n' + line.encode(encoding)), 'email')
                self.assertTrue(any('quinn' in f.reason for f in found), [str(f) for f in found])
        # A big-endian run at the very start, a run that begins just before the 8 KiB sample ends, and
        # units next to the run that hold a zero byte (U+4E00, U+3000) are text too.
        address = mail('quinn', 'gmail.com').decode()
        for encoding in ('utf-16-le', 'utf-16-be'):
            cases = {'start': line.encode(encoding) + b'plain ascii appended later\n',
                     'cjk': b'note\n' + ('\u4e00\u3000' + address + '\u3000\u4e00\r\n').encode(encoding)}
            for offset in (8179, 8180, 8190, 8191):
                cases['cut%d' % offset] = b'a' * offset + line.encode(encoding) + b'tail\n'
            for label, data in cases.items():
                with self.subTest(encoding=encoding, case=label):
                    self.assertBlocked(self.put('pii/%s-%s.log' % (label, encoding), data), 'quinn')
        # Real binary content under a text suffix still skips the address check.
        self.assertClean(self.put('pii/binary.txt', b'\x00\x01\x02\x00' * 64 + mail('quinn', 'gmail.com') + b'\x00\x00' + line.encode('utf-16-le')))

    def test_utf16_text_home_paths_and_addresses_are_blocked(self):
        # Windows PowerShell 5 writes UTF-16 text by default (Out-File, >).
        text = 'log ' + home('quinn', 'win').decode() + '\\x ' + mail('quinn', 'gmail.com').decode() + '\r\n'
        for encoding in ('utf-16', 'utf-16-le', 'utf-16-be'):
            with self.subTest(encoding=encoding):
                found = self.assertBlocked(self.put('pii/diag-' + encoding + '.txt', text.encode(encoding)), 'quinn')
                self.assertTrue(any('email' in f.reason for f in found), [str(f) for f in found])
        self.assertClean(self.put('pii/ok16.txt', ('ok ' + home('runner', 'win').decode()).encode('utf-16')))

    def test_c_hex_escape_after_an_escaped_users_separator_is_no_name(self):
        # client/tests/path_test.c escapes a backslash before a C hex escape (a Cyrillic name).
        # Built at run time so this file holds no home path itself.
        source = b'to16("' + home('', 'win2') + b'\\' + rb'xd0\x98\\\xf0\x9f\x98\x80", w, 13);'
        self.assertClean(self.put('pii/path_test.c', source))

    def test_names_resembling_hex_escapes_are_still_blocked(self):
        for text in (home('xd0', 'win') + b'\\Desktop', home('xd0', 'win2') + b'\\\\Desktop',
                     home('xavier', 'win2'), home('', 'win2') + b'\\quinn', home('xd0'), home('\u0418\u0432', 'win') + b'\\x'):
            with self.subTest(text=text):
                self.assertBlocked(self.put('pii/hexlike.c', b'"' + text + b'"'), 'personal home folder')

    def test_names_written_as_hex_escapes_are_still_blocked(self):
        # Python's bytes repr (a log of os.fsencode(path)) and C sources write a non-ASCII name as
        # hex escapes after an escaped separator; the escapes decode to the real name.
        cyrillic = ''.join('\\x%02x' % b for b in '\u0418\u0432\u0430\u043d'.encode())
        for text in (home('', 'win2') + cyrillic.encode() + b'\\\\AppData', home('', 'win2') + rb'\x51uinn\\Desktop'):
            with self.subTest(text=text):
                self.assertBlocked(self.put('pii/repr.log', b"b'" + text + b"'\n"), 'personal home folder')

    def test_ci_and_placeholder_users_pass(self):
        self.assertClean(self.put('pii/ci.exe', b'MZ ' + home('runner') + b'/work/x ' + home('runneradmin', 'win') + b' ' + home('Public', 'win') + b'\\x'
                                       + b' https://www.example.net' + home('lock-free') + b' ' + home('bob', 'mac')))

    def test_emails_in_plain_text_logs_and_sources_are_blocked(self):
        for name in ('launcher.log', 'sst.conf', 'native.cpp', 'fix.patch', 'exports.def', 'style.css', 'notes.rst'):
            with self.subTest(name=name):
                self.assertBlocked(self.put('maillog/' + name, b'reported by ' + mail('someone.real', 'gmail.com')), 'email')

    def test_documentation_placeholder_users_pass(self):
        ellipsis, angle, guillemet = chr(0x2026), chr(0x2039) + 'name' + chr(0x203a), chr(0xab) + 'user' + chr(0xbb)
        for text in (home(ellipsis, 'win') + b'\\AppData\\Roaming', home(ellipsis) + b'/Projects/x',
                     home('<name>', 'win') + b'\\AppData', home('<name>') + b'/x', home('<you>', 'mac') + b'/Library',
                     home(angle, 'win') + b'\\AppData', home(guillemet) + b'/x'):
            with self.subTest(text=text):
                self.assertClean(self.put('placeholder/doc.md', b'logs live in ' + text + b'\n'))
        # A name in a legacy single-byte code page decodes to replacement characters only: still caught.
        self.assertBlocked(self.put('placeholder/cp1251.txt', home('') + chr(0x416).encode('cp1251') * 5 + b'/x'), 'home folder')
        # Brackets around a real name are no placeholder; only a generic word inside them is.
        for text in (home(chr(0xab) + 'quinn' + chr(0xbb)) + b'/x', home(chr(0x2039) + 'j.doe' + chr(0x203a), 'win') + b'\\AppData'):
            with self.subTest(text=text):
                self.assertBlocked(self.put('placeholder/bracketed.md', b'logs live in ' + text + b'\n'), 'home folder')
        # A real name next to the placeholder form is still caught.
        self.assertBlocked(self.put('placeholder/real.md', home('quinn' + ellipsis, 'win') + b'\\x'), 'quinn')

    def test_known_upstream_builder_is_only_a_warning(self):
        path = self.put('pii/avutil-61.dll', b'MZ prefix=' + home('derek' + 'harne', 'winfwd') + b'/Developer/LARecomp\0')
        findings, _ = guard.scan(path)
        self.assertEqual([f.blocking for f in findings], [False])
        self.assertIn('derek' + 'harne', findings[0].reason)

    def test_allow_user_and_pii_modes(self):
        path = self.put('pii/x.exe', b'MZ ' + home('quinn') + b'/x')
        self.assertClean(path, allow_users=['quinn'])
        self.assertClean(path, pii='warn')
        self.assertEqual(guard.scan(path, pii='off')[0], [])

    def test_home_path_across_a_read_chunk_is_found(self):
        with mock.patch.object(guard, 'CHUNK', 7):
            self.assertBlocked(self.put('pii/split.exe', b'x' * 0x5000 + home('quinn') + b'/x'), 'quinn')

    def test_emails_in_first_party_text_are_blocked_but_not_in_notices(self):
        self.assertBlocked(self.put('mail1/READ-ME-FIRST.cfg', b'contact me: ' + mail('someone.real', 'gmail.com')).parent, 'email')
        self.assertBlocked(self.put('mail2/sst-updates.json', b'{"by": "' + mail('someone.real', 'gmail.com') + b'"}').parent, 'email')
        # Folder scans judge notices by their place in the package.
        self.put('mail3/licenses/FFmpeg.txt', mail('maintainer', 'ffmpeg.org'))
        self.put('mail3/compiler/include/stdint.h', mail('author', 'example.edu'))
        self.put('mail3/THIRD-PARTY.txt', mail('author', 'example.edu'))
        self.put('mail3/notes.txt', mail('git', 'github.com') + b':x and ' + mail('123+x', 'users.noreply.github.com'))
        self.put('mail3/blob.dll', b'MZ\0\0' + mail('someone.real', 'gmail.com'))
        self.assertClean(self.root / 'mail3')


class ContentByTypeTests(Fixture):
    """Every forbidden file type is refused by content under an innocuous name, or is listed as name-only."""
    SAMPLES = {
        '.nca': at(0x200, b'NCA3'), '.ncz': at(0x4000, b'NCZSECTN', 0x4100), '.nso': at(0, b'NSO0'),
        '.nro': at(0x10, b'NRO0'), '.nsp': at(0, b'PFS0'), '.nsz': at(0, b'PFS0'), '.xci': at(0x100, b'HEAD'),
        '.xcz': at(0x100, b'HEAD'), '.nax0': at(0x40, b'NAX0'), '.npdm': at(0, b'META'), '.bfres': at(0, b'FRES'),
        '.bntx': at(0, b'BNTX'), '.szs': at(0, b'Yaz0'), '.sarc': at(0, b'SARC'), '.msbt': at(0, b'MsgStdBn'),
        '.arc': at(0, b'U\xaa8-'), '.bars': at(0, b'BARS'), '.bfsar': at(0, b'FSAR'), '.bfstm': at(0, b'FSTM'),
        '.bwav': at(0, b'BWAV'), '.bfsha': at(0, b'FSHA'),
        '.keys': ('header_key = ' + HEX + '\nmaster_key_00 = ' + HEX[:32] + '\n').encode(),
    }

    def test_every_forbidden_type_is_classified(self):
        self.assertEqual(set(guard.FORBIDDEN_SUFFIXES), set(self.SAMPLES) | set(guard.NAME_ONLY))

    def test_each_type_is_blocked_by_content_in_folder_zip_and_nested_zip(self):
        for suffix, data in sorted(self.SAMPLES.items()):
            with self.subTest(suffix=suffix):
                tag = suffix.strip('.')
                self.assertBlocked(self.put('plain-%s/runtime/data.bin' % tag, data).parent)
                inner = io.BytesIO()
                with zipfile.ZipFile(inner, 'w', zipfile.ZIP_DEFLATED) as z:
                    z.writestr('runtime/data.bin', data)
                archive = self.put('zip-%s/pkg.zip' % tag, inner.getvalue())
                self.assertBlocked(archive)
                outer = io.BytesIO()
                with zipfile.ZipFile(outer, 'w') as z:
                    z.writestr('SST/support.zip', inner.getvalue())
                self.assertBlocked(self.put('nested-%s/pkg.zip' % tag, outer.getvalue()))


class RenamedLibraryTests(Fixture):
    def test_renamed_game_library_is_blocked_by_its_export_name(self):
        for export in ('skygame.dll', 'SkyGame.dll', 'lasgame.dll'):
            with self.subTest(export=export):
                folder = self.put('renamed-%s/runtime/helper.dll' % export, pe(export)).parents[1]
                self.assertBlocked(folder, 'export name')

    def test_export_name_far_from_the_directory_is_still_found(self):
        # Past the streamed window: the guard seeks back for the name, in folders and in ZIPs.
        data = pe('skygame.dll', name_distance=0x30000, size=0x40000)
        self.assertBlocked(self.put('far/runtime/x.dll', data).parent, 'export name')
        archive = self.root / 'far.zip'
        with zipfile.ZipFile(archive, 'w', zipfile.ZIP_DEFLATED) as z:
            z.writestr('SST/runtime/x.dll', data)
        self.assertBlocked(archive, 'export name')

    def test_renamed_game_library_in_a_nested_zip_is_blocked(self):
        inner = io.BytesIO()
        with zipfile.ZipFile(inner, 'w') as z:
            z.writestr('lib/support.dll', pe('skygame.dll'))
        archive = self.root / 'outer.zip'
        with zipfile.ZipFile(archive, 'w') as z:
            z.writestr('SST/runtime.zip', inner.getvalue())
        self.assertBlocked(archive, 'export name')

    def test_other_libraries_and_broken_headers_pass(self):
        self.put('ok/avcodec-61.dll', pe('avcodec-61.dll'))
        self.put('ok/skyrecomp.exe', pe('skyrecomp.exe'))
        self.put('ok/short.dll', b'MZ' + b'\xff' * 100)
        self.put('ok/truncated.dll', pe('skygame.dll')[:0x300])
        self.assertClean(self.root / 'ok')


class ZipMetadataTests(Fixture):
    def zip_with(self, name, comment=b'', member_comment=b'', extra=b''):
        archive = self.root / name
        with zipfile.ZipFile(archive, 'w') as z:
            info = zipfile.ZipInfo('SST/readme.txt')
            info.comment, info.extra = member_comment, extra
            z.writestr(info, b'public')
            z.comment = comment
        return archive

    def test_home_paths_and_addresses_in_zip_metadata_are_blocked(self):
        self.assertBlocked(self.zip_with('a.zip', comment=b'built in ' + home('realperson')), 'home folder')
        self.assertBlocked(self.zip_with('b.zip', member_comment=home('realperson', 'win')), 'home folder')
        self.assertBlocked(self.zip_with('c.zip', member_comment=b'by ' + mail('someone.real', 'gmail.com')), 'email')
        self.assertBlocked(self.zip_with('d.zip', extra=b'\x99\x99\x20\x00' + home('realperson').ljust(32, b'/')), 'home folder')

    def test_absolute_path_stored_without_its_leading_slash_is_blocked(self):
        archive = self.root / 'e.zip'
        with zipfile.ZipFile(archive, 'w') as z:
            z.writestr(home('realperson').decode().lstrip('/') + '/SST/readme.txt', b'public')
        self.assertBlocked(archive, 'home folder')

    def test_file_inside_a_folder_named_home_or_users_is_not_a_home_path(self):
        # Only a folder below home/ or Users/ is a home folder; a file there is not a user name.
        archive = self.root / 'h.zip'
        with zipfile.ZipFile(archive, 'w') as z:
            for folder, leaf in (('home', 'index.md'), ('Users', 'list.md'), ('home', 'readme')):
                z.writestr('SST/docs/' + folder + chr(47) + leaf, b'public')
        self.assertClean(archive)
        with zipfile.ZipFile(archive, 'a') as z:
            z.writestr('SST/docs/home/' + 'qu' + 'inn' + '/', b'')
        self.assertBlocked(archive, 'home folder')
        # A user folder whose name the pattern stops inside (space, non-ASCII) is still a folder.
        for user in ('Quinn Rowe', 'Jos' + chr(233)):
            with self.subTest(user=user):
                spaced = self.root / ('spaced-' + str(len(user)) + '.zip')
                with zipfile.ZipFile(spaced, 'w') as z:
                    z.writestr('Users' + chr(47) + user + '/Desktop/x.txt', b'public')
                self.assertBlocked(spaced, 'home folder')

    def test_user_folder_starting_with_a_non_ascii_letter_is_refused(self):
        user = chr(201) + 'lodie'
        named = self.root / 'named.zip'
        with zipfile.ZipFile(named, 'w') as z:
            z.writestr('home' + chr(47) + user + '/notes.txt', b'public')
        self.assertBlocked(named, 'home folder')
        for index, text in enumerate(('C:' + chr(92) + 'Users' + chr(92) + user + chr(92) + 'x',
                                      chr(47) + 'home' + chr(47) + user + '/x')):
            with self.subTest(text=index):
                inside = self.root / ('inside-%d.zip' % index)
                with zipfile.ZipFile(inside, 'w') as z:
                    z.writestr('SST/log.txt', text.encode('utf-8'))
                    z.writestr('SST/wide.txt', text.encode('utf-16'))
                self.assertBlocked(inside, 'home folder')

    def test_guard_and_its_tests_pass_their_own_scan(self):
        # Both ship inside co-op-source.zip, which the Windows package guard scans.
        self.assertClean(SCRIPTS / 'package_guard.py')
        self.assertClean(Path(__file__))

    def test_plain_metadata_passes(self):
        self.assertClean(self.zip_with('f.zip', comment=b'SST test build', member_comment=b'icon' + mail('2x', 'png')[2:]))
        archive = self.root / 'g.zip'
        with zipfile.ZipFile(archive, 'w') as z:
            z.writestr('SST/icons/icon' + chr(64) + '2x.png', b'public')
        self.assertClean(archive)


class CommandLineTests(Fixture):
    def run_cli(self, *args):
        return subprocess.run([sys.executable, '-I', str(SCRIPTS / 'package_guard.py'), *map(str, args)],
                              capture_output=True, text=True, timeout=60)

    def test_exit_status(self):
        clean = self.put('cli/clean/READ-ME.txt', b'ok').parent
        self.assertEqual(self.run_cli(clean).returncode, 0)
        bad = self.put('cli/bad/a.nso', b'NSO0').parent
        result = self.run_cli(bad)
        self.assertEqual(result.returncode, 1)
        self.assertIn('FAIL', result.stdout)
        self.assertEqual(self.run_cli(self.put('cli/w/x.exe', home('zed') + b'/x').parent, '--pii', 'warn').returncode, 0)


class WindowsPackageIntegration(Fixture):
    """build-windows.py package() refuses game data before any delivery appears."""

    def setUp(self):
        super().setUp()
        self.builder = load('sst_windows_build_guard', SCRIPTS / 'build-windows.py')
        r = self.root
        for name in ('clang.exe', 'clang-23.exe', 'ld.lld.exe', 'libLLVM-23.dll', 'libclang-cpp.dll',
                     'libc++.dll', 'libunwind.dll', 'libwinpthread-1.dll'):
            self.put('native/bin/' + name)
        for name in ('include/stdio.h', 'x86_64-w64-mingw32/lib/crt2.o', 'lib/clang/23/include/stddef.h',
                     'lib/clang/23/lib/windows/libclang_rt.builtins-x86_64.a', 'LICENSE.TXT'):
            self.put('native/' + name)
        for name in ('libc++.dll', 'libunwind.dll', 'libwinpthread-1.dll'):
            self.put('cross/x86_64-w64-mingw32/bin/' + name)
        self.put('cross/LICENSE.TXT')
        for name in ('COPYING', 'COPYING.MinGW-w64-runtime.txt', 'COPYING.MinGW-w64.txt', 'COPYING.winpthreads.txt'):
            self.put('cross/x86_64-w64-mingw32/share/mingw32/' + name)
        self.put('.deps/windows-licenses/public.txt')
        for name in ('cpu.h', 'simd.h', 'simd_fp.h', 'gamelib.h', 'hle/hle_symbols.txt'):
            self.put('engine/runtime/' + name)
        self.put('engine/tools/gamelib_entry.c')
        for name in ('sst_online_init.py', 'sst_online.py', 'sst_online_transport.py'):
            self.put('launcher/' + name)
        for name in ('windows-package-readme.txt', 'windows-testing.md', 'beedle-purchases.md', 'windows-third-party.txt'):
            self.put('docs/' + name)
        for name in ('skyrecomp.exe', 'skyrecomp.dll.a'):
            self.put('runtime/' + name, b'MZ runtime fixture')
        for name in ('sst-session-host.exe', 'sst-network-check.exe'):
            self.put('helpers/' + name, b'MZ helper fixture')
        self.source = r / 'source.zip'
        with zipfile.ZipFile(self.source, 'w') as z:
            z.writestr('client/src/a.c', 'int a;')
        self.support = r / 'support'
        self.put('support/SDL3.dll')

    def package(self, target):
        with mock.patch.object(self.builder, 'ROOT', self.root), mock.patch.object(self.builder, 'SUPPORT', self.support), \
                mock.patch.object(self.builder, 'NATIVE_TC', self.root / 'native'), \
                contextlib.redirect_stdout(io.StringIO()):
            self.builder.package(self.root / 'cross', target, runtime_dir=self.root / 'runtime',
                                 network_dir=self.root / 'helpers', game_source_root=self.root / 'engine',
                                 source_archive=self.source)

    def assertNoDelivery(self, target):
        self.assertFalse(os.path.lexists(target))
        self.assertEqual(list(target.parent.glob(target.name + '*')), [])

    def test_clean_package_is_delivered(self):
        target = self.root / 'dist/clean.zip'
        self.package(target)
        self.assertTrue(target.is_file())

    def test_stray_game_files_in_support_cache_block_delivery(self):
        for name, data in (('skygame.dll', b'MZ'), ('romfs/a.bin', b'x'), ('blob.bin', at(0, b'NSO0')),
                           ('prod.keys', b'header_key = ' + HEX.encode())):
            with self.subTest(name=name):
                stray = self.put('support/' + name, data)
                target = self.root / 'dist' / (Path(name).name + '.zip')
                with self.assertRaisesRegex(self.builder.package_guard.PackageGuardError, 'guard'):
                    self.package(target)
                self.assertNoDelivery(target)
                stray.unlink()

    def test_symlink_in_support_cache_is_refused(self):
        os.symlink(self.put('elsewhere/game.bin', b'x'), self.support / 'linked.dll')
        target = self.root / 'dist/link.zip'
        with self.assertRaisesRegex(ValueError, 'Symlink'):
            self.package(target)
        self.assertNoDelivery(target)

    def test_symlink_in_compiler_or_license_inputs_is_refused(self):
        for folder in ('native/include', '.deps/windows-licenses'):
            with self.subTest(folder=folder):
                link = self.root / folder / 'linked.h'
                os.symlink(self.put('elsewhere/x.h', b'x'), link)
                target = self.root / 'dist' / (Path(folder).name + '.zip')
                with self.assertRaisesRegex(ValueError, 'Symlink'):
                    self.package(target)
                self.assertNoDelivery(target)
                link.unlink()

    def test_personal_home_path_in_runtime_blocks_delivery(self):
        self.put('runtime/skyrecomp.exe', b'MZ ' + home('quinn') + b'/Projects/sst/engine/runtime/x.c')
        target = self.root / 'dist/pii.zip'
        with self.assertRaisesRegex(Exception, 'quinn'):
            self.package(target)
        self.assertNoDelivery(target)

    def test_prefix_maps_hide_the_builder_home(self):
        flags = self.builder.prefix_map_flags()
        self.assertTrue(any(flag.startswith('-ffile-prefix-map=' + str(Path.home().resolve()) + '=') for flag in flags)
                        or any(c.isspace() for c in str(Path.home())))


class PlaytestIntegration(Fixture):
    def setUp(self):
        super().setUp()
        self.playtest = load('sst_make_playtest_guard', SCRIPTS / 'make-playtest.py')
        self.put('ci/skyrecomp.exe', b'MZ ci runtime')
        self.put('previous/SDL3.dll', b'MZ sdl')

    def run_tool(self, game=r'D:\Games\SSHD', zip_output=False):
        output = self.root / 'out/play'
        argv = ['--ci-artifact', str(self.root / 'ci'), '--previous-runtime', str(self.root / 'previous'),
                '--game-dir', game, '--output', str(output)] + (['--zip'] if zip_output else [])
        err = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(err):
            code = self.playtest.main(argv)
        return code, err.getvalue(), output

    def test_disguised_game_file_in_previous_runtime_is_refused(self):
        self.put('previous/data/blob.bin', at(0x200, b'NCA3'))
        code, err, output = self.run_tool()
        self.assertEqual(code, 2)
        self.assertIn('NCA', err)
        self.assertFalse(os.path.lexists(output))

    def test_personal_path_in_previous_runtime_is_refused(self):
        self.put('previous/sst-session-host.exe', b'MZ ' + home('quinn') + b'/build/client')
        code, err, output = self.run_tool()
        self.assertEqual(code, 2)
        self.assertIn('quinn', err)
        self.assertFalse(os.path.lexists(output))

    def test_tester_chosen_game_folder_is_only_a_warning(self):
        code, err, output = self.run_tool(game=home('Tester', 'win').decode() + r'\Games\SSHD', zip_output=True)
        self.assertEqual(code, 0, err)
        self.assertIn('WARN', err)
        self.assertTrue(output.with_name('play.zip').is_file())


class LauncherIntegration(Fixture):
    def setUp(self):
        super().setUp()
        sys.path.insert(0, str(ROOT / 'launcher'))
        self.addCleanup(sys.path.remove, str(ROOT / 'launcher'))
        import publish
        import build_bundle
        self.publish, self.bundle = publish, build_bundle

    def test_github_publish_refuses_before_any_gh_call(self):
        folder = self.root / 'release'
        self.put('release/sst-updates.json', b'{}')
        self.put('release/SST-runtime.zip', b'')
        with zipfile.ZipFile(folder / 'SST-runtime.zip', 'w') as z:
            z.writestr('Skyward Sword Together/romfs/a.bin', b'synthetic')
        with mock.patch.object(self.publish.subprocess, 'run') as run, \
                mock.patch.object(self.publish.subprocess, 'check_output') as check:
            with self.assertRaisesRegex(self.publish.UpdateError, 'romfs'):
                self.publish.github_publish(Path('/bin/false'), 'EpicCargo/x', folder, 'tag', 'title')
        run.assert_not_called()
        check.assert_not_called()
        self.assertFalse((folder / 'release-notes.txt').exists())

    def test_launcher_source_zip_is_allowlisted_and_refuses_links(self):
        self.put('launcher/sst_launcher.py', b'#')
        self.put('launcher/README.txt', b'r')
        self.put('launcher/tests/test_x.py', b'#')
        self.put('launcher/tests/__pycache__/test_x.cpython-312.pyc', home('quinn') + b'/x')
        self.put('launcher/settings.json', b'{"token": "x"}')
        self.put('launcher/debug.log', home('quinn'))
        self.put('launcher/.env', b'SECRET=1')
        names = sorted(p.relative_to(self.root / 'launcher').as_posix()
                       for p in self.bundle.source_files(self.root / 'launcher'))
        self.assertEqual(names, ['README.txt', 'sst_launcher.py', 'tests/test_x.py'])
        os.symlink(self.root / 'launcher/debug.log', self.root / 'launcher/linked.py')
        with self.assertRaises(self.publish.UpdateError):
            list(self.bundle.source_files(self.root / 'launcher'))


if __name__ == '__main__':
    unittest.main()
