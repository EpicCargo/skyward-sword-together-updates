"""Offline checks for scripts/fetch-publish-deps.py with fake archives; nothing is downloaded."""
import hashlib
import importlib.util
import io
import json
from pathlib import Path
import tarfile
import tempfile
import unittest
import zipfile


SCRIPTS = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('sst_publish_deps', SCRIPTS / 'fetch-publish-deps.py')
deps = importlib.util.module_from_spec(spec)
spec.loader.exec_module(deps)

GH = 'https://github.com/cli/cli/releases/download/v9.9.9/gh_9.9.9_linux_amd64.tar.gz'
PY = 'https://www.python.org/ftp/python/9.9.9/python-9.9.9-embed-amd64.zip'
CA = 'https://curl.se/ca/cacert-2099-01-01.pem'


def tar_bytes(members):
    stream = io.BytesIO()
    with tarfile.open(fileobj=stream, mode='w:gz') as tar:
        for name, data, mode, kind in members:
            info = tarfile.TarInfo(name)
            info.mode = mode
            if kind == 'file':
                info.size = len(data)
                tar.addfile(info, io.BytesIO(data))
            else:
                info.type = kind
                info.linkname = data
                tar.addfile(info)
    return stream.getvalue()


def zip_bytes(members):
    stream = io.BytesIO()
    with zipfile.ZipFile(stream, 'w') as archive:
        for name, data in members.items():
            archive.writestr(name, data)
    return stream.getvalue()


GH_FILES = {'bin/gh': b'\x7fELF fake gh', 'LICENSE': b'MIT\n'}
PY_FILES = {'pythonw.exe': b'MZ fake pythonw', 'python399._pth': b'python399.zip\n.\n', 'python399.zip': b'PK fake'}
CA_BYTES = b'-----BEGIN CERTIFICATE-----\nfake\n-----END CERTIFICATE-----\n'


def tree_of(files):
    return deps.tree_digest_of({name: hashlib.sha256(data).hexdigest() for name, data in files.items()})


def pin(url, blob, kind, target, **extra):
    return dict(url=url, sha256=hashlib.sha256(blob).hexdigest(), size=len(blob), format=kind, target=target,
                pin_source='test fixture', **extra)


class Fake:
    """Serves fixed bytes per URL and counts requests."""
    def __init__(self, blobs):
        self.blobs, self.calls = dict(blobs), []

    def __call__(self, url, path, size):
        self.calls.append(url)
        path.write_bytes(self.blobs[url])


class PublishDeps(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='sst-publish-deps-')
        self.root = Path(self.temporary.name)
        self.gh = tar_bytes([('gh_9.9.9_linux_amd64/bin/gh', GH_FILES['bin/gh'], 0o755, 'file'),
                             ('gh_9.9.9_linux_amd64/LICENSE', GH_FILES['LICENSE'], 0o644, 'file')])
        self.py = zip_bytes(PY_FILES)
        self.pins = {'schema': 1, 'dest': '.deps/sst-launcher', 'deps': {
            'gh': pin(GH, self.gh, 'tar.gz', 'gh_9.9.9_linux_amd64', root='gh_9.9.9_linux_amd64/',
                      tree_sha256=tree_of(GH_FILES), executables=['bin/gh']),
            'python-windows': pin(PY, self.py, 'zip', 'python-windows', tree_sha256=tree_of(PY_FILES)),
            'ca-bundle': pin(CA, CA_BYTES, 'file', 'ca-bundle.pem')}}
        self.fake = Fake({GH: self.gh, PY: self.py, CA: CA_BYTES})
        self.dest = self.root / '.deps/sst-launcher'

    def tearDown(self):
        self.temporary.cleanup()

    def run_fetch(self, **kwargs):
        return deps.fetch_all(self.root, deps.validate_pins(self.pins), download=self.fake, **kwargs)

    def leftovers(self):
        return sorted(p.name for p in self.dest.iterdir() if p.name.startswith('.')) if self.dest.exists() else []

    def test_fetch_extracts_expected_layout(self):
        self.run_fetch()
        self.assertEqual((self.dest / 'gh_9.9.9_linux_amd64/bin/gh').read_bytes(), GH_FILES['bin/gh'])
        self.assertTrue((self.dest / 'gh_9.9.9_linux_amd64/bin/gh').stat().st_mode & 0o100)
        self.assertFalse((self.dest / 'gh_9.9.9_linux_amd64/LICENSE').stat().st_mode & 0o111)
        self.assertEqual(sorted(p.name for p in (self.dest / 'python-windows').iterdir()), sorted(PY_FILES))
        self.assertEqual((self.dest / 'ca-bundle.pem').read_bytes(), CA_BYTES)
        self.assertEqual(self.leftovers(), [])
        for name in self.pins['deps']:
            self.assertIsNone(deps.check_installed(self.root, name, self.pins))

    def test_second_run_downloads_nothing(self):
        self.run_fetch()
        self.assertEqual(len(self.fake.calls), 3)
        self.run_fetch()
        self.assertEqual(len(self.fake.calls), 3)

    def test_hash_mismatch_refuses_and_leaves_nothing(self):
        for url in (GH, PY, CA):
            with self.subTest(url=url):
                self.fake.blobs[url] = self.fake.blobs[url][:-1] + b'X'
                with self.assertRaisesRegex(deps.PublishDepsError, 'SHA256'):
                    self.run_fetch()
                self.fake.blobs = {GH: self.gh, PY: self.py, CA: CA_BYTES}
                self.assertEqual(self.leftovers(), [])
                name = next(n for n, p in self.pins['deps'].items() if p['url'] == url)
                self.assertFalse((self.dest / self.pins['deps'][name]['target']).exists())

    def test_extracted_tree_must_match_pin(self):
        self.pins['deps']['python-windows']['tree_sha256'] = '0' * 64
        with self.assertRaisesRegex(deps.PublishDepsError, 'python-windows'):
            self.run_fetch()
        self.assertFalse((self.dest / 'python-windows').exists())
        self.assertEqual(self.leftovers(), [])

    def test_hostile_members_are_refused(self):
        cases = {
            'traversal': tar_bytes([('gh_9.9.9_linux_amd64/../evil', b'x', 0o644, 'file')]),
            'absolute': tar_bytes([('/gh_9.9.9_linux_amd64/evil', b'x', 0o644, 'file')]),
            'symlink': tar_bytes([('gh_9.9.9_linux_amd64/bin/gh', '/etc/passwd', 0o777, tarfile.SYMTYPE)]),
            'hardlink': tar_bytes([('gh_9.9.9_linux_amd64/bin/gh', '/etc/passwd', 0o644, tarfile.LNKTYPE)]),
            'outside root': tar_bytes([('other/bin/gh', b'x', 0o755, 'file')]),
        }
        for label, blob in cases.items():
            with self.subTest(label=label):
                self.pins['deps']['gh'].update(sha256=hashlib.sha256(blob).hexdigest(), size=len(blob))
                self.fake.blobs[GH] = blob
                with self.assertRaises(deps.PublishDepsError):
                    self.run_fetch()
                self.assertFalse((self.dest / 'gh_9.9.9_linux_amd64').exists())
                self.assertFalse((self.root / 'evil').exists() or (self.dest / 'evil').exists())
        blob = zip_bytes({'../evil.dll': b'x'})
        self.pins['deps']['python-windows'].update(sha256=hashlib.sha256(blob).hexdigest(), size=len(blob))
        self.fake.blobs[PY] = blob
        with self.assertRaises(deps.PublishDepsError):
            self.run_fetch()
        self.assertFalse((self.dest / 'python-windows').exists())

    def test_changed_install_is_refused_unless_replaced(self):
        self.run_fetch()
        (self.dest / 'python-windows/extra.txt').write_text('local change')
        (self.dest / 'ca-bundle.pem').write_bytes(b'system bundle')
        self.assertIn('differs', deps.check_installed(self.root, 'python-windows', self.pins))
        self.assertIn('differs', deps.check_installed(self.root, 'ca-bundle', self.pins))
        with self.assertRaisesRegex(deps.PublishDepsError, '--replace'):
            self.run_fetch()
        self.assertTrue((self.dest / 'python-windows/extra.txt').exists())
        self.run_fetch(replace=True)
        self.assertFalse((self.dest / 'python-windows/extra.txt').exists())
        self.assertEqual((self.dest / 'ca-bundle.pem').read_bytes(), CA_BYTES)
        self.assertEqual(self.leftovers(), [])

    def test_lost_exec_bit_is_a_difference(self):
        self.run_fetch()
        (self.dest / 'gh_9.9.9_linux_amd64/bin/gh').chmod(0o644)
        self.assertIn('executable', deps.check_installed(self.root, 'gh', self.pins))

    def test_missing_install_is_reported(self):
        self.assertIn('missing', deps.check_installed(self.root, 'ca-bundle', self.pins))

    def test_only_official_urls_and_safe_targets_are_accepted(self):
        bad = [('url', 'https://example.com/gh.tar.gz'), ('url', 'http://github.com/cli/cli/releases/download/x'),
               ('url', 'https://github.com/someone/cli/releases/download/x'), ('target', '../gh'),
               ('target', 'a/b'), ('sha256', 'abc'), ('format', 'exe')]
        for key, value in bad:
            with self.subTest(key=key, value=value):
                pins = json.loads(json.dumps(self.pins))
                pins['deps']['gh'][key] = value
                with self.assertRaises(deps.PublishDepsError):
                    deps.validate_pins(pins)
        pins = json.loads(json.dumps(self.pins))
        pins['deps']['ca-bundle']['url'] = 'https://curl.se/ca/cacert.pem'  # unversioned: not pinnable
        with self.assertRaises(deps.PublishDepsError):
            deps.validate_pins(pins)

    def test_repository_pins_are_valid(self):
        pins = deps.load_pins()
        self.assertEqual(set(pins['deps']), {'gh', 'python-windows', 'ca-bundle'})
        self.assertEqual(pins['dest'], '.deps/sst-launcher')
        for entry in pins['deps'].values():
            self.assertTrue(entry['pin_source'])
        # Layout build_bundle.py and release.py read.
        self.assertEqual(pins['deps']['gh']['target'], 'gh_2.103.3_linux_amd64')
        self.assertEqual(pins['deps']['python-windows']['target'], 'python-windows')
        self.assertEqual(pins['deps']['ca-bundle']['target'], 'ca-bundle.pem')


if __name__ == '__main__':
    unittest.main()
