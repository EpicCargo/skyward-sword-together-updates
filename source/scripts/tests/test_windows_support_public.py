"""Offline checks for assembling the pinned Windows support set from public per-file sources."""
import hashlib
import importlib.util
import io
import json
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import unittest
from unittest import mock
import zipfile
import zlib


SCRIPTS = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("sst_windows_support_public", SCRIPTS / "fetch-windows-support.py")
fetcher = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fetcher)

URL = fetcher.URL.replace("v1.0.6", "v2.0.2")
DIGEST = "sha256:" + "b" * 64


def entry(name, data, source):
    return dict(archive_name=name, method=8, crc=zlib.crc32(data), compressed=len(data), size=len(data),
                offset=0, name=name, end=len(data), sha256=hashlib.sha256(data).hexdigest(), source=source)


class PublicSourceTests(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.root = Path(self.folder.name).resolve()
        patches = self.root / "engine-patches"
        patches.mkdir()
        (patches / "windows-support.json").write_text(json.dumps(dict(
            cache=".deps/c", support=".deps/c/support", prefix=".deps/p", url=URL,
            archive_size=1881203900, asset_digest=DIGEST)))
        self.dll = b"public DLL fixture"
        self.helper = b"separately built helper fixture"
        stream = io.BytesIO()
        with zipfile.ZipFile(stream, "w", zipfile.ZIP_DEFLATED) as archive:
            archive.writestr("bin/SDL3.dll", self.dll)
            archive.writestr("bin/unrelated.dll", b"not selected")
        self.archive = stream.getvalue()
        self.archive_sha = hashlib.sha256(self.archive).hexdigest()
        self.entries = [
            entry("SDL3.dll", self.dll, dict(archive="public", member="bin/SDL3.dll")),
            entry("skygen/_internal/INSTALLER", b"pip\n", dict(text="pip\n")),
            entry("skygen/skygen.exe", self.helper, dict(missing="no public binary")),
        ]
        self.write_pins()
        self.cache = self.root / ".deps/c"
        self.support = self.cache / "support"
        notices = mock.patch.object(fetcher, "fetch_notices", lambda root: None)
        notices.start()
        self.addCleanup(notices.stop)
        self.addCleanup(self.folder.cleanup)

    def write_pins(self, **changes):
        pins = dict(url=URL, archive_size=1881203900, asset_digest=DIGEST,
                    archives=dict(public=dict(url="https://files.pythonhosted.org/a.whl", sha256=self.archive_sha,
                                              size=len(self.archive), format="zip")),
                    entries=self.entries)
        pins.update(changes)
        (self.root / "engine-patches" / fetcher.SOURCES).write_text(json.dumps(pins))

    def seed_archive(self, data=None):
        folder = self.cache / "public-sources"
        folder.mkdir(parents=True, exist_ok=True)
        (folder / (self.archive_sha + ".zip")).write_bytes(self.archive if data is None else data)

    def extra(self, data):
        folder = self.root / "extra"
        (folder / "skygen").mkdir(parents=True, exist_ok=True)
        (folder / "skygen/skygen.exe").write_bytes(data)
        return folder

    def test_unsourced_file_fails_but_keeps_verified_files_and_writes_no_manifest(self):
        self.seed_archive()
        with self.assertRaises(SystemExit) as raised:
            fetcher.main_public(self.root)
        self.assertIn("skygen/skygen.exe", str(raised.exception))
        self.assertEqual((self.support / "SDL3.dll").read_bytes(), self.dll)
        self.assertEqual((self.support / "skygen/_internal/INSTALLER").read_bytes(), b"pip\n")
        self.assertFalse((self.support / "bin/unrelated.dll").exists())
        self.assertFalse((self.cache / "support-manifest.json").exists())

    def test_extra_file_must_match_pin_then_manifest_is_reusable_by_default_flow(self):
        self.seed_archive()
        with self.assertRaises(SystemExit):
            fetcher.main_public(self.root, self.extra(b"x" * len(self.helper)))
        self.assertFalse((self.support / "skygen/skygen.exe").exists())
        fetcher.main_public(self.root, self.extra(self.helper))
        saved = json.loads((self.cache / "support-manifest.json").read_text())
        self.assertEqual(len(saved["entries"]), 3)
        self.assertTrue(all("source" not in item for item in saved["entries"]))
        with mock.patch.object(fetcher, "request", side_effect=AssertionError("no release request")):
            fetcher.main(self.root)

    def test_mismatched_download_is_rejected_and_not_published(self):
        self.seed_archive(b"tampered")
        response = mock.MagicMock()
        response.__enter__.return_value.read.side_effect = [b"z" * len(self.archive), b""]
        with mock.patch.object(fetcher.urllib.request, "urlopen", return_value=response):
            with self.assertRaisesRegex(RuntimeError, "pinned SHA256"):
                fetcher.main_public(self.root)
        self.assertFalse((self.support / "SDL3.dll").exists())
        self.assertEqual(list((self.cache / "public-sources").glob("*.part")), [])

    def test_existing_mismatched_support_file_is_preserved(self):
        self.seed_archive()
        self.support.mkdir(parents=True)
        (self.support / "SDL3.dll").write_bytes(b"local change")
        with self.assertRaises(FileExistsError):
            fetcher.main_public(self.root)
        self.assertEqual((self.support / "SDL3.dll").read_bytes(), b"local change")

    def test_pins_must_name_the_selected_release_and_allowlisted_hosts(self):
        config = fetcher.load_config(self.root)
        self.write_pins(asset_digest="sha256:" + "c" * 64)
        with self.assertRaisesRegex(ValueError, "different Windows release"):
            fetcher.load_sources(config)
        for url in ("http://files.pythonhosted.org/a.whl", "https://example.com/a.whl",
                    "https://files.pythonhosted.org/a.whl?x=1"):
            self.write_pins(archives=dict(public=dict(url=url, sha256=self.archive_sha,
                                                      size=len(self.archive), format="zip")))
            with self.assertRaises(ValueError):
                fetcher.load_sources(config)
        self.entries[0]["name"] = "../escape.dll"
        self.write_pins()
        with self.assertRaises(ValueError):
            fetcher.load_sources(config)

    def mirror_entry(self, data):
        commit = "a" * 40
        urls = [f"https://raw.githubusercontent.com/one/repo/{commit}/avutil-61.dll",
                f"https://raw.githubusercontent.com/two/repo/{commit}/avutil-61.dll"]
        self.entries[2] = entry("avutil-61.dll", data, dict(urls=urls, missing="mirrors gone"))
        self.write_pins()
        self.seed_archive()
        return urls

    @staticmethod
    def responder(served):
        def urlopen(url, timeout=None):
            value = served[url]
            if isinstance(value, Exception):
                raise value
            response = mock.MagicMock()
            response.__enter__.return_value.read.side_effect = lambda limit: value[:limit]
            return response
        return urlopen

    def test_mirror_file_publishes_and_a_dead_or_wrong_mirror_falls_through(self):
        data = b"mirrored LGPL DLL fixture"
        urls = self.mirror_entry(data)
        served = {urls[0]: fetcher.urllib.error.HTTPError(urls[0], 404, "gone", {}, None), urls[1]: data}
        with mock.patch.object(fetcher.urllib.request, "urlopen", side_effect=self.responder(served)):
            fetcher.main_public(self.root)
        self.assertEqual((self.support / "avutil-61.dll").read_bytes(), data)
        self.assertTrue((self.cache / "support-manifest.json").exists())

    def test_unavailable_mirrors_still_accept_extra_and_never_publish_wrong_bytes(self):
        data = b"mirrored LGPL DLL fixture"
        urls = self.mirror_entry(data)
        served = {urls[0]: fetcher.urllib.error.URLError("offline"), urls[1]: b"y" * len(data)}
        with mock.patch.object(fetcher.urllib.request, "urlopen", side_effect=self.responder(served)):
            with self.assertRaises(SystemExit) as raised:
                fetcher.main_public(self.root)
            self.assertIn("mirrors gone", str(raised.exception))
            self.assertFalse((self.support / "avutil-61.dll").exists())
            folder = self.root / "extra"
            folder.mkdir()
            (folder / "avutil-61.dll").write_bytes(data)
            fetcher.main_public(self.root, folder)
        self.assertEqual((self.support / "avutil-61.dll").read_bytes(), data)

    def test_mirror_urls_must_be_allowlisted_and_commit_pinned(self):
        config = fetcher.load_config(self.root)
        commit = "a" * 40
        for urls in ([], ["http://raw.githubusercontent.com/o/r/%s/f.dll" % commit],
                     ["https://example.com/o/r/%s/f.dll" % commit],
                     ["https://raw.githubusercontent.com/o/r/main/f.dll"],
                     ["https://raw.githubusercontent.com/o/r/%s/f.dll?x=1" % commit]):
            self.entries[2]["source"] = dict(urls=urls)
            self.write_pins()
            with self.assertRaises(ValueError, msg=str(urls)):
                fetcher.load_sources(config)
        self.entries[2]["source"] = dict(text="x", missing="both")
        self.write_pins()
        with self.assertRaises(ValueError):
            fetcher.load_sources(config)

    @unittest.skipUnless(shutil.which("zstd"), "zstd command not installed")
    def test_msys2_style_tar_zst_members_are_read_without_extraction(self):
        folder = Path(self.folder.name)
        stream = io.BytesIO()
        with tarfile.open(fileobj=stream, mode="w") as archive:
            for name, data in (("ucrt64/bin/SDL3.dll", self.dll), ("ucrt64/bin/other.dll", b"other")):
                info = tarfile.TarInfo(name)
                info.size = len(data)
                archive.addfile(info, io.BytesIO(data))
        plain = folder / "fixture.tar"
        plain.write_bytes(stream.getvalue())
        subprocess.run(["zstd", "-q", "-o", str(folder / "fixture.tar.zst"), str(plain)], check=True)
        found = fetcher.archive_members(folder / "fixture.tar.zst", "tar.zst", {"ucrt64/bin/SDL3.dll": len(self.dll)})
        self.assertEqual(found, {"ucrt64/bin/SDL3.dll": self.dll})


class CommittedPinsTests(unittest.TestCase):
    def test_committed_pins_match_the_active_release_and_list_the_unsourced_files(self):
        root = SCRIPTS.parent
        config = fetcher.load_config(root)
        if not (fetcher.active_patchset(root) / fetcher.SOURCES).exists():
            self.skipTest("the active patchset has no public source pins")
        archives, entries = fetcher.load_sources(config)
        self.assertEqual(len(entries), 85)
        missing = sorted(item["name"] for item in entries if set(item["source"]) == {"missing"})
        self.assertEqual(missing, ["skygen/_internal/base_library.zip", "skygen/lasgen.exe", "skygen/skygen.exe"])
        mirrored = sorted(item["name"] for item in entries if "urls" in item["source"])
        self.assertEqual(mirrored, ["avcodec-63.dll", "avformat-63.dll", "avutil-61.dll", "swscale-10.dll"])
        self.assertTrue(all(item["source"]["archive"] in archives for item in entries if "archive" in item["source"]))


if __name__ == "__main__":
    unittest.main()
