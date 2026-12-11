"""Version mismatch between friends: the launcher names which side must update. Loopback only."""
import os
from pathlib import Path
import re
import shutil
import struct
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "launcher"))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import sst_online_transport as transport
import test_online_e2e as e2e

PROTO = int(re.search(r"^#define SST_PROTO (\d+)$", (ROOT / "client/src/sst_net.h").read_text(), re.M)[1])


def error_frame(text):
    body = bytes((len(text),)) + text.encode()
    return struct.pack("<IB", len(body) + 1, 5) + body


class Notices(unittest.TestCase):
    def test_guest_is_told_who_updates(self):
        newer = transport.mismatch_notice("Update the mod: protocol mismatch (you 46, host 47)", "guest")
        self.assertIn("Your friend is on a newer SST version (protocol 47; yours is 46)", newer)
        self.assertIn("Update SST from the launcher", newer)
        older = transport.mismatch_notice("Update the mod: protocol mismatch (you 48, host 47)", "guest")
        self.assertIn("Your friend is on an older SST version", older)
        self.assertIn("Ask them to click Update & Play", older)

    def test_host_is_told_who_updates(self):
        self.assertIn("They need to click Update & Play",
                      transport.mismatch_notice("Update the mod: protocol mismatch (you 46, host 47)", "host"))
        self.assertIn("Update SST: close the game, Leave room, click Update & Play",
                      transport.mismatch_notice("Update the mod: protocol mismatch (you 48, host 47)", "host"))

    def test_legacy_and_unrelated_reasons(self):
        self.assertIn("different SST version", transport.mismatch_notice("protocol mismatch", "guest"))
        self.assertIn("SST server is on a newer version",
                      transport.mismatch_notice("Update the mod: protocol mismatch (you 46, relay 47)", "guest"))
        self.assertEqual(transport.mismatch_notice("Session full", "guest"), "")
        # Peer text is never echoed: only parsed integers appear.
        text = transport.mismatch_notice("protocol mismatch (you 1, host 2) <script>", "guest")
        self.assertNotIn("<script>", text)

    def test_first_frame_reader_accepts_any_split(self):
        frame = error_frame("Update the mod: protocol mismatch (you 46, host 47)") + b"\x00" * 7
        for step in (1, 3, len(frame)):
            sniffer = transport._FirstFrame(); found = None
            for i in range(0, len(frame), step):
                result = sniffer.feed(frame[i:i + step])
                if result is not None:
                    found = result
            self.assertEqual(found, "Update the mod: protocol mismatch (you 46, host 47)")
        welcome = transport._FirstFrame()
        self.assertEqual(welcome.feed(struct.pack("<IB", 3, 2) + b"\x01\x00"), "")
        self.assertTrue(welcome.done)

    def test_status_message_and_good_join_clears(self):
        tunnel = transport.GuestTunnel("http://127.0.0.1", "ABC234")
        sniffer = transport._FirstFrame()
        tunnel._first_frame(sniffer, error_frame("Update the mod: protocol mismatch (you 46, host 47)"), "guest")
        self.assertIn("newer SST version", tunnel.status()["message"])
        tunnel._first_frame(transport._FirstFrame(), struct.pack("<IB", 3, 2) + b"\x01\x00", "guest")
        self.assertEqual(tunnel.status()["message"], "Not started")


@unittest.skipUnless(shutil.which("node") and e2e.HELPER.is_file(),
                     "Requires Node and the parent-built native session host")
class ActualHostMismatch(e2e.ActualWorkerTests):
    def test_older_guest_sees_update_advice_and_host_is_told(self):
        node, ready = self.child([shutil.which("node"), str(ROOT / "scripts/rooms-dev-server.mjs")])
        room = transport.create_room(ready["url"])
        native, backend = self.child([str(e2e.HELPER), "--room", room["code"], "--port", "0", "--bind", "127.0.0.1"])
        host = transport.HostTunnel(ready["url"], room["code"], room["host_token"], backend["port"]).start()
        self.addCleanup(host.close)
        guest = transport.GuestTunnel(ready["url"], room["code"]).start(); self.addCleanup(guest.close)
        sock = e2e.socket.create_connection(guest.address(), timeout=3); self.addCleanup(sock.close)
        body = struct.pack("<H", PROTO - 1) + e2e.string("Old guest") + e2e.string(room["code"]) + e2e.string("") + os.urandom(16)
        sock.sendall(struct.pack("<IB", len(body) + 1, 1) + body)
        # The game still receives the complete native ERROR frame, byte for byte.
        length, = struct.unpack("<I", e2e.exact(sock, 4))
        frame = e2e.exact(sock, length)
        self.assertEqual(frame[0], 5)
        self.assertEqual(frame[2:2 + frame[1]].decode(), f"Update the mod: protocol mismatch (you {PROTO - 1}, host {PROTO})")
        self.assertTrue(e2e.wait_for(lambda: "newer SST version" in guest.status()["message"]))
        self.assertIn(f"protocol {PROTO}; yours is {PROTO - 1}", guest.status()["message"])
        self.assertTrue(e2e.wait_for(lambda: "older SST version" in host.status()["message"]))
        self.assertIn("They need to click Update & Play", host.status()["message"])

        # A friend on the right version joins next: the old notice is cleared.
        sock.close()
        fresh = transport.GuestTunnel(ready["url"], room["code"]).start(); self.addCleanup(fresh.close)
        peer = e2e.Peer(fresh.address(), room["code"], "Current guest"); self.addCleanup(peer.close)
        self.assertTrue(e2e.wait_for(lambda: host.status()["message"] == "Room relay connected"))
        self.assertEqual(fresh.status()["message"], "Room relay connected")

    def test_launcher_session_snapshot_keeps_the_advice(self):
        import tempfile
        node, ready = self.child([shutil.which("node"), str(ROOT / "scripts/rooms-dev-server.mjs")])
        with tempfile.TemporaryDirectory(prefix="sst-mismatch-") as temporary:
            host = e2e.online.OnlineSession(ready["url"], helper=e2e.HELPER, lease=Path(temporary) / "host.lease")
            self.addCleanup(host.close); host.host()
            guest = e2e.online.OnlineSession(ready["url"], lease=Path(temporary) / "guest.lease")
            self.addCleanup(guest.close); guest.join(host.code)
            sock = e2e.socket.create_connection(guest.tunnel.address(), timeout=3); self.addCleanup(sock.close)
            body = struct.pack("<H", PROTO + 1) + e2e.string("New guest") + e2e.string(host.code) + e2e.string("") + os.urandom(16)
            sock.sendall(struct.pack("<IB", len(body) + 1, 1) + body)
            length, = struct.unpack("<I", e2e.exact(sock, 4)); self.assertEqual(e2e.exact(sock, length)[0], 5)
            sock.close()  # the game gives up after a version refusal
            self.assertTrue(e2e.wait_for(lambda: "older SST version" in guest.snapshot()["message"], 5))
            self.assertIn("Ask them to click Update & Play", guest.snapshot()["message"])
            self.assertTrue(e2e.wait_for(lambda: "newer SST version" in host.snapshot()["message"], 5))
            self.assertIn("Update SST: close the game, Leave room", host.snapshot()["message"])


# Only the mismatch tests run here; the inherited suite runs in test_online_e2e.
for _name in [n for n in dir(e2e.ActualWorkerTests) if n.startswith("test_")]:
    setattr(ActualHostMismatch, _name, None)

if __name__ == "__main__":
    unittest.main()
