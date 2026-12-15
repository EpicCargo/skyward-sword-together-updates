import importlib.util
import os
from pathlib import Path
import tempfile
import unittest
import zipfile
from unittest import mock


spec = importlib.util.spec_from_file_location("sst_windows_build", Path(__file__).resolve().parents[1] / "build-windows.py")
builder = importlib.util.module_from_spec(spec)
spec.loader.exec_module(builder)


class PackagePreservationTests(unittest.TestCase):
    def test_isolated_artifacts_and_matching_headers_enter_fresh_package(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            def put(name, data=b'public fixture'):
                path=root/name;path.parent.mkdir(parents=True,exist_ok=True);path.write_bytes(data);return path
            native=root/'native';toolchain=root/'cross';support=root/'support'
            support.mkdir();put('support/SDL3.dll')
            for name in ('clang.exe','clang-23.exe','ld.lld.exe','libLLVM-23.dll','libclang-cpp.dll',
                         'libc++.dll','libunwind.dll','libwinpthread-1.dll'):
                put('native/bin/'+name)
            for name in ('include/stdio.h','x86_64-w64-mingw32/lib/crt2.o','lib/clang/23/include/stddef.h',
                         'lib/clang/23/lib/windows/libclang_rt.builtins-x86_64.a','LICENSE.TXT'):
                put('native/'+name)
            for name in ('libc++.dll','libunwind.dll','libwinpthread-1.dll'):
                put('cross/x86_64-w64-mingw32/bin/'+name)
            put('cross/LICENSE.TXT')
            for name in ('COPYING','COPYING.MinGW-w64-runtime.txt','COPYING.MinGW-w64.txt','COPYING.winpthreads.txt'):
                put('cross/x86_64-w64-mingw32/share/mingw32/'+name)
            put('.deps/windows-licenses/public.txt')
            for name in ('cpu.h','simd.h','simd_fp.h','gamelib.h','hle/hle_symbols.txt'):
                put('selected-engine/runtime/'+name,b'matching ABI header')
                put('engine/runtime/'+name,b'old ABI header')
            put('selected-engine/tools/gamelib_entry.c',b'matching ABI entry')
            for name in ('sst_online_init.py','sst_online.py','sst_online_transport.py'):
                put('launcher/'+name)
            for name in ('windows-package-readme.txt','windows-testing.md','beedle-purchases.md','windows-third-party.txt'):
                put('docs/'+name)
            for name in ('skyrecomp.exe','skyrecomp.dll.a'):
                put('accepted-runtime/'+name,b'accepted runtime')
                put('engine/build/windows/'+name,b'old runtime')
            for name in ('sst-session-host.exe','sst-network-check.exe'):
                put('accepted-helpers/'+name,b'accepted helper')
                put('build/windows-network/'+name,b'old helper')
            source=root/'accepted-source.zip'
            with zipfile.ZipFile(source,'w') as z:z.writestr('candidate/source.c','accepted source')
            target=root/'candidate.zip'
            with mock.patch.object(builder,'ROOT',root),mock.patch.object(builder,'SUPPORT',support), \
                    mock.patch.object(builder,'NATIVE_TC',native):
                builder.package(toolchain,target,runtime_dir=root/'accepted-runtime',network_dir=root/'accepted-helpers',
                                game_source_root=root/'selected-engine',source_archive=source)
            with zipfile.ZipFile(target) as z:
                prefix='Skyward Sword Together/'
                self.assertEqual(z.read(prefix+'skyrecomp.exe'),b'accepted runtime')
                self.assertEqual(z.read(prefix+'sst-session-host.exe'),b'accepted helper')
                self.assertEqual(z.read(prefix+'gamelib-src/cpu.h'),b'matching ABI header')
                self.assertEqual(z.read(prefix+'co-op-source.zip'),source.read_bytes())
                self.assertFalse(any(name.endswith(('skygame.dll','romfs.bin','save.sav')) for name in z.namelist()))
                # Reproducible: no build-machine file times or umask-dependent modes.
                for info in z.infolist():
                    self.assertEqual(info.date_time,(1980,1,1,0,0,0),info.filename)
                    self.assertIn(info.external_attr>>16,(0o100644,0o100755),info.filename)
                self.assertEqual(z.getinfo(prefix+'skyrecomp.exe').external_attr>>16,0o100755)
                self.assertEqual(z.getinfo(prefix+'READ-ME-FIRST.txt').external_attr>>16,0o100644)
            first=target.read_bytes();target.unlink()
            for path in root.rglob('*'):
                if path.is_file():os.utime(path,(1e9,1e9));path.chmod(0o600)
            with mock.patch.object(builder,'ROOT',root),mock.patch.object(builder,'SUPPORT',support), \
                    mock.patch.object(builder,'NATIVE_TC',native):
                builder.package(toolchain,target,runtime_dir=root/'accepted-runtime',network_dir=root/'accepted-helpers',
                                game_source_root=root/'selected-engine',source_archive=source)
            self.assertEqual(target.read_bytes(),first)

    def test_existing_delivery_stops_before_fetch_or_build(self):
        with tempfile.TemporaryDirectory() as folder:
            target = Path(folder) / "release.zip"
            target.write_bytes(b"saved delivery")
            with mock.patch("sys.argv", ["build-windows.py", "--output", str(target)]), \
                    mock.patch.object(builder.subprocess, "run") as run:
                with self.assertRaises(SystemExit) as error:
                    builder.main()
            self.assertEqual(error.exception.code, 2)
            run.assert_not_called()
            self.assertEqual(target.read_bytes(), b"saved delivery")

    def test_publish_does_not_replace_a_racing_delivery(self):
        with tempfile.TemporaryDirectory() as folder:
            target = Path(folder) / "candidate.zip"
            temporary = Path(folder) / "candidate.tmp"
            self.assertEqual(builder.package_target(target), target)
            temporary.write_bytes(b"new candidate")
            target.write_bytes(b"concurrent completed delivery")
            with self.assertRaises(FileExistsError):
                builder.publish_archive(temporary, target)
            self.assertEqual(target.read_bytes(), b"concurrent completed delivery")
            self.assertEqual(temporary.read_bytes(), b"new candidate")

    def test_complete_archive_is_published_to_new_name(self):
        with tempfile.TemporaryDirectory() as folder:
            target = Path(folder) / "candidate.zip"
            temporary = Path(folder) / "candidate.tmp"
            temporary.write_bytes(b"complete archive")
            builder.publish_archive(temporary, builder.package_target(target))
            self.assertEqual(target.read_bytes(), b"complete archive")
            self.assertFalse(temporary.exists())

    def test_existing_symlink_and_invalid_extension_are_rejected(self):
        with tempfile.TemporaryDirectory() as folder:
            target = Path(folder) / "candidate.zip"
            target.symlink_to(Path(folder) / "absent.zip")
            with self.assertRaises(FileExistsError):
                builder.package_target(target)
            with self.assertRaises(ValueError):
                builder.package_target(Path(folder) / "candidate.txt")


class CoopSourceZipTests(unittest.TestCase):
    """co-op-source.zip carries no build-machine file times or umask modes (legacy recipe; the snapshot recipe is covered in test_engine_patchset.py)."""

    def build(self, root, name):
        target = root / name
        with mock.patch.object(builder, "ROOT", root), mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop("SOURCE_DATE_EPOCH", None)
            builder.write_coop_source(target)
        return target

    def check(self, root, names):
        first = self.build(root, "first.zip")
        with zipfile.ZipFile(first) as z:
            self.assertEqual(sorted(z.namelist()), sorted(names))
            for info in z.infolist():
                self.assertEqual(info.date_time, (1980, 1, 1, 0, 0, 0), info.filename)
                self.assertEqual(info.external_attr >> 16, 0o100644, info.filename)
                self.assertEqual(info.create_system, 3, info.filename)
        for path in root.rglob("*"):
            if path.is_file() and path.suffix != ".zip":
                os.utime(path, (1e9, 1e9))
                path.chmod(0o700)
        self.assertEqual(self.build(root, "second.zip").read_bytes(), first.read_bytes())

    def test_legacy_recipe_is_reproducible(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            for name in ("client/src/sst_a.c", "scripts/tool.py", "README.md",
                         "engine-patches/0001-x.patch", "engine-patches/base.txt"):
                (root / name).parent.mkdir(parents=True, exist_ok=True)
                (root / name).write_bytes(b"public fixture " + name.encode())
            self.check(root, ["client/src/sst_a.c", "scripts/tool.py", "README.md",
                              "engine-patches/0001-x.patch", "engine-patches/base.txt"])


class ShippedSourceGuardTests(unittest.TestCase):
    def test_this_trees_coop_source_archive_passes_the_package_guard(self):
        # The release package embeds co-op-source.zip; a fixture the guard misreads blocks every release.
        # Current bytes of every inventory file, so an edit is checked before the next freeze.
        import json
        names = json.loads((builder.ROOT / "SOURCE-SHA256.json").read_text())
        with tempfile.TemporaryDirectory() as folder:
            target = Path(folder) / "co-op-source.zip"
            with zipfile.ZipFile(target, "w", zipfile.ZIP_DEFLATED) as archive:
                for name in ["SOURCE-SHA256.json", *sorted(names)]:
                    builder.zip_add(archive, name, (builder.ROOT / name).read_bytes())
            builder.package_guard.enforce(target, label="co-op source")


class ZipDateTests(unittest.TestCase):
    def date(self, epoch):
        with mock.patch.dict(os.environ, {"SOURCE_DATE_EPOCH": epoch}):
            return builder.zip_date()

    def test_source_date_epoch_is_clamped_to_the_zip_range(self):
        self.assertEqual(self.date("0"), (1980, 1, 1, 0, 0, 0))
        self.assertEqual(self.date("1700000000"), (2023, 11, 14, 22, 13, 20))
        for late in ("4354819200", "99999999999", "9" * 30):   # 2108-01-01, year 5138, absurd
            with self.subTest(epoch=late):
                self.assertEqual(self.date(late), (2107, 12, 31, 23, 59, 58))
                with tempfile.TemporaryDirectory() as folder, mock.patch.dict(os.environ, {"SOURCE_DATE_EPOCH": late}):
                    with zipfile.ZipFile(Path(folder) / "a.zip", "w") as archive:
                        builder.zip_add(archive, "x.txt", b"x")


if __name__ == "__main__":
    unittest.main()
