#!/usr/bin/env python3
"""Test Windows PE networking under an isolated Wine prefix against Linux clients/hosts."""
import argparse
import json
import os
from pathlib import Path
import select
import shutil
import signal
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "build/windows-network"
WINDOWS_UNIT_TESTS = ["defeat_test", "stream_test", "spawn_test", "animation_test", "world_test", "motion_test",
                      "chest_test", "udp_queue_test", "scene_history_test"]
WINDOWS_EXES = WINDOWS_UNIT_TESTS + ["queue_fixture", "host_fixture", "backup_portable_test", "path_test", "four_player",
                                     "udp_fixture", "net_e2e", "sst-network-check"]
LINUX_BINARIES = ["four_player", "host_fixture", "udp_fixture", "net_e2e", "network_check"]


def parse_args(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=OUT,
                        help="directory with the cross-compiled .exe files; logs and summary.json go here too")
    parser.add_argument("--native", type=Path, default=ROOT / "client/build",
                        help="directory with the Linux peers built by make -C client")
    parser.add_argument("--prefix", type=Path, default=ROOT / "build/wine-network-test",
                        help="Wine prefix owned by these tests (an ambient WINEPREFIX is deliberately ignored)")
    # Debian/Ubuntu's /usr/bin/wine wrapper warns on stderr when wine32 is absent, and the harnesses
    # treat any child stderr as a failure, so prefer the 64-bit loader it would exec anyway.
    parser.add_argument("--wine", default=next((path for path in ("/usr/lib/wine/wine64",) if os.access(path, os.X_OK)),
                                               None) or shutil.which("wine") or shutil.which("wine64") or "wine")
    parser.add_argument("--wineserver", default=shutil.which("wineserver") or next(
        (path for path in ("/usr/lib/wine/wineserver64", "/usr/lib/wine/wineserver") if os.access(path, os.X_OK)), None))
    parser.add_argument("--timeout", type=float, default=180, help="seconds allowed for each test")
    parser.add_argument("--init-timeout", type=float, default=600, help="seconds allowed for wineboot --init")
    parser.add_argument("--list", action="store_true", help="print the test labels and required files, run nothing")
    args = parser.parse_args(argv)
    if args.timeout <= 0 or args.init_timeout <= 0:
        parser.error("timeouts must be positive")
    args.out, args.native, args.prefix = args.out.resolve(), args.native.resolve(), args.prefix.resolve()
    return args


def labels():
    result = ["wine-init"] + ["windows-" + name for name in WINDOWS_UNIT_TESTS]
    result += ["windows-queue-recovery", "windows-snapshot-recovery", "windows-snapshot-host",
               "windows-default-room-aliases", "windows-backup", "windows-path", "windows-host-mixed", "linux-host-mixed",
               "windows-udp-mixed", "linux-udp-mixed", "windows-udp-wire", "windows-udp-client",
               "windows-udp-fallback", "windows-udp-checker", "relay-mixed-clients", "windows-checker-success",
               "linux-checker-success", "windows-checker-refused"]
    return result


def required_files(args):
    return ([args.out / (name + ".exe") for name in WINDOWS_EXES] +
            [args.native / name for name in LINUX_BINARIES])


def tail(path, lines=60):
    try:
        return "\n".join(path.read_text(errors="replace").splitlines()[-lines:])
    except OSError:
        return "(no log)"


def wine_infrastructure_failure(log_text):
    """True when Wine's loader itself lost wineserver ("wine client error:<tid>: recvmsg: ...").

    ntdll prints this before the test's main() can run; it is a Wine setup failure, never a
    result of the Windows code under test (whose own errors are not prefixed "wine client error").
    """
    return "wine client error:" in log_text


def run_test(label, command, *, out, env, cwd, timeout, expected=0, expect_text=None):
    """Run one bounded test into out/<label>.log; retry once only if Wine lost its server."""
    log_path = out / (label + ".log")
    for attempt in (1, 2):
        with log_path.open("w") as log:
            # Own session so a timeout also stops Wine children started by Python harnesses.
            process = subprocess.Popen(command, cwd=cwd, env=env, stdout=log, stderr=subprocess.STDOUT,
                                       start_new_session=True)
            try:
                code = process.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                os.killpg(process.pid, signal.SIGKILL)
                process.wait()
                code = None
        text = log_path.read_text(errors="replace")
        if code == expected and (not expect_text or expect_text in text):
            return
        if attempt == 1 and wine_infrastructure_failure(text):
            print(f"{label}: Wine lost its wineserver connection; retrying once:\n{tail(log_path, 5)}",
                  file=sys.stderr, flush=True)
            continue
        why = "timed out" if code is None else f"exit {code}, expected {expected}"
        if code == expected:
            why = f"output lacks {expect_text!r}"
        print(f"--- {label} log tail ---\n{tail(log_path)}\n---", file=sys.stderr, flush=True)
        raise RuntimeError(f"{label}: {why}; see {log_path}")


def main(argv=None):
    args = parse_args(argv)
    if args.list:
        print("\n".join(labels()))
        print("requires:", *[str(path) for path in required_files(args)], sep="\n  ")
        return 0
    missing = [str(path) for path in required_files(args) if not path.is_file()]
    if missing:
        raise SystemExit("Missing test binaries (run build-windows-network.py and make -C client first):\n  "
                         + "\n  ".join(missing))
    if not shutil.which(args.wine):
        raise SystemExit(f"Wine not found ({args.wine}); pass --wine")
    if not shutil.which("node"):
        raise SystemExit("node is required for the relay tests")
    out, native, wine = args.out, args.native, args.wine
    args.prefix.parent.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, WINEPREFIX=str(args.prefix), WINEDEBUG=os.environ.get("WINEDEBUG", "-all"),
               WINEDLLOVERRIDES="mscoree,mshtml=;winemenubuilder.exe=d", DISPLAY="", WAYLAND_DISPLAY="",
               LIBGL_ALWAYS_SOFTWARE="1")
    summary = []

    def win(name):
        return [wine, str(out / (name + ".exe"))]

    def run(label, command, overrides=None, expected=0, cwd=ROOT, timeout=None, expect_text=None):
        run_test(label, command, out=out, env=env | (overrides or {}), cwd=cwd, timeout=timeout or args.timeout,
                 expected=expected, expect_text=expect_text)
        summary.append(label)
        print(label, "PASS", flush=True)

    def write_summary(failure=None):
        (out / "summary.json").write_text(json.dumps(dict(
            passed=summary, failed=failure, wine=wine,
            platform="Windows PE under Wine; not a Windows game/PC test"), indent=2))

    try:
        # The first Wine start creates the prefix; do it once, bounded, before any per-test timeout.
        run("wine-init", [wine, "wineboot", "--init"], timeout=args.init_timeout)
        if args.wineserver:
            try:  # Let prefix-creation services settle; a lingering one must not fail the run.
                subprocess.run([args.wineserver, "-w"], env=env, timeout=min(args.init_timeout, 120), check=False)
            except (OSError, subprocess.TimeoutExpired) as error:
                print("wineserver -w (continuing):", error, file=sys.stderr, flush=True)
        for name in WINDOWS_UNIT_TESTS:
            run("windows-" + name, win(name))
        run("windows-queue-recovery", [sys.executable, str(ROOT / "client/tests/queue_e2e.py")], {
            "SST_QUEUE_CLIENT_COMMAND": json.dumps(win("queue_fixture"))})
        run("windows-snapshot-recovery", [sys.executable, str(ROOT / "client/tests/refresh_e2e.py")], {
            "SST_QUEUE_CLIENT_COMMAND": json.dumps(win("queue_fixture"))})
        run("windows-snapshot-host", [sys.executable, str(ROOT / "client/tests/refresh_host_test.py")], {
            "SST_TEST_HOST_COMMAND": json.dumps(win("host_fixture"))})
        run("windows-default-room-aliases", [sys.executable, str(ROOT / "client/tests/room_alias_test.py")], {
            "SST_ROOM_HOST_COMMAND": json.dumps(win("host_fixture"))})
        with tempfile.TemporaryDirectory(prefix="backup-", dir=out) as work:
            run("windows-backup", win("backup_portable_test"), cwd=work)
        # SST's files through the wide Windows calls, in Cyrillic, Japanese and emoji folders.
        with tempfile.TemporaryDirectory(prefix="path-", dir=out) as work:
            run("windows-path", win("path_test") + ["."], cwd=work)
        clients = [[str(native / "four_player")], win("four_player")] * 2
        for name, host in [("windows", win("host_fixture")), ("linux", [str(native / "host_fixture")])]:
            run(name + "-host-mixed", [sys.executable, str(ROOT / "client/tests/host_e2e.py")], {
                "SST_TEST_HOST_COMMAND": json.dumps(host), "SST_TEST_CLIENT_COMMANDS": json.dumps(clients)})
        udp_clients = [[str(native / "udp_fixture")], win("udp_fixture")] * 2
        for name, host in [("windows", win("host_fixture")), ("linux", [str(native / "host_fixture")])]:
            run(name + "-udp-mixed", [sys.executable, str(ROOT / "client/tests/udp_e2e.py")], {
                "SST_TEST_HOST_COMMAND": json.dumps(host), "SST_UDP_CLIENT_COMMANDS": json.dumps(udp_clients),
                "SST_UDP_RESULTS": str(out / (name + "-udp-results"))})
        run("windows-udp-wire", [sys.executable, str(ROOT / "client/tests/udp_wire_test.py")], {
            "SST_TEST_HOST_COMMAND": json.dumps(win("host_fixture"))})
        for test in ["client", "fallback"]:
            run("windows-udp-" + test, [sys.executable, str(ROOT / f"client/tests/udp_{test}_test.py")], {
                "SST_TEST_HOST_COMMAND": json.dumps(win("host_fixture")),
                "SST_UDP_CLIENT_COMMAND": json.dumps(win("udp_fixture"))})
        # Includes the checker's refused, silent-host (handshake timeout) and connect-timeout cases.
        run("windows-udp-checker", [sys.executable, str(ROOT / "client/tests/udp_checker_test.py")], {
            "SST_TEST_HOST_COMMAND": json.dumps(win("host_fixture")),
            "SST_CHECKER_COMMAND": json.dumps(win("sst-network-check"))})
        code = "const {server}=require(" + json.dumps(str(ROOT / "server/relay.js")) + ").createRelay();server.listen(0,'127.0.0.1',()=>console.log(server.address().port))"
        node = subprocess.Popen(["node", "-e", code], stdout=subprocess.PIPE, text=True)
        peers = []
        try:
            if not select.select([node.stdout], [], [], 30)[0]:
                raise RuntimeError("relay did not report its port")
            port = int(node.stdout.readline())
            for name, peer, prefix in [("Linux", "Windows", [str(native / "net_e2e")]),
                                       ("Windows", "Linux", win("net_e2e"))]:
                log = (out / ("relay-client-" + name + ".log")).open("w")
                process = subprocess.Popen(prefix + [str(port), name, peer], cwd=ROOT, env=env, stdout=log,
                                           stderr=subprocess.STDOUT)
                peers.append((process, log))
            for process, _ in peers:
                if process.wait(timeout=args.timeout):
                    raise RuntimeError("mixed Linux/Windows relay clients failed; see relay-client-*.log")
            summary.append("relay-mixed-clients")
            print("relay-mixed-clients PASS", flush=True)
            run("windows-checker-success", win("sst-network-check") + [f"127.0.0.1:{port}"],
                expect_text="PASS: host accepted")
            run("linux-checker-success", [str(native / "network_check"), f"127.0.0.1:{port}"],
                expect_text="PASS: host accepted")
        finally:
            for process, log in peers:
                if process.poll() is None:
                    process.kill()
                    process.wait(timeout=10)
                log.close()
            node.terminate()
            node.wait(timeout=10)
        # The relay is gone, so the same port now refuses: exercises the WSAECONNREFUSED mapping.
        run("windows-checker-refused", win("sst-network-check") + [f"127.0.0.1:{port}"], expected=1,
            expect_text="Connection refused")
        write_summary()
    except BaseException as error:
        write_summary(str(error))
        raise
    finally:
        # This prefix belongs only to these tests. Other Wine applications use their own server.
        if args.wineserver:
            try:
                subprocess.run([args.wineserver, "-k"], env=env, timeout=30, check=False)
            except (OSError, subprocess.TimeoutExpired) as error:
                print("wineserver -k:", error, file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
