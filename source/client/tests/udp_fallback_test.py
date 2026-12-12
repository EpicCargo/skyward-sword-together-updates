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


def blocked_port():
    """A port whose UDP side we hold while its TCP side is free right now (a busy machine's outgoing
    connections can own the TCP number of a random UDP port)."""
    for _ in range(200):
        blocker = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        blocker.bind(("0.0.0.0", 0))
        port = blocker.getsockname()[1]
        probe = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            probe.bind(("127.0.0.1", port))
            return blocker, port
        except OSError:
            blocker.close()
        finally:
            probe.close()
    raise AssertionError("no port with a free TCP side")


def fallback(name, host_command):
    client_command = json.loads(os.environ.get("SST_UDP_CLIENT_COMMAND", "null")) or [str(ROOT / "client/build/udp_fixture")]
    for attempt in range(5):  # the TCP side can still be taken between the probe and the host's listen
        blocker, port = blocked_port()
        host = Process(host_command+[str(port)])
        try:
            started = int(host.line()) == port
        except AssertionError as error:
            if "in use" not in str(error) and "EADDRINUSE" not in str(error):
                raise
            started = False
        if started:
            break
        try: host.close()
        except AssertionError: pass
        blocker.close()
    else:
        raise AssertionError("host could not bind a TCP port next to a held UDP port")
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
