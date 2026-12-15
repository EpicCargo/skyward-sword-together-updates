#!/usr/bin/env python3
"""Cross-build the Windows co-op runtime and a game-file-free test package, one job.

Requires LLVM-MinGW and matching SDL3/FFmpeg/shaderc public C headers on the Linux
build machine. Builds the runtime only; first-run setup builds the player's DLL.
"""
import argparse
import calendar
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from engine_patchset import active_patchset, windows_build_paths
from resource_runner import run as run_with_resources
import package_guard

DEFAULT_TC = ROOT / ".deps/llvm-mingw-20261020-ucrt-ubuntu-22.04-x86_64"
NATIVE_TC = ROOT / ".deps/llvm-mingw-20261020-ucrt-x86_64"
PROTO = int(re.search(r"^#define SST_PROTO (\d+)$", (ROOT / "client/src/sst_net.h").read_text(), re.M)[1])
SUPPORT, PREFIX = windows_build_paths(ROOT)


def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1048576), b""):
            h.update(block)
    return h.hexdigest()


def prepare(toolchain):
    for name in ("SDL3", "libavcodec", "libavformat", "libavutil", "libswscale", "shaderc"):
        header = Path("/usr/include") / name
        if not header.is_dir():
            raise RuntimeError("Missing public C headers: " + str(header))
        shutil.copytree(header, PREFIX / "include" / name, dirs_exist_ok=True)
    # ReShade's Windows.h spelling works on Windows; MinGW's Linux sysroot is case sensitive.
    (PREFIX / "include/Windows.h").write_text("#include <windows.h>\n")
    (PREFIX / "lib").mkdir(exist_ok=True)
    for name, lib in (("SDL3", "SDL3"), ("avcodec-63", "avcodec"),
                      ("avformat-63", "avformat"), ("avutil-61", "avutil"),
                      ("swscale-10", "swscale"), ("libshaderc_shared", "shaderc_shared")):
        dll = SUPPORT / (name + ".dll")
        result = subprocess.check_output([str(toolchain / "bin/llvm-readobj"), "--coff-exports", str(dll)], text=True)
        names = re.findall(r"^  Name: (.+)$", result, re.M)
        if not names:
            raise RuntimeError("DLL has no exports: " + str(dll))
        make_import(toolchain, dll.name, lib, names)
    xml = ET.parse(ROOT / ".deps/Vulkan-Headers/registry/vk.xml")
    names = [c.findtext("proto/name") or c.get("name") for c in xml.findall("./commands/command")]
    make_import(toolchain, "vulkan-1.dll", "vulkan-1", sorted(set(names)))


def zip_date():
    """Fixed member time (launcher/publish.py's rule): SOURCE_DATE_EPOCH clamped to 1980..2107, else 1980-01-01."""
    epoch = os.environ.get("SOURCE_DATE_EPOCH")
    if epoch and epoch.isdigit():
        # The ZIP DOS date ends at 2107-12-31 23:59:58; later epochs clamp rather than raise.
        latest = calendar.timegm((2107, 12, 31, 23, 59, 58))
        return max(time.gmtime(min(int(epoch), latest))[:6], (1980, 1, 1, 0, 0, 0))
    return (1980, 1, 1, 0, 0, 0)


def zip_add(archive, name, data, executable=False):
    """One member without build-machine metadata: fixed time, mode 0644/0755, deflate level 6."""
    info = zipfile.ZipInfo(str(name).replace(os.sep, "/"), zip_date())
    info.create_system = 3
    info.external_attr = (stat.S_IFREG | (0o755 if executable else 0o644)) << 16
    archive.writestr(info, data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=6)


def make_import(toolchain, dll, lib, names):
    definition = PREFIX / "lib" / (lib + ".def")
    definition.write_text("LIBRARY " + dll + "\nEXPORTS\n" + "\n".join(names) + "\n")
    subprocess.run([str(toolchain / "bin/llvm-dlltool"), "-m", "i386:x86-64", "-d", str(definition),
                    "-l", str(PREFIX / "lib" / ("lib" + lib + ".dll.a"))], check=True)


def package_target(output=None):
    target = Path(output).absolute() if output else ROOT / "build/dist" / f"SST-Windows-coop-protocol{PROTO}.zip"
    if target.suffix.lower() != ".zip":
        raise ValueError("The package output must end in .zip")
    if target.exists() or target.is_symlink():
        raise FileExistsError(f"Delivery already exists: {target}; choose a new --output path")
    return target


def publish_archive(temporary, target):
    # The temporary archive lives beside the destination. link() publishes it atomically
    # and fails if another build created that name, preserving every existing delivery.
    os.link(temporary, target)
    temporary.unlink()


def snapshot_source_records():
    """Freeze a published snapshot's complete, checksum-verified file inventory."""
    manifest = ROOT / "SOURCE-SHA256.json"
    if not manifest.exists() and not manifest.is_symlink():
        return None
    if manifest.is_symlink() or not manifest.is_file():
        raise ValueError("Source manifest must be a regular file")
    data = manifest.read_bytes()
    def unique(pairs):
        result = {}
        for name, value in pairs:
            if name in result:
                raise ValueError("Duplicate source manifest name: " + name)
            result[name] = value
        return result
    inventory = json.loads(data, object_pairs_hook=unique)
    if not isinstance(inventory, dict) or not inventory:
        raise ValueError("Source manifest must contain a nonempty file inventory")
    records = [("SOURCE-SHA256.json", data)]
    for name, expected in sorted(inventory.items()):
        if not isinstance(name, str) or "\\" in name or ":" in name or "\0" in name or \
                any(part in ("", ".", "..") for part in name.split("/")) or name == "SOURCE-SHA256.json":
            raise ValueError("Invalid source manifest path: " + repr(name))
        if not isinstance(expected, str) or not re.fullmatch(r"[0-9a-f]{64}", expected):
            raise ValueError("Invalid source checksum: " + name)
        path = ROOT
        for part in name.split("/"):
            path = path / part
            if path.is_symlink():
                raise ValueError("Source snapshot paths must be regular files: " + name)
        if not path.is_file():
            raise ValueError("Missing source snapshot file: " + name)
        content = path.read_bytes()
        if hashlib.sha256(content).hexdigest() != expected:
            raise ValueError("Source checksum mismatch: " + name)
        # Archive these exact verified bytes; do not reread a changing source.
        records.append((name, content))
    return records


def write_coop_source(target):
    """Archive a frozen snapshot exactly, or the active legacy source recipe."""
    records = snapshot_source_records()
    if records is not None:
        with zipfile.ZipFile(target, "x", zipfile.ZIP_DEFLATED) as archive:
            for name, content in records:
                zip_add(archive, name, content)
        return
    patchset = active_patchset(ROOT)
    paths = set()
    excluded = {"__pycache__", ".git", ".venv", "node_modules", ".wrangler", "build", "dist", "cache"}

    def source_tree(relative, extensions):
        directory = ROOT / relative
        if not directory.is_dir() or directory.is_symlink():
            return
        for folder, directories, files in os.walk(directory, followlinks=False):
            directories[:] = [name for name in directories if name not in excluded and
                              not (Path(folder) / name).is_symlink()]
            for name in files:
                path = Path(folder) / name
                # JSON belongs only to explicit test fixtures, never runtime settings.
                if path.suffix not in extensions or (path.suffix == ".json" and
                        "fixtures" not in path.relative_to(directory).parts):
                    continue
                if not path.is_symlink() and path.is_file():
                    paths.add(path)

    source_tree("client/src", {".c", ".h", ".inc"})
    source_tree("client/tools", {".c", ".h", ".py"})
    source_tree("client/tests", {".c", ".h", ".py", ".sh", ".json"})
    source_tree("scripts", {".py", ".sh", ".mjs", ".json"})
    source_tree("launcher/tests", {".py", ".json"})
    source_tree("server/rooms/test", {".mjs"})
    paths.update(path for path in (ROOT / "launcher").glob("*") if path.suffix in {".py", ".c"})
    paths.update((ROOT / "third_party/SST-HANDOFF-20261030").glob("*"))
    paths.update((ROOT / "third_party/coop-anything-chaos").glob("*"))
    paths.update(ROOT / name for name in (
        "client/Makefile", "launcher/README.txt", "server/relay.js", "server/reward-catalogue.json", "server/rooms/worker.mjs",
        "server/rooms/package.json", "server/rooms/wrangler.toml", "server/rooms/README.md",
        "README.md", "docs/protocol.md", "docs/world-sync.md", "docs/beedle-purchases.md", "docs/hosting.md",
        "docs/windows-package-readme.txt", "docs/windows-testing.md", "docs/windows-third-party.txt",
        "docs/reward-catalogue.tsv", "docs/story-sync-policy.tsv"))
    with zipfile.ZipFile(target, "w", zipfile.ZIP_DEFLATED) as archive:
        for path in sorted(paths):
            if path.is_file() and not path.is_symlink():
                zip_add(archive, path.relative_to(ROOT).as_posix(), path.read_bytes())
        patches = sorted(patchset.glob("*.patch"))
        metadata = [patchset / "base.txt", patchset / "windows-support.json"]
        for path in sorted(patches + metadata):
            if path.is_symlink():
                raise ValueError("Source patch recipe must contain regular files")
            if path.is_file():
                zip_add(archive, "engine-patches/" + path.name, path.read_bytes())


CI_RUNTIME = ("skyrecomp.exe", "skyrecomp.dll.a")
CI_HELPERS = ("sst-session-host.exe", "sst-network-check.exe")
# The launcher shortcut exe; CI jobs before 2026-12-15 lack it. Never part of the game package.
CI_LAUNCHER = "SST-Update-and-Play.exe"


class ArtifactError(ValueError):
    pass


def _unique_json(data, label):
    def unique(pairs):
        result = {}
        for name, value in pairs:
            if name in result:
                raise ArtifactError(f"Duplicate key in {label}: {name}")
            result[name] = value
        return result
    try:
        return json.loads(data, object_pairs_hook=unique)
    except (UnicodeDecodeError, json.JSONDecodeError):
        raise ArtifactError(label + " is not valid JSON") from None


def verify_ci_artifact(folder, source_manifest=None):
    """Check a downloaded CI windows-runtime artifact before anything is packaged from it.

    Every regular file must be listed in ARTIFACT-SHA256.json with a matching hash (no
    extra, missing or linked files), BUILD-RECEIPT.json must report a passing build whose
    artifact hashes agree, and its source_inventory_sha256 must equal this tree's
    SOURCE-SHA256.json. Returns {name: bytes} of the verified runtime (and helper) files,
    the receipt and the inventory, so callers package exactly the bytes that were checked.
    """
    folder = Path(folder)
    source_manifest = Path(source_manifest) if source_manifest is not None else ROOT / "SOURCE-SHA256.json"
    if folder.is_symlink() or not folder.is_dir():
        raise ArtifactError("CI artifact must be a regular folder: " + str(folder))
    inventory_path = folder / "ARTIFACT-SHA256.json"
    if inventory_path.is_symlink() or not inventory_path.is_file():
        raise ArtifactError("CI artifact has no ARTIFACT-SHA256.json")
    inventory = _unique_json(inventory_path.read_bytes(), "ARTIFACT-SHA256.json")
    if not isinstance(inventory, dict) or not inventory:
        raise ArtifactError("ARTIFACT-SHA256.json must be a nonempty object")
    present = {}
    for current, directories, files in os.walk(folder, followlinks=False):
        for name in directories + files:
            path = Path(current) / name
            if path.is_symlink():
                raise ArtifactError("Link in CI artifact: " + path.relative_to(folder).as_posix())
        for name in files:
            path = Path(current) / name
            if not path.is_file():
                raise ArtifactError("Special file in CI artifact: " + path.relative_to(folder).as_posix())
            present[path.relative_to(folder).as_posix()] = path
    present.pop("ARTIFACT-SHA256.json")
    for name, expected in inventory.items():
        if not isinstance(name, str) or not isinstance(expected, str) or not re.fullmatch(r"[0-9a-f]{64}", expected):
            raise ArtifactError("Invalid ARTIFACT-SHA256.json entry: " + repr(name))
    missing = sorted(set(inventory) - set(present))
    extra = sorted(set(present) - set(inventory))
    if missing:
        raise ArtifactError("CI artifact is missing listed files: " + ", ".join(missing))
    if extra:
        raise ArtifactError("CI artifact has unlisted files: " + ", ".join(extra))
    contents = {}
    launcher = None
    for name, path in sorted(present.items()):
        data = path.read_bytes()
        if hashlib.sha256(data).hexdigest() != inventory[name]:
            raise ArtifactError("CI artifact checksum mismatch: " + name)
        if name in CI_RUNTIME + CI_HELPERS + ("BUILD-RECEIPT.json",):
            contents[name] = data
        elif name == CI_LAUNCHER:
            launcher = data
    for name in CI_RUNTIME + ("BUILD-RECEIPT.json",):
        if name not in contents:
            raise ArtifactError("CI artifact lacks " + name)
    helpers = [name for name in CI_HELPERS if name in contents]
    if helpers and len(helpers) != len(CI_HELPERS):
        raise ArtifactError("CI artifact has an incomplete network helper set")
    receipt = _unique_json(contents.pop("BUILD-RECEIPT.json"), "BUILD-RECEIPT.json")
    if not isinstance(receipt, dict) or receipt.get("passed") is not True:
        raise ArtifactError("CI BUILD-RECEIPT.json does not report a passing build")
    for flag in ("game_files_used", "game_library_built", "game_launched"):
        if receipt.get(flag) is not False:
            raise ArtifactError("CI BUILD-RECEIPT.json must record " + flag + "=false")
    recorded = receipt.get("artifacts")
    if not isinstance(recorded, dict):
        raise ArtifactError("CI BUILD-RECEIPT.json has no artifacts table")
    checked = {name: contents[name] for name in CI_RUNTIME + tuple(helpers)}
    if launcher is not None:
        checked[CI_LAUNCHER] = launcher
    for name, data in checked.items():
        entry = recorded.get(name)
        if not isinstance(entry, dict) or entry.get("sha256") != inventory[name] or entry.get("bytes") != len(data):
            raise ArtifactError("BUILD-RECEIPT.json disagrees with ARTIFACT-SHA256.json for " + name)
    if source_manifest.is_symlink() or not source_manifest.is_file():
        raise ArtifactError("This tree has no regular SOURCE-SHA256.json to compare with the CI receipt")
    tree = digest(source_manifest)
    if receipt.get("source_inventory_sha256") != tree:
        raise ArtifactError("CI artifact was built from a different source inventory "
                            f"({receipt.get('source_inventory_sha256')}) than this tree's SOURCE-SHA256.json ({tree})")
    return dict(files=contents, receipt=receipt, inventory=inventory, helpers=bool(helpers), launcher=launcher)


def stage_ci_artifact(verified, folder):
    """Write the verified bytes to a private folder; packaging never rereads the download."""
    folder = Path(folder)
    folder.mkdir()
    for name, data in verified["files"].items():
        (folder / name).write_bytes(data)
    return folder


GAMELIB_ENGINE_FILES = ("runtime/cpu.h", "runtime/simd.h", "runtime/simd_fp.h", "runtime/gamelib.h",
                        "tools/gamelib_entry.c", "runtime/hle/hle_symbols.txt")


def check_engine_tree(engine, expected_tree):
    """gamelib-src comes from engine/: it must be the receipt's engine tree, with those files unedited."""
    if not isinstance(expected_tree, str) or not re.fullmatch(r"[0-9a-f]{40}", expected_tree):
        raise ArtifactError("CI BUILD-RECEIPT.json records no engine_tree; use a newer CI artifact")
    engine = Path(engine)
    hint = "; restore it in a fresh checkout with python3 scripts/restore-engine.py"
    if engine.is_symlink() or not (engine / ".git").exists():
        raise ArtifactError(f"No engine git checkout at {engine}" + hint)
    tree = subprocess.run(["git", "-C", str(engine), "rev-parse", "HEAD^{tree}"],
                          capture_output=True, text=True).stdout.strip()
    if tree != expected_tree:
        raise ArtifactError(f"engine/ is tree {tree or 'unknown'}, but the CI artifact was built from {expected_tree}" + hint)
    edited = subprocess.run(["git", "-C", str(engine), "status", "--porcelain", "--", *GAMELIB_ENGINE_FILES],
                            capture_output=True, text=True, check=True).stdout
    if edited.strip():
        raise ArtifactError("engine/ has local changes in packaged files: " + " ".join(
            line[3:] for line in edited.splitlines() if line.strip()) + hint)


def package_from_ci(toolchain, output, runtime_dir, network_dir=None):
    """--package-only --runtime-dir: package a verified CI artifact, never the local build."""
    verified = verify_ci_artifact(runtime_dir)
    check_engine_tree(ROOT / "engine", verified["receipt"].get("engine_tree"))
    if verified["helpers"] and network_dir is not None:
        raise ArtifactError("The CI artifact carries its own network helpers; drop --network-dir")
    if not verified["helpers"] and network_dir is None:
        raise ArtifactError("This CI artifact has no network helpers; pass --network-dir with "
                            "sst-session-host.exe and sst-network-check.exe, or use a newer CI artifact")
    (ROOT / "build").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="sst-ci-runtime-", dir=ROOT / "build") as work:
        staged = stage_ci_artifact(verified, Path(work) / "runtime")
        package(toolchain, output, runtime_dir=staged, network_dir=staged if verified["helpers"] else network_dir)


def package(toolchain, output=None, *, runtime_dir=None, network_dir=None,
            game_source_root=None, source_archive=None):
    """Package explicit accepted artifacts, or the conventional build by default.

    The caller verifies candidate hashes before selecting isolated inputs.
    game_source_root supplies matching game ABI headers, not game data.
    """
    runtime_dir = Path(runtime_dir) if runtime_dir is not None else ROOT / "engine/build/windows"
    network_dir = Path(network_dir) if network_dir is not None else ROOT / "build/windows-network"
    game_source_root = Path(game_source_root) if game_source_root is not None else ROOT / "engine"
    dist = ROOT / "build/dist"
    dist.mkdir(parents=True, exist_ok=True)
    target = package_target(output)
    target.parent.mkdir(parents=True, exist_ok=True)
    # A new staging folder prevents saves, logs or game files from entering a subsequent package.
    # copytree dereferences links, so refuse any link in a copied input tree first.
    for tree in (SUPPORT, NATIVE_TC / "include", NATIVE_TC / "x86_64-w64-mingw32",
                 NATIVE_TC / "lib/clang/23/include", ROOT / ".deps/windows-licenses"):
        if tree.is_symlink():
            raise ValueError("Symlinked package input folder: " + str(tree))
        for folder, directories, files in os.walk(tree, followlinks=False):
            for name in directories + files:
                if (Path(folder) / name).is_symlink():
                    raise ValueError("Symlink in a package input folder: " + str(Path(folder) / name))
    with tempfile.TemporaryDirectory(prefix="sst-win-package-", dir=ROOT / "build") as work:
        stage = Path(work) / "Skyward Sword Together"
        shutil.copytree(SUPPORT, stage, ignore=shutil.ignore_patterns("zig"))
        compiler = stage / "compiler"
        (compiler / "bin").mkdir(parents=True)
        # Only the x64 C compiler/linker and their dependencies, with public SDK headers.
        binaries = ("clang.exe", "clang-23.exe", "ld.lld.exe", "libLLVM-23.dll", "libclang-cpp.dll",
                    "libc++.dll", "libunwind.dll", "libwinpthread-1.dll")
        for name in binaries:
            shutil.copy2(NATIVE_TC / "bin" / name, compiler / "bin" / name)
        for path in (NATIVE_TC / "bin").glob("*.cfg"):
            shutil.copy2(path, compiler / "bin" / path.name)
        shutil.copytree(NATIVE_TC / "include", compiler / "include")
        shutil.copytree(NATIVE_TC / "x86_64-w64-mingw32", compiler / "x86_64-w64-mingw32")
        shutil.copytree(NATIVE_TC / "lib/clang/23/include", compiler / "lib/clang/23/include")
        runtime = compiler / "lib/clang/23/lib/windows"
        runtime.mkdir(parents=True)
        for path in (NATIVE_TC / "lib/clang/23/lib/windows").glob("*-x86_64.a"):
            shutil.copy2(path, runtime / path.name)
        shutil.copy2(NATIVE_TC / "LICENSE.TXT", compiler / "LICENSE.TXT")
        for name in ("skyrecomp.exe", "skyrecomp.dll.a"):
            shutil.copy2(runtime_dir / name, stage / name)
        for name in ("libc++.dll", "libunwind.dll", "libwinpthread-1.dll"):
            shutil.copy2(toolchain / "x86_64-w64-mingw32/bin" / name, stage / name)
        game = stage / "gamelib-src"
        game.mkdir()
        for name in ("cpu.h", "simd.h", "simd_fp.h", "gamelib.h"):
            shutil.copy2(game_source_root / "runtime" / name, game / name)
        shutil.copy2(game_source_root / "tools/gamelib_entry.c", game / "gamelib_entry.c")
        shutil.copy2(game_source_root / "runtime/hle/hle_symbols.txt", game / "hle_symbols.txt")
        shutil.copy2(network_dir / "sst-network-check.exe", stage / "sst-network-check.exe")
        shutil.copy2(network_dir / "sst-session-host.exe", stage / "sst-session-host.exe")
        online = stage / "online"; online.mkdir()
        for source, name in [("sst_online_init.py", "__init__.py"), ("sst_online.py", "sst_online.py"), ("sst_online_transport.py", "sst_online_transport.py")]:
            shutil.copy2(ROOT / "launcher" / source, online / name)
        # The launcher's Save diagnostics refuses to write a report this guard blocks.
        shutil.copy2(package_guard.__file__, online / "package_guard.py")
        shutil.copy2(ROOT / "docs/windows-package-readme.txt", stage / "READ-ME-FIRST.txt")
        shutil.copy2(ROOT / "docs/windows-testing.md", stage / "windows-testing.md")
        shutil.copy2(ROOT / "docs/beedle-purchases.md", stage / "beedle-purchases.md")
        shutil.copy2(ROOT / "docs/windows-third-party.txt", stage / "THIRD-PARTY.txt")
        licenses = stage / "licenses"
        licenses.mkdir()
        shutil.copy2(toolchain / "LICENSE.TXT", licenses / "LLVM-LICENSE.txt")
        for name in ("COPYING", "COPYING.MinGW-w64-runtime.txt", "COPYING.MinGW-w64.txt", "COPYING.winpthreads.txt"):
            shutil.copy2(toolchain / "x86_64-w64-mingw32/share/mingw32" / name, licenses / name)
        extra = ROOT / ".deps/windows-licenses"
        if not extra.is_dir():
            raise RuntimeError("Run scripts/fetch-windows-support.py first to fetch third-party notices")
        shutil.copytree(extra, licenses, dirs_exist_ok=True)
        # Include the co-op sources and patch series needed to reproduce this modified runtime.
        if source_archive is None:
            write_coop_source(stage / "co-op-source.zip")
        else:
            source_archive = Path(source_archive)
            if source_archive.is_symlink() or not source_archive.is_file():
                raise ValueError("Candidate source archive must be a regular file")
            with zipfile.ZipFile(source_archive) as source:
                if source.testzip() is not None:
                    raise ValueError("Candidate source archive failed its CRC check")
            shutil.copy2(source_archive, stage / "co-op-source.zip")
        files = sorted(p for p in stage.rglob("*") if p.is_file())
        (stage / "SHA256.txt").write_text("".join(digest(p) + "  " + p.relative_to(stage).as_posix() + "\n" for p in files))
        with tempfile.NamedTemporaryFile(prefix=target.name + ".", suffix=".tmp", dir=target.parent, delete=False) as f:
            temporary = Path(f.name)
        try:
            # Same inputs, same bytes: fixed times, and modes by file type, not the checkout's umask.
            with zipfile.ZipFile(temporary, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as archive:
                for path in sorted(stage.rglob("*")):
                    if path.is_file():
                        zip_add(archive, path.relative_to(Path(work)).as_posix(), path.read_bytes(),
                                executable=path.suffix.lower() in (".exe", ".dll"))
            # Exactly the bytes about to ship: no game data, keys, saves or personal paths.
            package_guard.enforce(temporary, label="Windows package")
            publish_archive(temporary, target)
        finally:
            temporary.unlink(missing_ok=True)
    print(str(target), digest(target), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--toolchain", type=Path, default=DEFAULT_TC)
    parser.add_argument("--no-fetch", action="store_true", help="use already cached upstream support files")
    parser.add_argument("--package-only", action="store_true", help="package the already compiled runtime")
    parser.add_argument("--output", type=Path, help="new ZIP path for a candidate; existing deliveries are never overwritten")
    parser.add_argument("--runtime-dir", type=Path,
                        help="with --package-only: package a downloaded CI windows-runtime artifact folder "
                             "after checking ARTIFACT-SHA256.json and its BUILD-RECEIPT source inventory")
    parser.add_argument("--network-dir", type=Path,
                        help="with --runtime-dir: helper .exe folder, only for CI artifacts without network helpers")
    parser.add_argument("--build-worker", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.runtime_dir is not None and not args.package_only:
        parser.error("--runtime-dir requires --package-only")
    if args.network_dir is not None and args.runtime_dir is None:
        parser.error("--network-dir requires --runtime-dir")
    tc = args.toolchain.resolve()
    if args.build_worker:
        if os.environ.get("SST_RESOURCE_RUNNER_PID") != str(os.getppid()) or os.getpgrp() != os.getpid():
            parser.error("the internal build worker requires its monitored process group")
        build_runtime(tc)
        return
    try:
        output = package_target(args.output)
    except (ValueError, FileExistsError) as error:
        parser.error(str(error))
    if not args.no_fetch and not args.package_only:
        subprocess.run(["python3", str(ROOT / "scripts/fetch-windows-support.py")], check=True)
        subprocess.run(["python3", str(ROOT / "scripts/fetch-windows-compiler.py")], check=True)
    if not (NATIVE_TC / "bin/clang.exe").exists():
        parser.error("Run scripts/fetch-windows-compiler.py to fetch the native Windows setup compiler")
    if not args.package_only:
        result = run_with_resources([sys.executable, str(Path(__file__).resolve()), "--build-worker", "--toolchain", str(tc)],
                                    rss_mib=4096, available_mib=6144, nice=10,
                                    label="Windows background build", lock=ROOT / "build/developer-build.lock")
        if result:
            raise SystemExit(result)
    if args.runtime_dir is not None:
        try:
            package_from_ci(tc, output, args.runtime_dir, args.network_dir)
        except ArtifactError as error:
            parser.error(str(error))
        return
    package(tc, output)


def prefix_map_flags():
    """Keep the builder's home folder out of __FILE__ strings and debug info.

    Either mapping removes the user name, so clang's choice between overlapping
    maps does not matter. Paths with spaces would split the CC word; the package
    guard still refuses any home path that remains.
    """
    flags = []
    for folder, alias in ((ROOT.resolve(), "sst"), (Path.home().resolve(), "~")):
        text = str(folder)
        if text != "/" and not any(ch.isspace() for ch in text):
            flags.append("-ffile-prefix-map=" + text + "=" + alias)
    return flags


def build_runtime(tc):
    # Called only inside the monitored worker's owned process group, including import-library tools.
    prepare(tc)
    remap = " ".join(prefix_map_flags())
    remap = " " + remap if remap else ""
    env = os.environ.copy()
    env["MAKEFLAGS"] = env["MFLAGS"] = ""
    inc = ":".join(str(ROOT / ".deps" / name / "include") for name in ("Vulkan-Headers", "VulkanMemoryAllocator"))
    env["C_INCLUDE_PATH"] = inc
    env["CPLUS_INCLUDE_PATH"] = inc
    command = ["make", "-C", str(ROOT / "engine"), "-j1", "PLATFORM=windows", "B=build/windows",
               "DEPS=" + str(PREFIX), "CC=" + str(tc / "bin/x86_64-w64-mingw32-clang") + remap,
               "CXX=" + str(tc / "bin/x86_64-w64-mingw32-clang++") + remap,
               "WINDRES=" + str(tc / "bin/x86_64-w64-mingw32-windres"), "build/windows/skyrecomp.exe"]
    subprocess.run(command, env=env, check=True)
    helper_dir = ROOT / "build/windows-network"
    helper_dir.mkdir(parents=True, exist_ok=True)
    subprocess.run(["make", "-C", str(ROOT / "client"), "-j1", "B=" + str(helper_dir), "EXEEXT=.exe",
                    "CC=" + str(tc / "bin/x86_64-w64-mingw32-clang") + remap,
                    "CFLAGS=-O2 -g -std=c11 -D_GNU_SOURCE -D_CRT_RAND_S -Wall -Wextra -static",
                    "LDLIBS=-lwinpthread -lws2_32 -lm", str(helper_dir / "sst-session-host.exe"),
                    str(helper_dir / "sst-network-check.exe")], env=env, check=True)


if __name__ == "__main__":
    main()
