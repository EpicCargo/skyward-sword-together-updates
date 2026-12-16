#!/usr/bin/env python3
"""Build tests/paths_windows_test.c (engine start-up paths with the real Windows platform layer and the
.exe's UTF-8 manifest) with MinGW and run each case under an isolated Wine prefix: a "Zelda Ü 日本" data
folder via LARECOMP_DATA_ROOT, a portable start folder, the .exe's own folder, and the refusals."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "build/windows-paths"
NAME = "Zelda Ü 日本"
ENGINE = ROOT / "engine"
# runtime/*.c flags of the engine Makefile on Windows (RTFLAGS + OSFLAGS), plus the stub SDL header.
FLAGS = ["-O1", "-g", "-fno-strict-aliasing", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-parameter",
         "-D_FILE_OFFSET_BITS=64", "-D_POSIX_THREAD_SAFE_FUNCTIONS", "-D_CRT_RAND_S", "-DWIN32_LEAN_AND_MEAN",
         "-DNOMINMAX", "-D_WIN32_WINNT=0x0A00", "-static"]
# label: (case, expected exit status, texts the log must hold)
CASES = {
    "windows-paths-env-root": ("env_root", 0, ["ok env_root"]),
    "windows-paths-portable-root": ("portable_root", 0, ["ok portable_root"]),
    "windows-paths-exe-root": ("exe_root", 0, ["ok exe_root"]),
    "windows-paths-unwritable-root": ("unwritable_root", 1, ["can't write to its folder", "nothing created"]),
    "windows-paths-long-env-root": ("long_env_root", 1, ["can't write to its folder",
                                                          "(LARECOMP_DATA_ROOT is too long)", "nothing created"]),
}


def network_harness():
    """run_test (bounded, one log per label, one retry on Wine's own lost-server error) from the network tests."""
    spec = importlib.util.spec_from_file_location("windows_network", ROOT / "scripts/test-windows-network.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def parse_args(argv=None):
    harness = network_harness()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=shutil.which("x86_64-w64-mingw32-clang") or str(
        ROOT / ".deps/llvm-mingw-20261020-ucrt-ubuntu-22.04-x86_64/bin/x86_64-w64-mingw32-clang"))
    parser.add_argument("--windres", help="default: x86_64-w64-mingw32-windres next to --cc")
    parser.add_argument("--out", type=Path, default=OUT, help="the .exe, logs, summary.json and case folders")
    parser.add_argument("--prefix", type=Path, default=ROOT / "build/wine-paths-test",
                        help="Wine prefix owned by this test (an ambient WINEPREFIX is deliberately ignored)")
    defaults = harness.parse_args([])
    parser.add_argument("--wine", default=defaults.wine)
    parser.add_argument("--wineserver", default=defaults.wineserver)
    parser.add_argument("--timeout", type=float, default=120, help="seconds allowed for each case")
    parser.add_argument("--init-timeout", type=float, default=600, help="seconds allowed for wineboot --init")
    parser.add_argument("--build-only", action="store_true", help="compile, run nothing")
    parser.add_argument("--list", action="store_true", help="print the test labels, build and run nothing")
    args = parser.parse_args(argv)
    args.out, args.prefix = args.out.resolve(), args.prefix.resolve()
    return harness, args


def build(args):
    if not shutil.which(args.cc):
        raise SystemExit("provide --cc with a Windows MinGW compiler (x86_64-w64-mingw32-clang)")
    windres = args.windres or str(Path(args.cc).with_name("x86_64-w64-mingw32-windres"))
    args.out.mkdir(parents=True, exist_ok=True)
    exe = args.out / "paths_windows_test.exe"
    with (args.out / "compile.log").open("w") as log:
        # The engine's own resource script: the UTF-8 activeCodePage manifest the shipped .exe carries (and its icon).
        subprocess.run([windres, "-I", str(ENGINE / "docs/icon"), "-I", str(ENGINE / "runtime/platform"), "-O", "coff",
                        str(ENGINE / "runtime/platform/windows.rc"), "-o", str(args.out / "windows_rc.o")],
                       check=True, stdout=log, stderr=subprocess.STDOUT)
        subprocess.run([args.cc, *FLAGS, "-I", str(ROOT / "tests/stubs"), "-I", str(ENGINE / "runtime"), "-o", str(exe),
                        str(ROOT / "tests/paths_windows_test.c"), str(ENGINE / "runtime/paths.c"),
                        str(ENGINE / "runtime/platform/windows.c"), str(args.out / "windows_rc.o"),
                        "-lwinmm", "-lshell32"], check=True, stdout=log, stderr=subprocess.STDOUT)
    print("Windows compiled: paths_windows_test", flush=True)
    return exe


def main(argv=None):
    harness, args = parse_args(argv)
    if args.list:
        print("\n".join(["wine-init", *CASES]))
        return 0
    exe = build(args)
    if args.build_only:
        return 0
    if not shutil.which(args.wine):
        raise SystemExit(f"Wine not found ({args.wine}); pass --wine")
    out, wine = args.out, args.wine
    work = out / "cases"
    shutil.rmtree(work, ignore_errors=True)
    args.prefix.parent.mkdir(parents=True, exist_ok=True)
    env = {k: v for k, v in os.environ.items() if k != "LARECOMP_DATA_ROOT"}
    env.update(WINEPREFIX=str(args.prefix), WINEDEBUG=os.environ.get("WINEDEBUG", "-all"),
               WINEDLLOVERRIDES="mscoree,mshtml=;winemenubuilder.exe=d", DISPLAY="", WAYLAND_DISPLAY="")
    summary = []

    def write_summary(failure=None):
        (out / "summary.json").write_text(json.dumps(dict(
            passed=summary, failed=failure, wine=wine,
            platform="Windows PE under Wine; not a Windows PC test"), indent=2))

    try:
        harness.run_test("wine-init", [wine, "wineboot", "--init"], out=out, env=env, cwd=ROOT,
                         timeout=args.init_timeout)
        summary.append("wine-init")
        if args.wineserver:
            try:
                subprocess.run([args.wineserver, "-w"], env=env, timeout=min(args.init_timeout, 120), check=False)
            except (OSError, subprocess.TimeoutExpired) as error:
                print("wineserver -w (continuing):", error, file=sys.stderr, flush=True)
        for label, (case, expected, texts) in CASES.items():
            cwd = work / case / "start"
            cwd.mkdir(parents=True)
            program = exe
            if case == "exe_root":  # the .exe itself in a non-ASCII folder, an icon.png shipped beside it
                folder = work / case / (NAME + " program")
                folder.mkdir()
                program = folder / exe.name
                shutil.copy2(exe, program)
                (folder / "icon.png").write_bytes(b"x")
            harness.run_test(label, [wine, str(program), case], out=out, env=env, cwd=cwd, timeout=args.timeout,
                             expected=expected, expect_text=texts[0])
            log = out / (label + ".log")
            missing = [text for text in texts if text not in log.read_text(errors="replace")]
            if missing:
                print(f"--- {label} log tail ---\n{harness.tail(log)}\n---", file=sys.stderr, flush=True)
                raise RuntimeError(f"{label}: output lacks {missing!r}; see {log}")
            notes = [line.strip() for line in log.read_text(errors="replace").splitlines()
                     if line.startswith(("process code page", "note:", "skipped:"))]
            summary.append(label)
            print(label, "PASS" + "".join(f"\n  {note}" for note in notes), flush=True)  # which code page ran, what was skipped
        write_summary()
    except BaseException as error:
        write_summary(str(error))
        raise
    finally:
        if args.wineserver:
            try:
                subprocess.run([args.wineserver, "-k"], env=env, timeout=30, check=False)
            except (OSError, subprocess.TimeoutExpired) as error:
                print("wineserver -k:", error, file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
