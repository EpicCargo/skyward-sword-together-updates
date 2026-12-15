#!/usr/bin/env python3
"""Write the verification folder launcher/release.py --verification-dir reads.

Inputs:
  --artifact      the downloaded CI windows-runtime artifact folder
  --live-summary  the live-queue.py summary.json from testing that same skyrecomp.exe
  --package       the Windows ZIP built by scripts/build-windows.py --package-only --runtime-dir
  --out           new verification folder (must not exist)

Refuses when: the artifact fails ARTIFACT-SHA256.json/BUILD-RECEIPT.json checks, its
source_inventory_sha256 differs from this tree's SOURCE-SHA256.json, any tree file
differs from SOURCE-SHA256.json, a required live item is missing or not 'pass', the
tested skyrecomp.exe is not the artifact's, the package does not carry the artifact's
binaries, or the package fails the privacy guard. Writes finalized.json, package.json
and tested-binaries.json. No game, compiler, network or Windows program is used.
"""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile
import zipfile

ROOT = CODE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
sys.path.insert(0, str(ROOT / "launcher"))
import package_guard  # noqa: E402

# Default live-queue.py items (the non-optional queue). --require replaces this list.
DEFAULT_REQUIRED = ("notices", "carry", "death_carry", "memory-ab", "udp-blocked")
PREFIX = "Skyward Sword Together/"
LINUX_RUNTIME = "engine/build/skyrecomp"


class VerificationError(Exception):
    pass


def _load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def digest(path):
    with open(path, "rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def protocol(root):
    return int(re.search(r"^#define SST_PROTO (\d+)$", (root / "client/src/sst_net.h").read_text(), re.M)[1])


def check_live(summary_path, required, runtime_sha256, tested_exe=None):
    """Every required item's last entry must be 'pass' for the artifact's exact skyrecomp.exe."""
    try:
        summary = json.loads(Path(summary_path).read_text())
    except (OSError, ValueError) as error:
        raise VerificationError(f"Live summary could not be read: {error}") from None
    if not isinstance(summary, dict) or not isinstance(summary.get("items"), list):
        raise VerificationError("Live summary has no items list")
    status = {}
    for item in summary["items"]:
        if isinstance(item, dict) and isinstance(item.get("name"), str):
            status[item["name"]] = item.get("status")
    failed = [f"{name}={status.get(name, 'not run')}" for name in required if status.get(name) != "pass"]
    if failed:
        raise VerificationError("Required live items did not pass: " + ", ".join(failed))
    exe = Path(tested_exe) if tested_exe is not None else Path(str(summary.get("exe") or ""))
    if not str(summary.get("exe") or "") and tested_exe is None:
        raise VerificationError("Live summary names no tested exe; pass --tested-exe")
    if exe.is_symlink() or not exe.is_file():
        raise VerificationError(f"Tested exe not readable: {exe}; pass --tested-exe with the staged copy")
    if digest(exe) != runtime_sha256:
        raise VerificationError("The live-tested skyrecomp.exe is not the CI artifact's skyrecomp.exe")
    return dict(run=summary.get("run"), finished=summary.get("finished"),
                required={name: "pass" for name in required})


def check_package(package, verified):
    """The ZIP must carry the artifact's exact runtime (and helpers) and pass the privacy guard."""
    package = Path(package)
    if package.is_symlink() or not package.is_file():
        raise VerificationError("Package must be a regular file: " + str(package))
    try:
        with zipfile.ZipFile(package) as archive:
            if archive.testzip() is not None:
                raise VerificationError("Package failed its CRC check")
            for name, data in verified["files"].items():
                try:
                    packed = archive.read(PREFIX + name)
                except KeyError:
                    raise VerificationError("Package lacks " + name) from None
                if packed != data:
                    raise VerificationError("Package " + name + " differs from the CI artifact")
    except zipfile.BadZipFile:
        raise VerificationError("Package is not a ZIP") from None
    try:
        package_guard.enforce(package, label="Windows package")
    except package_guard.PackageGuardError as error:
        raise VerificationError(str(error)) from None


def tested_binaries(root, package, release):
    """Hashes release.py rechecks: the Linux runtime and, for online packages, helper and launcher."""
    linux = root / LINUX_RUNTIME
    if linux.is_symlink() or not linux.is_file():
        raise VerificationError(f"Missing {LINUX_RUNTIME}; build the Linux runtime that ships beside this package")
    result = {LINUX_RUNTIME: digest(linux)}
    for relative in release.ONLINE_VERIFIED:
        path = root / relative
        if path.is_file() and not path.is_symlink():
            result[relative] = digest(path)
    try:
        release.verify_online_inputs(package, result, root)
    except release.UpdateError as error:
        raise VerificationError(str(error)) from None
    return result


def make(args, root=None):
    root = Path(root) if root is not None else ROOT
    out = Path(args.out).absolute()
    if os.path.lexists(out):
        raise VerificationError("Refusing to overwrite existing verification folder: " + str(out))
    builder = _load("sst_build_windows", CODE / "scripts/build-windows.py")
    release = _load("sst_release", CODE / "launcher/release.py")
    try:
        verified = builder.verify_ci_artifact(args.artifact, root / "SOURCE-SHA256.json")
    except builder.ArtifactError as error:
        raise VerificationError(str(error)) from None
    receipt = verified["receipt"]
    try:
        with mock_root(builder, root):
            builder.snapshot_source_records()
    except ValueError as error:
        raise VerificationError("This tree differs from SOURCE-SHA256.json: " + str(error)) from None
    runtime = verified["inventory"]["skyrecomp.exe"]
    required = tuple(name for name in (args.require.split(",") if args.require else DEFAULT_REQUIRED) if name)
    if not required:
        raise VerificationError("At least one required live item is needed")
    live = check_live(args.live_summary, required, runtime, args.tested_exe)
    check_package(args.package, verified)
    package = Path(args.package).absolute()
    binaries = tested_binaries(root, package, release)
    binaries["windows/skyrecomp.exe"] = runtime
    if verified["launcher"] is not None:
        binaries["windows/SST-Update-and-Play.exe"] = verified["inventory"][builder.CI_LAUNCHER]
    finalized = dict(complete=True, protocol=protocol(root), source_commit=receipt.get("source_commit"),
                     source_inventory_sha256=receipt["source_inventory_sha256"],
                     ci_artifact=Path(args.artifact).name, live=live,
                     network_helpers="ci-artifact" if verified["helpers"] else "separate",
                     launcher_exe="ci-artifact" if verified["launcher"] is not None else "none")
    records = {"finalized.json": finalized,
               "package.json": dict(privacy_checked=True, path=str(package), sha256=digest(package)),
               "tested-binaries.json": dict(sorted(binaries.items()))}
    out.parent.mkdir(parents=True, exist_ok=True)
    staging = Path(tempfile.mkdtemp(prefix="." + out.name + ".partial-", dir=out.parent))
    try:
        for name, value in records.items():
            (staging / name).write_text(json.dumps(value, indent=2) + "\n")
        if os.path.lexists(out):
            raise VerificationError("Verification folder appeared while writing: " + str(out))
        os.rename(staging, out)
    except BaseException:
        shutil.rmtree(staging, ignore_errors=True)
        raise
    return dict(out=str(out), package_sha256=records["package.json"]["sha256"], runtime_sha256=runtime,
                live_run=live["run"])


class mock_root:
    """Point build-windows.py's source snapshot check at the chosen tree."""
    def __init__(self, module, root):
        self.module, self.root = module, root

    def __enter__(self):
        self.saved = self.module.ROOT
        self.module.ROOT = self.root

    def __exit__(self, *exc):
        self.module.ROOT = self.saved


def parse(argv):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--artifact", required=True, type=Path, help="CI windows-runtime artifact folder")
    parser.add_argument("--live-summary", required=True, type=Path, help="live-queue.py summary.json")
    parser.add_argument("--package", required=True, type=Path, help="Windows ZIP from build-windows.py --runtime-dir")
    parser.add_argument("--out", required=True, type=Path, help="new verification folder")
    parser.add_argument("--require", default="",
                        help="comma-separated live item names that must pass (default: " + ",".join(DEFAULT_REQUIRED) + ")")
    parser.add_argument("--tested-exe", type=Path,
                        help="local copy of the live-tested skyrecomp.exe when the summary's exe path is not readable here")
    return parser.parse_args(argv)


def main(argv=None):
    args = parse(argv)
    try:
        result = make(args)
    except VerificationError as error:
        print("make-verification: " + str(error), file=sys.stderr)
        return 2
    print(json.dumps(result, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
