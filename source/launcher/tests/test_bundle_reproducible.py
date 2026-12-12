"""Launcher bundle dry run from fake inputs: same inputs give the same bytes, the README is
docs/playing.md, and no build-machine path reaches any output. Nothing is published."""
import getpass
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile

SOURCE = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(SOURCE / 'launcher'))
import build_bundle  # noqa: E402
import publish  # noqa: E402

PREFIX = 'Skyward Sword Together/'
ONLINE = {'online/__init__.py': 'sst_online_init.py', 'online/sst_online.py': 'sst_online.py',
          'online/sst_online_transport.py': 'sst_online_transport.py'}


def make_root(root):
    """A copy of the release inputs build_bundle.py reads, with fake binaries."""
    shutil.copytree(SOURCE / 'launcher', root / 'launcher', ignore=shutil.ignore_patterns('__pycache__'))
    for name in ('scripts/package_guard.py', 'docs/playing.md', 'docs/windows-package-readme.txt', 'client/src/sst_net.h'):
        (root / name).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(SOURCE / name, root / name)
    fakes = {
        '.deps/sst-launcher/python-windows/pythonw.exe': b'MZ fake pythonw',
        '.deps/sst-launcher/python-windows/Lib/os.py': b'# fake stdlib\n',
        '.deps/sst-launcher/ca-bundle.pem': b'-----BEGIN CERTIFICATE-----\nfake\n',
        'build/SST-Update-and-Play.exe': b'MZ fake launcher',
        'client/build/sst-session-host': b'\x7fELF fake helper',
        'engine/build/skyrecomp': b'\x7fELF fake engine',
        'engine/tools/gamelib_entry.c': b'/* entry */\n',
        'engine/runtime/hle/hle_symbols.txt': b'sym\n',
        **{'engine/runtime/' + n: b'/* header */\n' for n in ('cpu.h', 'simd.h', 'simd_fp.h', 'gamelib.h')},
    }
    for name, data in fakes.items():
        (root / name).parent.mkdir(parents=True, exist_ok=True)
        (root / name).write_bytes(data)
    with zipfile.ZipFile(root / 'windows.zip', 'w') as z:
        for name, data in [('skyrecomp.exe', b'MZ fake runtime'), ('sst-session-host.exe', b'MZ fake host')]:
            z.writestr(zipfile.ZipInfo(PREFIX + name, (2020, 1, 1, 0, 0, 0)), data)
        for member, source in ONLINE.items():
            z.writestr(zipfile.ZipInfo(PREFIX + member, (2020, 1, 1, 0, 0, 0)), (root / 'launcher' / source).read_bytes())


class BundleDryRun(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix='sst-bundle-dry-')
        cls.base = Path(cls.temporary.name)
        cls.outputs = []
        # Two separate build folders, different file times and umask: only the inputs' bytes may matter.
        for run, (stamp, umask) in enumerate([(1_700_000_000, 0o022), (1_800_000_000, 0o077)]):
            root = cls.base / ('build-%d' % run) / 'project'
            make_root(root)
            for path in root.rglob('*'):
                os.utime(path, (stamp, stamp), follow_symlinks=False)
            out = cls.base / ('out-%d' % run)
            env = {k: v for k, v in os.environ.items() if k != 'SOURCE_DATE_EPOCH'}
            previous = os.umask(umask)
            try:
                subprocess.run([sys.executable, '-I', str(root / 'launcher/build_bundle.py'), '--out', str(out),
                                '--windows', str(root / 'windows.zip'), '--linux', str(root / 'engine/build/skyrecomp'),
                                '--id', 'dry-1', '--sequence', '1'],
                               check=True, cwd=root, env=env, stdout=subprocess.DEVNULL, timeout=60)
            finally:
                os.umask(previous)
            cls.outputs.append(out)
        cls.root = cls.base / 'build-0' / 'project'

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def files(self, out):
        return {p.name: p.read_bytes() for p in sorted(out.iterdir())}

    def test_same_inputs_give_the_same_bytes(self):
        first, second = (self.files(out) for out in self.outputs)
        self.assertEqual(sorted(first), sorted(second))
        for name in first:
            with self.subTest(name=name):
                self.assertEqual(first[name], second[name])

    def test_zip_members_carry_no_build_time_or_umask(self):
        for path in self.outputs[0].glob('*.zip'):
            if path.name.startswith('SST-runtime-windows'):
                continue  # copied unchanged from the verified Windows package
            with zipfile.ZipFile(path) as z:
                for info in z.infolist():
                    with self.subTest(zip=path.name, member=info.filename):
                        self.assertEqual(info.date_time, (1980, 1, 1, 0, 0, 0))
                        self.assertIn((info.external_attr >> 16) & 0o777, (0o644, 0o755))
                        self.assertEqual(info.comment, b'')

    def test_linux_programs_stay_executable(self):
        with zipfile.ZipFile(self.outputs[0] / 'SST-Launcher-Linux.zip') as z:
            modes = {i.filename: (i.external_attr >> 16) & 0o777 for i in z.infolist()}
        self.assertEqual(modes['SST/Start SST.sh'], 0o755)
        self.assertEqual(modes['SST/versions/dry-1/skyrecomp'], 0o755)
        self.assertEqual(modes['SST/versions/dry-1/README-SST.txt'], 0o644)

    def test_package_readme_is_docs_playing_md(self):
        expected = build_bundle.package_readme(SOURCE)
        playing = (SOURCE / 'docs/playing.md').read_text(encoding='utf-8')
        for name in ('SST-Launcher-Windows.zip', 'SST-Launcher-Linux.zip'):
            with zipfile.ZipFile(self.outputs[0] / name) as z:
                self.assertEqual(z.read('SST/READ-ME-FIRST.txt').decode('utf-8'), expected)
        for heading in re.findall(r'^#+\s+(.*)$', playing, re.M):
            self.assertIn('\n' + heading + '\n', expected)
        for leftover in ('<!--', '**', '](', '|---', 'Sources:'):
            self.assertNotIn(leftover, expected)
        for phrase in ('Update & Play', 'Host & Play', 'TCP 7623: required', 'Save and settings', 'Restore a save backup'):
            self.assertIn(phrase, expected)

    def test_markdown_text_conversion(self):
        text = build_bundle.markdown_text('# T\n\nSee [x](#a), [hosting.md](hosting.md) and [the guide](hosting.md).\n'
                                          '<!-- hidden -->\n| A | B |\n| --- | --- |\n| **k** | `v` |\n')
        self.assertEqual(text, 'T\n=\n\nSee x, docs/hosting.md and the guide (docs/hosting.md).\n- k: "v"\n')

    def test_no_build_path_or_user_name_in_any_output(self):
        needles = {str(self.base).encode(), self.base.name.encode(), str(Path.home()).encode()}
        user = getpass.getuser()
        if user.casefold() not in {'root', 'runner', 'user'}:
            needles.add(user.encode())
        for path in self.outputs[0].iterdir():
            blobs = [(path.name, path.read_bytes())]
            if path.suffix == '.zip':
                with zipfile.ZipFile(path) as z:
                    blobs.append((path.name + ' comment', z.comment))
                    for info in z.infolist():
                        blobs.append((path.name + '!' + info.filename, z.read(info) + info.filename.encode() + info.extra + info.comment))
            for name, blob in blobs:
                for needle in needles:
                    with self.subTest(file=name, needle=needle):
                        self.assertFalse(needle in blob, name)

    def test_guard_passes_every_output(self):
        guard = publish.enforce_clean(self.outputs[0], 'dry run')
        self.assertEqual([f for f in guard if f.blocking], [])


class ZipAddTests(unittest.TestCase):
    def test_source_date_epoch_sets_the_member_time(self):
        with tempfile.TemporaryDirectory() as folder:
            archive = Path(folder) / 'a.zip'
            env = dict(os.environ)
            try:
                os.environ['SOURCE_DATE_EPOCH'] = '1767225600'  # 2026-01-01
                with zipfile.ZipFile(archive, 'w') as z:
                    publish.zip_add(z, 'a.txt', data=b'x')
            finally:
                os.environ.clear()
                os.environ.update(env)
            with zipfile.ZipFile(archive) as z:
                self.assertEqual(z.getinfo('a.txt').date_time, (2026, 1, 1, 0, 0, 0))


if __name__ == '__main__':
    unittest.main()
