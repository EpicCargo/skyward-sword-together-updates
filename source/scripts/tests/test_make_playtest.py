import contextlib
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import tempfile
import unittest
import unittest.mock
import zipfile


spec = importlib.util.spec_from_file_location("sst_make_playtest", Path(__file__).resolve().parents[1] / "make-playtest.py")
playtest = importlib.util.module_from_spec(spec)
spec.loader.exec_module(playtest)

GAME = r"D:\Games\SSHD (my copy)\private-game"


def digest(data):
    return hashlib.sha256(data).hexdigest()


class MakePlaytestTests(unittest.TestCase):
    def setUp(self):
        self._folder = tempfile.TemporaryDirectory()
        self.root = Path(self._folder.name)
        self.ci = self.root / "ci"
        self.previous = self.root / "previous"
        self.output = self.root / "out" / "SST-test-playtest"
        self.new_exe = b"MZ new ci runtime"
        self.put("ci/skyrecomp.exe", self.new_exe)
        self.put("ci/skyrecomp.dll.a", b"new import lib")
        self.put("ci/BUILD-RECEIPT.json", json.dumps({"source_commit": "abc123", "passed": True}).encode())
        self.put("ci/ARTIFACT-SHA256.json", json.dumps({"skyrecomp.exe": digest(self.new_exe)}).encode())
        self.put("ci/licenses/LLVM-LICENSE.txt", b"llvm license")
        # Support files that must be carried over.
        for name in ("SDL3.dll", "libc++.dll", "Baloo2-SemiBold.ttf", "LICENSE", "licenses/x.txt",
                     "skygen/skygen.exe", "skygen/_internal/python312.dll", "gamelib-src/gamelib.h",
                     "online/sst_online.py", "compiler/bin/clang.exe",
                     "compiler/lib/clang/23/include/profile/InstrProfData.inc"):
            self.put("previous/" + name, b"support " + name.encode())
        # The previous version's runtime and import lib are replaced by the CI ones.
        self.put("previous/skyrecomp.exe", b"MZ old runtime")
        self.put("previous/skyrecomp.dll.a", b"old import lib")
        # Game and player data that must never be copied.
        for name in ("romfs/Object/NX/ObjectPack.arc.LZ", "ROMFS/x.txt", "exefs/main", "skygame.dll",
                     "SkyGame.DLL", "saves/save_0/data.txt", "save_1/game.txt", "profile/skyrecomp.ini",
                     "skyrecomp.ini", "dump.nsp", "private-game/readme.txt"):
            self.put("previous/" + name, b"GAME-BYTES " + name.encode())

    def tearDown(self):
        self._folder.cleanup()

    def put(self, name, data):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return path

    def run_tool(self, *extra, output=None, game=GAME):
        argv = ["--ci-artifact", str(self.ci), "--previous-runtime", str(self.previous),
                "--game-dir", game, "--output", str(output or self.output), "--label", "skel59 test", *extra]
        stdout, stderr = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            code = playtest.main(argv)
        return code, stdout.getvalue(), stderr.getvalue()

    def output_files(self, root=None):
        root = root or self.output
        return sorted(p.relative_to(root).as_posix() for p in root.rglob("*") if p.is_file())

    def test_builds_folder_with_ci_runtime_support_files_and_manifest(self):
        code, out, err = self.run_tool()
        self.assertEqual(code, 0, err)
        self.assertEqual(json.loads(out)["runtime_sha256"], digest(self.new_exe))
        runtime = self.output / "runtime"
        self.assertEqual((runtime / "skyrecomp.exe").read_bytes(), self.new_exe)
        self.assertEqual((runtime / "skyrecomp.dll.a").read_bytes(), b"new import lib")
        for name in ("SDL3.dll", "libc++.dll", "Baloo2-SemiBold.ttf", "licenses/x.txt", "skygen/skygen.exe",
                     "skygen/_internal/python312.dll", "gamelib-src/gamelib.h", "online/sst_online.py",
                     "compiler/bin/clang.exe", "compiler/lib/clang/23/include/profile/InstrProfData.inc"):
            self.assertEqual((runtime / name).read_bytes(), b"support " + name.encode(), name)
        self.assertEqual((self.output / "ci-receipt/BUILD-RECEIPT.json").read_bytes(),
                         (self.ci / "BUILD-RECEIPT.json").read_bytes())
        self.assertTrue((self.output / "ci-receipt/licenses/LLVM-LICENSE.txt").is_file())
        self.assertTrue((self.output / "profile/saves").is_dir())
        self.assertEqual(list((self.output / "profile").rglob("*.*")), [])

        manifest = json.loads((self.output / "PLAYTEST-MANIFEST.json").read_text())
        self.assertEqual(manifest["source_commit"], "abc123")
        self.assertEqual(manifest["game_dir"], GAME)
        self.assertEqual((manifest["ci_artifact"], manifest["previous_runtime"]), ("ci", "previous"))
        self.assertNotIn(str(self.root), (self.output / "PLAYTEST-MANIFEST.json").read_text())
        listed = set(manifest["files"])
        self.assertEqual(listed, set(self.output_files()) - {"PLAYTEST-MANIFEST.json"})
        for name, entry in manifest["files"].items():
            data = (self.output / name).read_bytes()
            self.assertEqual(entry["sha256"], digest(data), name)
            self.assertEqual(entry["bytes"], len(data), name)
        self.assertEqual(manifest["files"]["runtime/skyrecomp.exe"]["source"], "ci-artifact")
        self.assertEqual(manifest["files"]["runtime/SDL3.dll"]["source"], "previous-runtime")
        reasons = {item["path"]: item["reason"] for item in manifest["skipped"]}
        self.assertEqual(reasons["runtime/skyrecomp.exe"], "replaced by CI artifact")
        self.assertIn("runtime/skygame.dll", reasons)

    def test_never_includes_game_files_or_saves(self):
        code, _, err = self.run_tool()
        self.assertEqual(code, 0, err)
        files = self.output_files()
        for name in files:
            self.assertNotIn(b"GAME-BYTES", (self.output / name).read_bytes(), name)
            if name == "PLAYTEST-MANIFEST.json":
                continue  # lists skipped paths by name only
            lowered = name.lower()
            self.assertNotIn("romfs", lowered)
            self.assertNotIn("exefs", lowered)
            self.assertNotIn("skygame", lowered)
            self.assertNotIn("save_", lowered)
            self.assertNotIn("private-game", lowered)
            self.assertFalse(lowered.endswith((".nsp", ".ini")), name)

    def test_bat_sets_profile_environment_and_runs_runtime_with_game_dir(self):
        code, _, err = self.run_tool()
        self.assertEqual(code, 0, err)
        raw = (self.output / "Play SST.bat").read_bytes()
        self.assertNotIn(b"\n", raw.replace(b"\r\n", b""))
        bat = raw.decode("ascii")
        self.assertIn('set "LARECOMP_DATA_ROOT=%HERE%profile"', bat)
        self.assertIn('set "LARECOMP_SETTINGS=%HERE%profile\\skyrecomp.ini"', bat)
        self.assertIn('set "LARECOMP_SAVE_DIR=%HERE%profile\\saves"', bat)
        self.assertIn('set "GAME=' + GAME + '"', bat)
        self.assertIn('"%HERE%runtime\\skyrecomp.exe" --play "%GAME%"', bat)
        self.assertIn('set "HERE=%~dp0"', bat)
        # GAME contains ")": it must never be expanded inside a parenthesized block.
        self.assertNotIn("(", bat.replace(GAME, ""))
        self.assertIn('echo Game folder not found: "%GAME%"', bat)

    def test_readme_covers_whats_new_hosting_checks_separate_saves_and_same_build(self):
        notes = self.put("notes.txt", b"- Custom new thing\n")
        code, _, err = self.run_tool("--whats-new", str(notes))
        self.assertEqual(code, 0, err)
        readme = (self.output / "READ-ME.txt").read_text(encoding="utf-8")
        for text in ("What's new", "Custom new thing", "Host game", "Join game", "What to check",
                     "Saves are separate", "same build", digest(self.new_exe), "abc123"):
            self.assertIn(text, readme)

    def test_refuses_existing_output_and_existing_zip(self):
        self.output.mkdir(parents=True)
        (self.output / "keep.txt").write_text("mine")
        code, _, err = self.run_tool()
        self.assertEqual(code, 2)
        self.assertIn("Refusing to overwrite", err)
        self.assertEqual(self.output_files(), ["keep.txt"])

        other = self.root / "out" / "second"
        zip_path = other.with_name("second.zip")
        zip_path.write_bytes(b"old zip")
        code, _, err = self.run_tool("--zip", output=other)
        self.assertEqual(code, 2)
        self.assertIn("ZIP", err)
        self.assertFalse(other.exists())
        self.assertEqual(zip_path.read_bytes(), b"old zip")

    def test_zip_matches_folder(self):
        code, out, err = self.run_tool("--zip")
        self.assertEqual(code, 0, err)
        result = json.loads(out)
        zip_path = Path(result["zip"])
        self.assertEqual(result["zip_sha256"], digest(zip_path.read_bytes()))
        with zipfile.ZipFile(zip_path) as archive:
            names = {n for n in archive.namelist() if not n.endswith("/")}
            prefix = self.output.name + "/"
            self.assertEqual(names, {prefix + n for n in self.output_files()})
            self.assertIn(prefix + "profile/saves/", archive.namelist())
            for name in self.output_files():
                self.assertEqual(archive.read(prefix + name), (self.output / name).read_bytes())
        leftovers = [p.name for p in self.output.parent.iterdir() if "partial" in p.name]
        self.assertEqual(leftovers, [])

    def test_same_inputs_give_the_same_zip_bytes(self):
        results = []
        for run, stamp in enumerate((1_700_000_000, 1_800_000_000)):
            for path in list(self.ci.rglob("*")) + list(self.previous.rglob("*")):
                os.utime(path, (stamp, stamp))
            output = self.root / ("run%d" % run) / self.output.name
            env = {k: v for k, v in os.environ.items() if k != "SOURCE_DATE_EPOCH"}
            with unittest.mock.patch.dict(os.environ, env, clear=True):
                code, out, err = self.run_tool("--zip", output=output)
            self.assertEqual(code, 0, err)
            results.append(json.loads(out))
        self.assertEqual(results[0]["zip_sha256"], results[1]["zip_sha256"])
        manifest = json.loads((Path(results[0]["output"]) / playtest.MANIFEST_NAME).read_text())
        self.assertNotIn("created_utc", manifest)
        with zipfile.ZipFile(results[0]["zip"]) as archive:
            for info in archive.infolist():
                self.assertEqual(info.date_time, (1980, 1, 1, 0, 0, 0))

    def test_source_date_epoch_dates_the_manifest_and_zip(self):
        with unittest.mock.patch.dict(os.environ, {"SOURCE_DATE_EPOCH": "1767225600"}):
            code, out, err = self.run_tool("--zip")
        self.assertEqual(code, 0, err)
        manifest = json.loads((self.output / playtest.MANIFEST_NAME).read_text())
        self.assertEqual(manifest["created_utc"], "2026-01-01T00:00:00Z")
        with zipfile.ZipFile(json.loads(out)["zip"]) as archive:
            self.assertEqual({i.date_time for i in archive.infolist()}, {(2026, 1, 1, 0, 0, 0)})

    def test_rejects_ci_hash_mismatch_without_leaving_output(self):
        self.put("ci/ARTIFACT-SHA256.json", json.dumps({"skyrecomp.exe": "0" * 64}).encode())
        code, _, err = self.run_tool()
        self.assertEqual(code, 2)
        self.assertIn("ARTIFACT-SHA256", err)
        self.assertFalse(self.output.exists())

    def test_rejects_missing_ci_runtime(self):
        (self.ci / "skyrecomp.exe").unlink()
        code, _, err = self.run_tool()
        self.assertEqual(code, 2)
        self.assertIn("skyrecomp.exe", err)
        self.assertFalse(self.output.exists())

    def test_rejects_unsafe_game_dir(self):
        for bad in ("relative\\game", 'D:\\a"b', "D:\\100%", "D:\\x\r\nexit", "", " D:\\x", "D:\\bang!", "D:\\", "D:"):
            code, _, err = self.run_tool(game=bad)
            self.assertEqual(code, 2, bad)
            self.assertFalse(self.output.exists())

    @unittest.skipUnless(hasattr(os, "symlink"), "symlinks unavailable")
    def test_refuses_symlinks_and_cleans_up(self):
        try:
            os.symlink(self.root / "notes-target", self.previous / "link.dll")
        except OSError:
            self.skipTest("cannot create symlink")
        code, _, err = self.run_tool()
        self.assertEqual(code, 2)
        self.assertIn("link", err)
        self.assertFalse(self.output.exists())
        self.assertEqual([p.name for p in self.output.parent.iterdir()], [])

    def test_output_inside_input_is_rejected(self):
        code, _, err = self.run_tool(output=self.previous / "nested")
        self.assertEqual(code, 2)
        self.assertIn("overlap", err)
        self.assertFalse((self.previous / "nested").exists())


if __name__ == "__main__":
    unittest.main()
