"""File contracts and real, never-executed ELF link fixtures for Linux CI."""
import copy
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

SCRIPTS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SCRIPTS))
import linux_link_interfaces
from linux_link_interfaces import (RUNTIME_RUNPATH, SDL_BACKENDS, SYSTEM_LIBRARY, build_interfaces, bundle_libraries,
                                   inspect_elf, load_interfaces, validate_bundled_library, validate_library,
                                   validate_runtime)

CONFIG = SCRIPTS.parent / 'third_party/linux-link-interfaces-v202.json'

def fixture():
    return dict(soname='libSDL3.so.0', real_library_sha256='a' * 64, symbols=[
        dict(name='SDL_LinkContract', kind='FUNC', binding='GLOBAL', size=20, version='SDL3_0.0.0'),
        dict(name='SDL_LinkData', kind='OBJECT', binding='GLOBAL', size=16, version='SDL3_0.0.0'),
        dict(name='SDL_LinkWeak', kind='FUNC', binding='WEAK', size=8, version='SDL3_0.0.0')])

class MetadataContracts(unittest.TestCase):
    def test_frozen_public_interfaces_load(self):
        config = load_interfaces(CONFIG)
        self.assertEqual(len(config['libraries']), 6)
        self.assertGreater(sum(len(r['symbols']) for r in config['libraries']), 2000)

    def test_duplicate_symbol_has_no_ambiguous_definition(self):
        library = fixture()
        library['symbols'].append(copy.deepcopy(library['symbols'][0]))
        with self.assertRaises(ValueError):
            validate_library(library)

    def test_mixed_versions_are_not_flattened(self):
        library = fixture()
        library['symbols'][0]['version'] = 'SDL3_1.0.0'
        with self.assertRaises(ValueError):
            validate_library(library)

    def test_object_size_cannot_be_missing(self):
        library = fixture()
        del library['symbols'][1]['size']
        with self.assertRaises(ValueError):
            validate_library(library)

    def test_dependency_identity_is_required(self):
        library = fixture()
        library['real_library_sha256'] = ''
        with self.assertRaises(ValueError):
            validate_library(library)

    def test_incomplete_dependency_set_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'interfaces.json'
            path.write_text(json.dumps(dict(format=1, architecture='x86_64-linux-gnu', libraries=[fixture()])))
            with self.assertRaises(ValueError):
                load_interfaces(path)

    def test_wrong_architecture_rejected_before_tool_execution(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'wrong.elf'
            path.write_bytes(b'\x7fELF\x01\x01' + bytes(58))
            with self.assertRaises(ValueError):
                inspect_elf(path)

class PackagedSearchPath(unittest.TestCase):
    """The linked runtime has no search path; the packaged one searches exactly $ORIGIN/lib."""
    def check(self, search_path, allowed):
        config = load_interfaces(CONFIG)
        needed = [r['soname'] for r in config['libraries']]
        elf = dict(needed=needed, imports=[], search_path=search_path, has_runtime_search_path=bool(search_path))
        with mock.patch.object(linux_link_interfaces, 'inspect_elf', return_value=elf):
            return validate_runtime('skyrecomp', config, search_path=allowed)

    def test_only_the_bundle_folder_is_searched(self):
        self.check([], None)
        self.check([RUNTIME_RUNPATH], RUNTIME_RUNPATH)
        for search_path, allowed in (([RUNTIME_RUNPATH], None), (['/runner/link-prefix/lib'], None),
                                     (['/runner/link-prefix/lib'], RUNTIME_RUNPATH), ([], RUNTIME_RUNPATH),
                                     ([RUNTIME_RUNPATH + ':/usr/lib'], RUNTIME_RUNPATH)):
            with self.subTest(search_path=search_path, allowed=allowed), self.assertRaises(ValueError):
                self.check(search_path, allowed)

    def test_bundled_libraries_may_need_only_base_system_libraries(self):
        for name in ('libc.so.6', 'libm.so.6', 'libstdc++.so.6', 'libgcc_s.so.1', 'ld-linux-x86-64.so.2', 'libvulkan.so.1'):
            self.assertTrue(SYSTEM_LIBRARY.fullmatch(name), name)
        for name in ('libpostproc.so.59', 'libx264.so.164', 'libvulkan.so', 'libSDL3.so.0', 'libz.so.1'):
            self.assertFalse(SYSTEM_LIBRARY.fullmatch(name), name)

def runtime_ci():
    import importlib.util
    spec = importlib.util.spec_from_file_location('linux_runtime_ci', SCRIPTS / 'build-linux-runtime-ci.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module

class HelperContracts(unittest.TestCase):
    """The Linux artifact ships the launcher's network helpers, as the Windows artifact does."""
    def test_artifact_names_match_what_publish_packages(self):
        ci = runtime_ci()
        self.assertEqual(ci.HELPERS, ('sst-session-host', 'sst-network-check'))
        publish = (SCRIPTS.parent / 'launcher/publish.py').read_text()
        for name in ci.HELPERS:
            self.assertIn("project/'client/build/%s'" % name, publish)

    def test_helper_must_link_only_glibc(self):
        ci = runtime_ci()
        ok = dict(needed=['libm.so.6', 'libc.so.6'], has_runtime_search_path=False)
        self.assertIs(ci.validate_helper(ok), ok)
        for bad in (dict(ok, needed=['libc.so.6', 'libSDL3.so.0']), dict(ok, has_runtime_search_path=True)):
            with self.assertRaises(ValueError):
                ci.validate_helper(bad)

@unittest.skipUnless(os.environ.get('GITHUB_ACTIONS') == 'true' and os.environ.get('SST_RESOURCE_RUNNER_PID'),
                     'Real ELF compiler fixture runs inside the guarded Linux CI job')
class RealElfContracts(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory()
        cls.root = Path(cls.temporary.name)
        with (cls.root / 'link.log').open('w') as log:
            cls.lib = build_interfaces(dict(libraries=[fixture()]), cls.root / 'link-only', log)
            source = cls.root / 'consumer.c'
            source.write_text('extern void SDL_LinkContract(void);\nextern unsigned char SDL_LinkData[16];\n'
                              'int main(void) { SDL_LinkContract(); return SDL_LinkData[0]; }\n')
            cls.binary = cls.root / 'consumer'
            subprocess.run(['clang', '-fuse-ld=lld', str(source), '-L' + str(cls.lib), '-lSDL3', '-o', str(cls.binary)],
                           stdout=log, stderr=subprocess.STDOUT, check=True, timeout=30)
        cls.elf = inspect_elf(cls.binary)
        cls.symbols = subprocess.check_output(['readelf', '--dyn-syms', '--wide', str(cls.lib / 'libSDL3.so.0')], text=True)

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def test_consumer_requests_real_soname(self):
        self.assertIn('libSDL3.so.0', self.elf['needed'])
        self.assertFalse(self.elf['has_runtime_search_path'])
        self.assertTrue(all('/' not in name for name in self.elf['needed']))

    def test_consumer_preserves_symbol_version(self):
        self.assertIn('SDL_LinkContract@SDL3_0.0.0', self.elf['imports'])

    def test_weak_binding_and_object_size_survive_link(self):
        weak = next(line.split() for line in self.symbols.splitlines() if 'SDL_LinkWeak@@' in line)
        data = next(line.split() for line in self.symbols.splitlines() if 'SDL_LinkData@@' in line)
        self.assertEqual(weak[4], 'WEAK')
        self.assertEqual((data[2], data[3]), ('16', 'OBJECT'))

    def test_interface_is_explicitly_nonexecuting(self):
        text = subprocess.check_output(['readelf', '-x', '.text', str(self.lib / 'libSDL3.so.0')], text=True)
        self.assertIn('cc', text.lower())
        self.assertIn('trap bodies', (self.lib / 'libSDL3.so.0.S').read_text())

IMPLEMENTATION = """
const char sdl_backends[] = "%s";
int SDL_LinkContract(void) { return 7; }
unsigned char SDL_LinkData[%d] = {7};
__attribute__((weak)) void SDL_LinkWeak(void) {}
"""

@unittest.skipUnless(os.environ.get('GITHUB_ACTIONS') == 'true' and os.environ.get('SST_RESOURCE_RUNNER_PID'),
                     'Real ELF compiler fixture runs inside the guarded Linux CI job')
class BundledLibraryContracts(unittest.TestCase):
    """A real library for lib/ must provide the frozen interface; the packaged runtime loads it from $ORIGIN/lib."""
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.log = (self.root / 'build.log').open('w')
        self.addCleanup(self.log.close)

    def real_library(self, folder, backends=b'\\0'.join(SDL_BACKENDS).decode(), data_size=16, extra=(), drop=None):
        """libSDL3.so.0 with real bodies, versioned like the fixture interface."""
        folder = self.root / folder
        folder.mkdir()
        source = IMPLEMENTATION % (backends, data_size)
        if drop:
            source = source.replace(drop, 'static_' + drop)
        (folder / 'impl.c').write_text(source)
        (folder / 'impl.map').write_text('SDL3_0.0.0 { global: SDL_LinkContract; SDL_LinkData; SDL_LinkWeak; local: *; };\n')
        subprocess.run(['clang', '-shared', '-fPIC', '-fuse-ld=lld', '-Wl,-soname,libSDL3.so.0',
                        '-Wl,--undefined-version', '-Wl,--version-script=' + str(folder / 'impl.map'), str(folder / 'impl.c'), *extra,
                        '-o', str(folder / 'libSDL3.so.0')], stdout=self.log, stderr=subprocess.STDOUT, check=True, timeout=60)
        return folder

    def test_complete_library_is_bundled_with_its_own_search_path(self):
        built = self.real_library('built')
        digests = bundle_libraries(built, self.root / 'lib', dict(libraries=[fixture()]))
        self.assertEqual(list(digests), ['libSDL3.so.0'])
        self.assertEqual(inspect_elf(self.root / 'lib/libSDL3.so.0')['search_path'], ['$ORIGIN'])
        self.assertFalse((self.root / 'lib/libSDL3.so.0').is_symlink())

    def test_incomplete_or_different_library_is_refused(self):
        cases = {'missing': (dict(drop='SDL_LinkContract'), 'frozen symbol SDL_LinkContract'),
                 'size': (dict(data_size=8), 'frozen symbol SDL_LinkData'),
                 'backends': (dict(backends='libX11.so.6'), 'backends')}
        for name, (change, reason) in cases.items():
            with self.subTest(name):
                built = self.real_library(name, **change)
                with self.assertRaisesRegex(ValueError, reason):
                    validate_bundled_library(built / 'libSDL3.so.0', fixture())

    def test_library_needing_an_unbundled_library_is_refused(self):
        extra = self.root / 'extra'
        extra.mkdir()
        (extra / 'x.c').write_text('int extra_value(void) { return 1; }\n')
        subprocess.run(['clang', '-shared', '-fPIC', '-fuse-ld=lld', '-Wl,-soname,libextra.so.1', str(extra / 'x.c'),
                        '-o', str(extra / 'libextra.so.1')], stdout=self.log, stderr=subprocess.STDOUT, check=True, timeout=60)
        built = self.real_library('needs', extra=['-Wl,--no-as-needed', str(extra / 'libextra.so.1')])
        with self.assertRaisesRegex(ValueError, 'libextra'):
            validate_bundled_library(built / 'libSDL3.so.0', fixture())

    def test_packaged_consumer_loads_lib_beside_it_without_environment(self):
        interfaces = build_interfaces(dict(libraries=[fixture()]), self.root / 'link-only', self.log)
        (self.root / 'consumer.c').write_text('extern int SDL_LinkContract(void);\nextern unsigned char SDL_LinkData[16];\n'
                                              'int main(void) { return SDL_LinkContract() * 10 + SDL_LinkData[0]; }\n')
        package = self.root / 'package'
        package.mkdir()
        subprocess.run(['clang', '-fuse-ld=lld', str(self.root / 'consumer.c'), '-L' + str(interfaces), '-lSDL3',
                        '-o', str(package / 'consumer')], stdout=self.log, stderr=subprocess.STDOUT, check=True, timeout=60)
        self.assertEqual(inspect_elf(package / 'consumer')['search_path'], [])
        subprocess.run(['patchelf', '--set-rpath', RUNTIME_RUNPATH, str(package / 'consumer')], check=True, timeout=60)
        bundle_libraries(self.real_library('built'), package / 'lib', dict(libraries=[fixture()]))
        moved = self.root / 'elsewhere'
        package.rename(moved)  # ($ORIGIN: wherever the folder is installed)
        env = {k: v for k, v in os.environ.items() if k != 'LD_LIBRARY_PATH'}
        done = subprocess.run([str(moved / 'consumer')], env=env, cwd=self.root, timeout=30)
        self.assertEqual(done.returncode, 77)

if __name__ == '__main__':
    unittest.main()
