"""Occupied UDP port must leave ordinary TCP hosting fully functional."""
import json
import os
import socket

from udp_e2e import Process, ROOT, wait_for


def main():
    host_command = json.loads(os.environ.get("SST_TEST_HOST_COMMAND", "null")) or [str(ROOT / "client/build/host_fixture")]
    relay_command = json.loads(os.environ.get("SST_TEST_RELAY_COMMAND", "null")) or [
        "node", str(ROOT / "client/tests/relay_fixture.js")]
    for name, command in [("host", host_command), ("relay", relay_command)]:
        fallback(name, command)


def start_blocked_host(host_command):
    """Occupy a free UDP port and start the host on the same number. A free UDP port says nothing
    about TCP (another check's connection may hold that number), so retry when the host cannot
    start; a host that never starts still fails with its own error."""
    for attempt in range(5):
        blocker = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        blocker.bind(("0.0.0.0", 0))
        port = blocker.getsockname()[1]
        host = Process(host_command+[str(port)])
        line = host.lines.get(timeout=10)
        if line is not None:
            assert int(line) == port, (line, port)
            return blocker, host, port
        host.p.wait()
        host.error_reader.join(timeout=2)
        blocker.close()
    raise AssertionError(("host did not start", host.p.returncode, host.errors))


def fallback(name, host_command):
    client_command = json.loads(os.environ.get("SST_UDP_CLIENT_COMMAND", "null")) or [str(ROOT / "client/build/udp_fixture")]
    blocker, host, port = start_blocked_host(host_command)
    peers = []
    try:
        for i in range(2):
            peer = Process(client_command+[str(port), "1", f"Fallback {i}"])
            peers.append(peer)
            assert peer.line() == "ready"
        wait_for(peers, lambda s: all(x["online"] and not x["available"] and not x["udp"] and x["tick"] > 5 for x in s))
        peers[0].command("flag 1")
        peers[0].command("reward")
        # Either peer may hold the enemies (the first to pose claims them, then keeps them: see the
        # "MOTION incumbency" scenario in relay_parity_test.js); the other must receive its movement.
        wait_for(peers, lambda s: s[1]["flag"] == 1 and s[1]["rewards"] == 1 and any(x["motions"] > 0 for x in s))
        print(f"UDP fallback PASS ({name}): occupied UDP port, TCP movement/enemies/progress/rewards with UDP enabled at clients")
    finally:
        for peer in reversed(peers):
            peer.close()
        host.close()
        blocker.close()


if __name__ == "__main__":
    main()
