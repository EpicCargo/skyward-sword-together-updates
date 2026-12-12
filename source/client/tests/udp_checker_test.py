"""Check optional UDP diagnostics and ordinary TCP success without game files."""
import json
import os
import socket
import subprocess
import threading

from udp_e2e import Process, ROOT


RELAY_FIXTURE = ["node", str(ROOT / "client/tests/relay_fixture.js")]


def main():
    host_command = json.loads(os.environ.get("SST_TEST_HOST_COMMAND", "null")) or [str(ROOT / "client/build/host_fixture")]
    relay_command = json.loads(os.environ.get("SST_TEST_RELAY_COMMAND", "null")) or RELAY_FIXTURE
    checker = json.loads(os.environ.get("SST_CHECKER_COMMAND", "null")) or [str(ROOT / "client/build/network_check")]
    # The Node relay offers the same optional UDP movement path as the built-in host. It cannot
    # reject a wrong Room (any name opens a room), so only the host gets the wrong-room check.
    for name, command, rejects_room in [("host", host_command, True), ("relay", relay_command, False)]:
        check_backend(name, command, checker, rejects_room)
    refused(checker)
    print("UDP checker PASS: UDP works / not offered / blocked (built-in host and Node relay), refused and wrong room reported specifically")


def check_backend(name, command, checker, rejects_room):
    for blocked in [False, True]:
        # A free UDP port may still be occupied by a TCP connection or TIME_WAIT.
        for attempt in range(100):
            blocker = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            blocker.bind(("0.0.0.0", 0))
            port = blocker.getsockname()[1]
            with socket.socket() as tcp:
                try:
                    tcp.bind(("0.0.0.0", port))
                except OSError:
                    blocker.close()
                    continue
            break
        else:
            raise AssertionError("No free TCP/UDP test port")
        if not blocked:
            blocker.close()
        host = Process(command+[str(port)])
        try:
            assert int(host.line()) == port, name
            result = subprocess.run(checker+[f"127.0.0.1:{port}","coop","team","--udp"],
                                    capture_output=True,text=True,timeout=15)
            assert result.returncode == 0 and "PASS: host accepted" in result.stdout, (name, result)
            assert ("UDP unavailable" if blocked else "UDP PASS") in result.stdout, (name, result)
            if blocked:
                assert "offered no UDP" in result.stdout, (name, result)
            assert f"Host needs: TCP {port} (required) and UDP {port} (optional)" in result.stdout, (name, result)
            if not blocked:
                udp_blocked_by_nat(checker, port)
                if rejects_room:
                    wrong_room(checker, port)
        finally:
            host.close()
            blocker.close()
    print(f"UDP checker {name}: UDP PASS when bound, 'offered no UDP' when its UDP port is busy, blocked behind a TCP-only forward")


def udp_blocked_by_nat(checker, host_port):
    """TCP reaches the host through a forwarder, UDP to the same address is silently dropped:
    the host offers UDP but never hears a probe, like a router with only TCP forwarded."""
    for attempt in range(20):  # the free TCP port's UDP twin may be held by another check
        listener = socket.socket()
        listener.bind(("127.0.0.1", 0))
        port = listener.getsockname()[1]
        sink = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            sink.bind(("127.0.0.1", port))  # swallow probes (no ICMP refusal), never answer
            break
        except OSError:
            sink.close()
            listener.close()
            if attempt == 19:
                raise
    listener.listen(4)
    stop = threading.Event()
    def pipe(a, b):
        try:
            while not stop.is_set():
                data = a.recv(65536)
                if not data:
                    break
                b.sendall(data)
        except OSError:
            pass
        finally:
            for s in (a, b):
                try:
                    s.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass
    def serve():
        while not stop.is_set():
            try:
                client, _ = listener.accept()
            except OSError:
                return
            upstream = socket.create_connection(("127.0.0.1", host_port))
            threading.Thread(target=pipe, args=(client, upstream), daemon=True).start()
            threading.Thread(target=pipe, args=(upstream, client), daemon=True).start()
    threading.Thread(target=serve, daemon=True).start()
    try:
        result = subprocess.run(checker+[f"127.0.0.1:{port}","coop","team","--udp"],
                                capture_output=True,text=True,timeout=20)
        assert result.returncode == 0 and "PASS: host accepted" in result.stdout, result
        assert "UDP unavailable: UDP is blocked" in result.stdout, result
        assert "forward UDP on the same port as TCP" in result.stdout, result
    finally:
        stop.set()
        listener.close()
        sink.close()


def wrong_room(checker, port):
    result = subprocess.run(checker+[f"127.0.0.1:{port}","Coop","team"], capture_output=True,text=True,timeout=15)
    assert result.returncode == 1, result
    assert "FAIL: Room does not match the host" in result.stderr, result
    assert "Hint: The host rejected the join" in result.stderr, result


def refused(checker):
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]  # bound, never listening: connect is refused
        result = subprocess.run(checker+[f"127.0.0.1:{port}"], capture_output=True,text=True,timeout=15)
    assert result.returncode == 1, result
    assert "Connection refused" in result.stderr and "Hint: The TCP connection was refused" in result.stderr, result


if __name__ == "__main__":
    main()
