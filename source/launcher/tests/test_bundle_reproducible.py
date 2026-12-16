"""Launcher bundle dry run from fake inputs: same inputs give the same bytes, the README is
docs/playing.md, and no build-machine path reaches any output. Nothing is published."""
import hashlib
import importlib.util
import json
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
import sst_launcher  # noqa: E402

_spec = importlib.util.spec_from_file_location('sst_release_dry_run', SOURCE / 'launcher/release.py')
release = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(release)
_spec = importlib.util.spec_from_file_location('sst_publish_test_helpers', Path(__file__).with_name('test_publish.py'))
_publish_tests = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_publish_tests)

PREFIX = 'Skyward Sword Together/'
ONLINE = {'online/__init__.py': 'sst_online_init.py', 'online/sst_online.py': 'sst_online.py',
          'online/sst_online_transport.py': 'sst_online_transport.py'}


def write_fake_pins(root):
    """scripts/publish-deps.json pinning the fake CA bundle and embedded Python (as fetch-publish-deps.py would)."""
    shutil.copy2(SOURCE / 'scripts/fetch-publish-deps.py', root / 'scripts/fetch-publish-deps.py')
    pins = json.loads((SOURCE / 'scripts/publish-deps.json').read_text())
    deps = root / '.deps/sst-launcher'
    pins['deps']['ca-bundle']['sha256'] = sst_launcher.digest(deps / 'ca-bundle.pem')
    files = {p.relative_to(deps / 'python-windows').as_posix(): sst_launcher.digest(p)
             for p in (deps / 'python-windows').rglob('*') if p.is_file()}
    pins['deps']['python-windows']['tree_sha256'] = hashlib.sha256(
        ''.join(f'{files[n]}  {n}\n' for n in sorted(files)).encode()).hexdigest()
    (root / 'scripts/publish-deps.json').write_text(json.dumps(pins))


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
    write_fake_pins(root)
    _publish_tests.write_linux_bundle(root / 'engine/build/skyrecomp')
    # The pinned base-tree generator sources, as git objects of the restored engine (publish.linux_generator).
    try:
        generator = publish.linux_generator(SOURCE)
    except sst_launcher.UpdateError:
        raise unittest.SkipTest('needs the restored engine (scripts/restore-engine.py)')
    subprocess.run(['git', 'init', '-q', str(root / 'engine')], check=True)
    for name, data in generator.items():
        if name != 'skygen/skygen':
            subprocess.run(['git', '-C', str(root / 'engine'), 'hash-object', '-w', '--stdin'], input=data,
                           check=True, capture_output=True)
    with zipfile.ZipFile(root / 'windows.zip', 'w') as z:
        for name, data in [('skyrecomp.exe', b'MZ fake runtime'), ('sst-session-host.exe', b'MZ fake host')]:
            z.writestr(zipfile.ZipInfo(PREFIX + name, (2020, 1, 1, 0, 0, 0)), data)
        for member, source in ONLINE.items():
            z.writestr(zipfile.ZipInfo(PREFIX + member, (2020, 1, 1, 0, 0, 0)), (root / 'launcher' / source).read_bytes())


def write_verification(root, folder):
    """The saved native-verification records release.py checks before building (all fake)."""
    folder.mkdir()
    windows = root / 'windows.zip'
    binaries = {name: sst_launcher.digest(root / name) for name in ('engine/build/skyrecomp', *release.ONLINE_VERIFIED)}
    binaries['windows/SST-Update-and-Play.exe'] = sst_launcher.digest(root / 'build/SST-Update-and-Play.exe')
    (folder / 'finalized.json').write_text(json.dumps({'complete': True, 'protocol': 47}))
    (folder / 'package.json').write_text(json.dumps({'privacy_checked': True, 'path': str(windows),
                                                     'sha256': sst_launcher.digest(windows)}))
    (folder / 'tested-binaries.json').write_text(json.dumps(binaries))
    # A previous release with a different skyrecomp.exe, so a patch ZIP is built.
    with zipfile.ZipFile(windows) as z:
        files = {i.filename[len(PREFIX):]: {'sha256': hashlib.sha256(z.read(i)).hexdigest(), 'size': i.file_size}
                 for i in z.infolist()}
    files['skyrecomp.exe'] = {'sha256': '0' * 64, 'size': 1}
    previous = folder / 'previous-manifest.json'
    previous.write_text(json.dumps({'schema': 1, 'app': sst_launcher.APP_ID, 'release_id': 'dry-0',
                                    'platform': 'windows-x86_64', 'entrypoint': 'skyrecomp.exe', 'files': files}))
    return previous


class BundleDryRun(unittest.TestCase):
    """release.py (without --publish) and build_bundle.py on fake inputs, twice."""
    # Assembled at run time: this file itself ships in SST-Launcher-Source.zip.
    CANARY = 'sstcanary' + 'user'

    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix='sst-bundle-dry-')
        cls.base = Path(cls.temporary.name)
        cls.outputs = []
        # Separate build folders, file times, file modes (a drvfs checkout is all 0777) and umask:
        # only the inputs' bytes may matter.
        for run, (stamp, mode, umask) in enumerate([(1_700_000_000, 0o644, 0o022), (1_800_000_000, 0o777, 0o077)]):
            root = cls.base / (cls.CANARY + '-build%d' % run) / 'project'
            make_root(root)
            previous = write_verification(root, root / 'verification')
            for path in root.rglob('*'):
                if path.is_file():
                    path.chmod(mode)
                os.utime(path, (stamp, stamp), follow_symlinks=False)
            out = cls.base / ('out-%d' % run)
            env = {k: v for k, v in os.environ.items() if k not in ('SOURCE_DATE_EPOCH', 'USERPROFILE')}
            home = cls.base / ('home-' + cls.CANARY)
            home.mkdir(exist_ok=True)
            env.update(HOME=str(home), USER=cls.CANARY, LOGNAME=cls.CANARY, USERNAME=cls.CANARY)
            old_umask = os.umask(umask)
            try:
                subprocess.run([sys.executable, '-I', str(root / 'launcher/release.py'),
                                '--verification-dir', str(root / 'verification'), '--id', 'dry-1', '--sequence', '1',
                                '--out', str(out), '--previous', str(previous)],
                               check=True, cwd=root, env=env, stdout=subprocess.DEVNULL, timeout=60)
            finally:
                os.umask(old_umask)
            cls.outputs.append(out)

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

    def test_zip_members_carry_no_build_time_or_mode(self):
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
        self.assertEqual(modes['SST/versions/dry-1/skygen/skygen'], 0o755)
        self.assertEqual(modes['SST/versions/dry-1/skygen/gen.py'], 0o644)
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

    def test_runtime_readme_states_only_the_current_protocol(self):
        # README-SST.txt (docs/windows-package-readme.txt) must state only the source's protocol,
        # with no old per-revision notes, as docs/playing.md requires the same build.
        protocol = publish.source_protocol(SOURCE)
        with zipfile.ZipFile(self.outputs[0] / 'SST-runtime-linux-x86_64-dry-1.zip') as z:
            text = z.read('README-SST.txt').decode('utf-8')
        self.assertIn('protocol%d' % protocol, text.split('\n', 1)[0])
        self.assertIn('Everyone must use protocol%d.' % protocol, text)
        for claim in re.findall(r'(?i)protocol ?(\d+)', text):
            self.assertEqual(int(claim), protocol)
        # Players use the launcher; the standalone flow is only an advanced section.
        self.assertIn('Update & Play', text)
        self.assertIn('"The game folder"', text)
        self.assertLess(len(text.splitlines()), 80)

    def test_markdown_text_conversion(self):
        text = build_bundle.markdown_text('# T\n\nSee [x](#a), [hosting.md](hosting.md) and [the guide](hosting.md).\n'
                                          '<!-- hidden -->\n| A | B |\n| --- | --- |\n| **k** | `v` |\n')
        self.assertEqual(text, 'T\n=\n\nSee x, docs/hosting.md and the guide (docs/hosting.md).\n- k: "v"\n')

    def test_no_build_path_or_user_name_in_any_output(self):
        # The build ran with a canary user name, home and folder names; none may reach an output.
        needles = (self.CANARY.encode(), str(self.base).encode())
        for path in self.outputs[0].iterdir():
            blobs = [(path.name, path.read_bytes())]
            if path.suffix == '.zip':
                with zipfile.ZipFile(path) as z:
                    blobs.append((path.name + ' comment', z.comment))
                    for info in z.infolist():
                        blobs.append((path.name + '!' + info.filename,
                                      z.read(info) + info.filename.encode() + info.extra + info.comment))
            for name, blob in blobs:
                for needle in needles:
                    with self.subTest(file=name, needle=needle):
                        self.assertFalse(needle in blob, name)

    def test_patch_zip_is_built_from_the_previous_manifest(self):
        with zipfile.ZipFile(self.outputs[0] / 'SST-patch-windows-x86_64-dry-0-to-dry-1.zip') as z:
            self.assertEqual(z.namelist(), [PREFIX + 'skyrecomp.exe'])

    def test_guard_passes_every_output(self):
        guard = publish.enforce_clean(self.outputs[0], 'dry run')
        self.assertEqual([f for f in guard if f.blocking], [])


class PublisherErrors(unittest.TestCase):
    """A publisher on a fresh checkout: a missing input is one sentence naming it, nothing is written,
    and the same --out works once the input is there."""

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='sst-publisher ü ')
        self.root = Path(self.temporary.name) / 'project'
        make_root(self.root)
        self.previous = write_verification(self.root, self.root / 'verification')
        self.out = Path(self.temporary.name) / 'out'

    def tearDown(self):
        self.temporary.cleanup()

    def release(self):
        return subprocess.run([sys.executable, '-I', str(self.root / 'launcher/release.py'), '--verification-dir',
                               str(self.root / 'verification'), '--id', 'dry-1', '--sequence', '1', '--out', str(self.out),
                               '--previous', str(self.previous)], cwd=self.root, capture_output=True, text=True, timeout=60)

    def assert_plain_failure(self, result, *needles):
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertNotIn('Traceback', result.stderr)
        for needle in needles:
            self.assertIn(needle, result.stderr)

    def test_missing_prerequisite_is_named_and_out_stays_reusable(self):
        for name, hint in [('build/SST-Update-and-Play.exe', 'bootstrap_windows.c'),
                           ('.deps/sst-launcher/python-windows/pythonw.exe', 'embedded Windows Python'),
                           ('.deps/sst-launcher/ca-bundle.pem', 'CA bundle')]:
            with self.subTest(name=name):
                path = self.root / name
                data = path.read_bytes()
                path.unlink()
                self.assert_plain_failure(self.release(), name, hint, 'Nothing was built')
                self.assertFalse(self.out.exists() and any(self.out.iterdir()))
                path.write_bytes(data)
        result = self.release()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue((self.out / 'SST-Launcher-Windows.zip').is_file())

    def test_unpinned_ca_bundle_or_python_is_refused(self):
        for name in ('.deps/sst-launcher/ca-bundle.pem', '.deps/sst-launcher/python-windows/Lib/os.py'):
            with self.subTest(name=name):
                path = self.root / name
                data = path.read_bytes()
                path.write_bytes(data + b'# system copy\n')
                self.assert_plain_failure(self.release(), 'differs from its pin', 'fetch-publish-deps.py', 'Nothing was built')
                self.assertFalse(self.out.exists() and any(self.out.iterdir()))
                path.write_bytes(data)

    def test_publish_needs_the_pinned_gh_before_building(self):
        result = subprocess.run([sys.executable, '-I', str(self.root / 'launcher/release.py'), '--verification-dir',
                                 str(self.root / 'verification'), '--id', 'dry-1', '--sequence', '1', '--out', str(self.out),
                                 '--previous', str(self.previous), '--publish'], cwd=self.root, capture_output=True,
                                text=True, timeout=60)
        self.assert_plain_failure(result, 'gh_2.103.3_linux_amd64', 'fetch-publish-deps.py')
        self.assertFalse(self.out.exists() and any(self.out.iterdir()))

    def test_launcher_exe_must_be_the_ci_artifacts(self):
        path = self.root / 'build/SST-Update-and-Play.exe'
        data = path.read_bytes()
        path.write_bytes(b'MZ hand-built launcher')
        self.assert_plain_failure(self.release(), 'differs from the CI artifact')
        self.assertFalse(self.out.exists() and any(self.out.iterdir()))
        path.write_bytes(data)

    def test_missing_verification_record_says_how_to_make_it(self):
        (self.root / 'verification/finalized.json').unlink()
        self.assert_plain_failure(self.release(), 'finalized.json', 'make-verification.py')


class BundleFailureLeavesOutUnchanged(unittest.TestCase):
    """build_bundle.py failing after its first output (here: the Linux runtime, after the Windows
    runtime ZIP) leaves --out exactly as it was: no partial assets, pre-existing files untouched."""

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='sst-bundle-fail-')
        self.base = Path(self.temporary.name)
        self.root = self.base / 'project'
        make_root(self.root)
        # Passes the up-front input check but fails inside linux_release, after windows_release wrote.
        (self.root / 'launcher/sst_online_init.py').unlink()

    def tearDown(self):
        self.temporary.cleanup()

    def bundle(self, out):
        return subprocess.run([sys.executable, '-I', str(self.root / 'launcher/build_bundle.py'),
                               '--windows', str(self.root / 'windows.zip'),
                               '--linux', str(self.root / 'engine/build/skyrecomp'), '--out', str(out),
                               '--id', 'dry-1', '--sequence', '1', '--protocol', '47'],
                              cwd=self.root, capture_output=True, text=True, timeout=60)

    def snapshot(self, folder):
        return {p.relative_to(folder).as_posix(): p.read_bytes() for p in sorted(folder.rglob('*')) if p.is_file()}

    def test_existing_out_keeps_only_its_own_files(self):
        out = self.base / 'out'
        out.mkdir()
        (out / 'keep.txt').write_bytes(b'mine\n')
        (out / 'sst-updates.json').write_bytes(b'{"older": true}\n')
        before = self.snapshot(out)
        result = self.bundle(out)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn('companion modules', result.stderr)
        self.assertEqual(self.snapshot(out), before)
        self.assertEqual(sorted(p.name for p in self.base.iterdir()), ['out', 'project'])

    def test_new_out_is_not_left_behind(self):
        out = self.base / 'fresh' / 'out'
        result = self.bundle(out)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertFalse(out.exists() and any(out.iterdir()))
        self.assertFalse(out.parent.exists() and any(p.name != 'out' for p in out.parent.iterdir()))

    def test_existing_out_receives_assets_on_success(self):
        (self.root / 'launcher/sst_online_init.py').write_bytes((SOURCE / 'launcher/sst_online_init.py').read_bytes())
        out = self.base / 'out'
        out.mkdir()
        (out / 'keep.txt').write_bytes(b'mine\n')
        result = self.bundle(out)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((out / 'keep.txt').read_bytes(), b'mine\n')
        sums = (out / 'SHA256SUMS.txt').read_text()
        self.assertIn('  keep.txt\n', sums)
        self.assertIn('  SST-Launcher-Linux.zip\n', sums)
        self.assertEqual(sorted(p.name for p in self.base.iterdir()), ['out', 'project'])

    def test_name_collision_in_out_writes_nothing(self):
        (self.root / 'launcher/sst_online_init.py').write_bytes((SOURCE / 'launcher/sst_online_init.py').read_bytes())
        out = self.base / 'out'
        out.mkdir()
        (out / 'SST-Launcher.py').write_bytes(b'older\n')
        before = self.snapshot(out)
        result = self.bundle(out)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertNotIn('Traceback', result.stderr)
        self.assertEqual(self.snapshot(out), before)
        self.assertEqual(sorted(p.name for p in self.base.iterdir()), ['out', 'project'])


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
