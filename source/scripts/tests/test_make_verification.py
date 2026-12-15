"""make-verification.py and build-windows.py --runtime-dir with fake, game-free inputs."""
import argparse
import contextlib
import hashlib
import importlib.util
import io
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock
import zipfile

SCRIPTS = Path(__file__).resolve().parents[1]


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


verification = load("sst_make_verification", SCRIPTS / "make-verification.py")
builder = load("sst_build_windows_ci", SCRIPTS / "build-windows.py")
release = load("sst_release_for_tests", SCRIPTS.parent / "launcher/release.py")
PREFIX = "Skyward Sword Together/"


def sha(data):
    return hashlib.sha256(data).hexdigest()


def put(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    return path


ENGINE_FILES = ("runtime/cpu.h", "runtime/simd.h", "runtime/simd_fp.h", "runtime/gamelib.h",
                "tools/gamelib_entry.c", "runtime/hle/hle_symbols.txt")


def git(folder, *args):
    return subprocess.run(["git", "-C", str(folder), *args], check=True, capture_output=True, text=True).stdout.strip()


def make_engine(folder):
    """A tiny engine checkout holding the ABI files the Windows package copies; returns its tree."""
    for name in ENGINE_FILES:
        put(folder / name, b"fake " + name.encode() + b"\n")
    git(folder.parent, "init", "-q", str(folder))
    git(folder, "add", ".")
    git(folder, "-c", "user.name=t", "-c", "user.email=t@localhost", "-c", "commit.gpgsign=false", "commit", "-q", "-m", "engine")
    return git(folder, "rev-parse", "HEAD^{tree}")


def make_artifact(folder, inventory_sha, helpers=True, launcher=True, engine_tree="e" * 40):
    """A CI windows-runtime artifact in the format scripts/build-windows-runtime-ci.py writes."""
    files = {"skyrecomp.exe": b"MZ fake runtime", "skyrecomp.dll.a": b"fake import library",
             "README-ci.txt": b"fake readme\n", "licenses/LLVM-LICENSE.txt": b"fake license\n"}
    if helpers:
        files.update({"sst-session-host.exe": b"MZ fake host", "sst-network-check.exe": b"MZ fake check"})
    if launcher:
        files["SST-Update-and-Play.exe"] = b"MZ fake launcher"
    for name, data in files.items():
        put(folder / name, data)
    shipped = [n for n in ("skyrecomp.exe", "skyrecomp.dll.a", "sst-session-host.exe", "sst-network-check.exe",
                                 "SST-Update-and-Play.exe") if n in files]
    receipt = dict(passed=True, source_commit="0" * 40, source_inventory_sha256=inventory_sha, engine_tree=engine_tree,
                   artifacts={n: dict(sha256=sha(files[n]), bytes=len(files[n])) for n in shipped},
                   game_library_built=False, game_files_used=False, game_launched=False)
    put(folder / "BUILD-RECEIPT.json", (json.dumps(receipt, indent=2) + "\n").encode())
    write_inventory(folder)
    return folder


def write_inventory(folder):
    inventory = {p.relative_to(folder).as_posix(): sha(p.read_bytes()) for p in sorted(folder.rglob("*"))
                 if p.is_file() and p.name != "ARTIFACT-SHA256.json"}
    (folder / "ARTIFACT-SHA256.json").write_text(json.dumps(inventory, indent=2) + "\n")


class Fixture(unittest.TestCase):
    def setUp(self):
        self._folder = tempfile.TemporaryDirectory()
        self.base = Path(self._folder.name)
        self.root = self.base / "tree"
        sources = {"client/src/sst_net.h": b"#define SST_PROTO 47\n",
                   "launcher/sst_launcher.py": b"# fake launcher\n",
                   "launcher/sst_online_init.py": b"# fake init\n",
                   "launcher/sst_online.py": b"# fake online\n",
                   "launcher/sst_online_transport.py": b"# fake transport\n"}
        for name, data in sources.items():
            put(self.root / name, data)
        manifest = json.dumps({n: sha(d) for n, d in sorted(sources.items())}, indent=2).encode() + b"\n"
        put(self.root / "SOURCE-SHA256.json", manifest)
        self.inventory_sha = sha(manifest)
        put(self.root / "engine/build/skyrecomp", b"fake linux runtime")
        put(self.root / "client/build/sst-session-host", b"fake linux host")
        self.engine_tree = make_engine(self.root / "engine")
        self.artifact = make_artifact(self.base / "windows-runtime-0000", self.inventory_sha, engine_tree=self.engine_tree)

    def tearDown(self):
        self._folder.cleanup()


class ArtifactTests(Fixture):
    def verify(self):
        return builder.verify_ci_artifact(self.artifact, self.root / "SOURCE-SHA256.json")

    def test_good_artifact_returns_exact_bytes(self):
        result = self.verify()
        self.assertEqual(result["files"]["skyrecomp.exe"], b"MZ fake runtime")
        self.assertTrue(result["helpers"])

    def test_source_inventory_mismatch_is_refused(self):
        receipt = json.loads((self.artifact / "BUILD-RECEIPT.json").read_text())
        receipt["source_inventory_sha256"] = "1" * 64
        (self.artifact / "BUILD-RECEIPT.json").write_text(json.dumps(receipt))
        write_inventory(self.artifact)
        with self.assertRaisesRegex(builder.ArtifactError, "different source inventory"):
            self.verify()

    def test_tampered_extra_missing_and_linked_files_are_refused(self):
        put(self.artifact / "skyrecomp.exe", b"MZ swapped")
        with self.assertRaisesRegex(builder.ArtifactError, "checksum mismatch: skyrecomp.exe"):
            self.verify()
        write_inventory(self.artifact)
        with self.assertRaisesRegex(builder.ArtifactError, "disagrees"):
            self.verify()
        self.artifact = make_artifact(self.base / "b", self.inventory_sha)
        put(self.artifact / "skygame.dll", b"not listed")
        with self.assertRaisesRegex(builder.ArtifactError, "unlisted files: skygame.dll"):
            self.verify()
        self.artifact = make_artifact(self.base / "c", self.inventory_sha)
        (self.artifact / "README-ci.txt").unlink()
        with self.assertRaisesRegex(builder.ArtifactError, "missing listed files: README-ci.txt"):
            self.verify()
        self.artifact = make_artifact(self.base / "d", self.inventory_sha)
        (self.artifact / "link").symlink_to(self.artifact / "README-ci.txt")
        with self.assertRaisesRegex(builder.ArtifactError, "Link in CI artifact"):
            self.verify()

    def test_failed_or_game_touching_receipt_is_refused(self):
        for key, value, message in (("passed", False, "passing build"), ("game_files_used", True, "game_files_used")):
            folder = make_artifact(self.base / key, self.inventory_sha)
            receipt = json.loads((folder / "BUILD-RECEIPT.json").read_text())
            receipt[key] = value
            (folder / "BUILD-RECEIPT.json").write_text(json.dumps(receipt))
            write_inventory(folder)
            self.artifact = folder
            with self.assertRaisesRegex(builder.ArtifactError, message):
                self.verify()

    def test_package_from_ci_uses_verified_bytes_and_needs_helpers(self):
        calls = []
        def fake_package(toolchain, output, runtime_dir, network_dir):
            calls.append(((Path(runtime_dir) / "skyrecomp.exe").read_bytes(),
                          (Path(network_dir) / "sst-session-host.exe").read_bytes()))
        with mock.patch.object(builder, "ROOT", self.root), mock.patch.object(builder, "package", fake_package):
            builder.package_from_ci(Path("tc"), self.base / "out.zip", self.artifact)
            self.assertEqual(calls, [(b"MZ fake runtime", b"MZ fake host")])
            with self.assertRaisesRegex(builder.ArtifactError, "drop --network-dir"):
                builder.package_from_ci(Path("tc"), self.base / "out.zip", self.artifact, self.base)
            old = make_artifact(self.base / "old-ci", self.inventory_sha, helpers=False, engine_tree=self.engine_tree)
            with self.assertRaisesRegex(builder.ArtifactError, "pass --network-dir"):
                builder.package_from_ci(Path("tc"), self.base / "out.zip", old)
            helpers = self.base / "helpers"
            put(helpers / "sst-session-host.exe", b"MZ separate host")
            builder.package_from_ci(Path("tc"), self.base / "out.zip", old, helpers)
            self.assertEqual(calls[-1], (b"MZ fake runtime", b"MZ separate host"))

    def test_package_from_ci_refuses_engine_files_other_than_the_artifacts_tree(self):
        """gamelib-src is copied from engine/; it must be the tree the CI exe was built from."""
        calls = []
        def fake_package(*args, **kwargs):
            calls.append(args)
        with mock.patch.object(builder, "ROOT", self.root), mock.patch.object(builder, "package", fake_package):
            other = make_artifact(self.base / "other-engine", self.inventory_sha, engine_tree="1" * 40)
            with self.assertRaisesRegex(builder.ArtifactError, "restore-engine.py"):
                builder.package_from_ci(Path("tc"), self.base / "out.zip", other)
            put(self.root / "engine/runtime/gamelib.h", b"locally edited ABI header\n")
            with self.assertRaisesRegex(builder.ArtifactError, "runtime/gamelib.h"):
                builder.package_from_ci(Path("tc"), self.base / "out.zip", self.artifact)
            git(self.root / "engine", "checkout", "-q", "--", "runtime/gamelib.h")
            missing = make_artifact(self.base / "no-engine-tree", self.inventory_sha, engine_tree=None)
            with self.assertRaisesRegex(builder.ArtifactError, "engine_tree"):
                builder.package_from_ci(Path("tc"), self.base / "out.zip", missing)
            shutil.rmtree(self.root / "engine")
            with self.assertRaisesRegex(builder.ArtifactError, "restore-engine.py"):
                builder.package_from_ci(Path("tc"), self.base / "out.zip", self.artifact)
        self.assertEqual(calls, [])

    def test_launcher_exe_is_verified_but_kept_out_of_the_game_package(self):
        result = self.verify()
        self.assertEqual(result["launcher"], b"MZ fake launcher")
        self.assertNotIn("SST-Update-and-Play.exe", result["files"])
        staged = builder.stage_ci_artifact(result, self.base / "staged-runtime")
        self.assertFalse((staged / "SST-Update-and-Play.exe").exists())
        old = make_artifact(self.base / "old-launcher", self.inventory_sha, launcher=False)
        self.assertIsNone(builder.verify_ci_artifact(old, self.root / "SOURCE-SHA256.json")["launcher"])
        receipt = json.loads((self.artifact / "BUILD-RECEIPT.json").read_text())
        receipt["artifacts"]["SST-Update-and-Play.exe"]["sha256"] = "1" * 64
        (self.artifact / "BUILD-RECEIPT.json").write_text(json.dumps(receipt))
        write_inventory(self.artifact)
        with self.assertRaisesRegex(builder.ArtifactError, "disagrees.*SST-Update-and-Play.exe"):
            self.verify()

    def test_runtime_dir_requires_package_only(self):
        with mock.patch("sys.argv", ["build-windows.py", "--runtime-dir", str(self.artifact),
                                     "--output", str(self.base / "x.zip")]), \
                contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            builder.main()


class VerificationTests(Fixture):
    def setUp(self):
        super().setUp()
        self.package = self.base / "SST-Windows.zip"
        with zipfile.ZipFile(self.package, "w") as archive:
            for name in ("skyrecomp.exe", "skyrecomp.dll.a", "sst-session-host.exe", "sst-network-check.exe"):
                archive.writestr(PREFIX + name, (self.artifact / name).read_bytes())
            for member, source in release.ONLINE_COMPANIONS.items():
                archive.writestr(PREFIX + member, (self.root / source).read_bytes())
        self.exe = put(self.base / "staged/skyrecomp.exe", b"MZ fake runtime")
        self.summary = self.base / "summary.json"
        self.write_summary()

    def write_summary(self, statuses=None, exe=None):
        statuses = statuses or {name: "pass" for name in verification.DEFAULT_REQUIRED}
        items = [dict(n=i + 1, name=name, status=status) for i, (name, status) in enumerate(statuses.items())]
        self.summary.write_text(json.dumps(dict(run="20261213T000000", exe=str(exe or self.exe), items=items)))

    def args(self, **overrides):
        values = dict(artifact=self.artifact, live_summary=self.summary, package=self.package,
                      out=self.base / "verification", require="", tested_exe=None)
        values.update(overrides)
        return argparse.Namespace(**values)

    def make(self, **overrides):
        return verification.make(self.args(**overrides), root=self.root)

    def test_writes_folder_release_py_accepts(self):
        self.make()
        out = self.base / "verification"
        done = json.loads((out / "finalized.json").read_text())
        package = json.loads((out / "package.json").read_text())
        bins = json.loads((out / "tested-binaries.json").read_text())
        self.assertEqual((done["complete"], done["protocol"]), (True, 47))
        self.assertTrue(package["privacy_checked"])
        self.assertEqual(package["sha256"], sha(self.package.read_bytes()))
        self.assertEqual(bins["engine/build/skyrecomp"], sha(b"fake linux runtime"))
        # The same checks launcher/release.py runs before building a bundle.
        self.assertTrue(release.verify_online_inputs(Path(package["path"]), bins, self.root))

    def test_verification_records_the_ci_launcher_exe(self):
        self.make()
        out = self.base / "verification"
        bins = json.loads((out / "tested-binaries.json").read_text())
        done = json.loads((out / "finalized.json").read_text())
        self.assertEqual(bins["windows/SST-Update-and-Play.exe"], sha(b"MZ fake launcher"))
        self.assertEqual(done["launcher_exe"], "ci-artifact")
        self.artifact = make_artifact(self.base / "old-launcher", self.inventory_sha, launcher=False)
        self.make(out=self.base / "verification-old")
        bins = json.loads((self.base / "verification-old/tested-binaries.json").read_text())
        self.assertNotIn("windows/SST-Update-and-Play.exe", bins)
        self.assertEqual(json.loads((self.base / "verification-old/finalized.json").read_text())["launcher_exe"], "none")

    def test_release_takes_the_launcher_exe_from_the_ci_artifact(self):
        bins = {"windows/SST-Update-and-Play.exe": sha(b"MZ fake launcher")}
        staged = self.root / "build/SST-Update-and-Play.exe"
        # A missing copy is left to build_bundle.py, which names every missing input at once.
        self.assertEqual(release.verify_launcher_exe(bins, self.root, publish=True), staged)
        put(staged, b"MZ hand-built launcher")
        with self.assertRaisesRegex(release.UpdateError, "differs from the CI artifact"):
            release.verify_launcher_exe(bins, self.root, publish=True)
        put(staged, b"MZ fake launcher")
        self.assertEqual(release.verify_launcher_exe(bins, self.root, publish=True), staged)
        # Older verification folders (artifact without the exe): a dry run only, never --publish.
        self.assertEqual(release.verify_launcher_exe({}, self.root, publish=False), staged)
        with self.assertRaisesRegex(release.UpdateError, "no CI-built launcher exe"):
            release.verify_launcher_exe({}, self.root, publish=True)

    def test_existing_output_is_never_overwritten(self):
        (self.base / "verification").mkdir()
        with self.assertRaisesRegex(verification.VerificationError, "Refusing to overwrite"):
            self.make()

    def test_source_inventory_mismatch_writes_nothing(self):
        put(self.root / "SOURCE-SHA256.json", b'{"client/src/sst_net.h": "' + b"0" * 64 + b'"}\n')
        with self.assertRaisesRegex(verification.VerificationError, "different source inventory"):
            self.make()
        self.assertFalse((self.base / "verification").exists())

    def test_tree_drift_from_source_manifest_is_refused(self):
        put(self.root / "launcher/sst_online.py", b"# edited after CI\n")
        with self.assertRaisesRegex(verification.VerificationError, "differs from SOURCE-SHA256.json"):
            self.make()

    def test_required_live_items_must_pass(self):
        statuses = {name: "pass" for name in verification.DEFAULT_REQUIRED}
        statuses["carry"] = "finding"
        del statuses["udp-blocked"]
        self.write_summary(statuses)
        with self.assertRaisesRegex(verification.VerificationError, "carry=finding, udp-blocked=not run"):
            self.make()
        self.make(require="notices,death_carry")
        self.assertTrue((self.base / "verification/finalized.json").is_file())

    def test_live_test_of_a_different_exe_is_refused(self):
        other = put(self.base / "other.exe", b"MZ other runtime")
        self.write_summary(exe=other)
        with self.assertRaisesRegex(verification.VerificationError, "not the CI artifact"):
            self.make()
        self.write_summary(exe=self.base / "absent.exe")
        with self.assertRaisesRegex(verification.VerificationError, "--tested-exe"):
            self.make()
        self.make(tested_exe=self.exe)

    def test_package_must_carry_artifact_binaries_and_pass_guard(self):
        with zipfile.ZipFile(self.package, "a") as archive:
            archive.writestr(PREFIX + "romfs/game.arc", b"game data")
        with self.assertRaisesRegex(verification.VerificationError, "guard"):
            self.make()
        with zipfile.ZipFile(self.package, "w") as archive:
            archive.writestr(PREFIX + "skyrecomp.exe", b"MZ fake runtime")
        with self.assertRaisesRegex(verification.VerificationError, "Package lacks skyrecomp.dll.a"):
            self.make()
        with zipfile.ZipFile(self.package, "w") as archive:
            for name in ("skyrecomp.dll.a", "sst-session-host.exe", "sst-network-check.exe"):
                archive.writestr(PREFIX + name, (self.artifact / name).read_bytes())
            archive.writestr(PREFIX + "skyrecomp.exe", b"MZ local build")
        with self.assertRaisesRegex(verification.VerificationError, "skyrecomp.exe differs"):
            self.make()

    def test_cli_reports_refusal(self):
        self.write_summary({"notices": "fail"})
        with contextlib.redirect_stderr(io.StringIO()) as err, mock.patch.object(verification, "ROOT", self.root):
            code = verification.main(["--artifact", str(self.artifact), "--live-summary", str(self.summary),
                                      "--package", str(self.package), "--out", str(self.base / "v")])
        self.assertEqual(code, 2)
        self.assertIn("notices=fail", err.getvalue())


if __name__ == "__main__":
    unittest.main()
