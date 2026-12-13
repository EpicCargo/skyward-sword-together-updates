"""Room-code path: clear refusals for wrong/expired/full codes, before the game launches.

Loopback only. Unit cases use tiny local sockets; fixture cases run the ACTUAL
Worker through scripts/rooms-dev-server.mjs and the native session host.
"""
import http.server
import json
import os
import re
import shutil
import socket
import struct
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "launcher"))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import sst_online as online
import sst_online_transport as transport
import test_online_e2e as e2e
from test_online_e2e import HELPER, Peer, string, wait_for


class RefusingServer:
    """Answers every connection with one canned HTTP response, then closes."""
    def __init__(self, response):
        self.response = response
        self.listener = socket.socket(); self.listener.bind(("127.0.0.1", 0)); self.listener.listen(4)
        self.requests = []
        self.thread = threading.Thread(target=self.serve, daemon=True); self.thread.start()

    @property
    def url(self):
        return "http://127.0.0.1:%d" % self.listener.getsockname()[1]

    def serve(self):
        while True:
            try:
                conn, _ = self.listener.accept()
            except OSError:
                return
            with conn:
                conn.settimeout(2)
                data = b""
                try:
                    while b"\r\n\r\n" not in data:
                        chunk = conn.recv(4096)
                        if not chunk:
                            break
                        data += chunk
                    self.requests.append(data)
                    conn.sendall(self.response)
                except OSError:
                    pass

    def close(self):
        self.listener.close()


def refusal(status, body, chunked=False):
    if chunked:
        payload = b"%x\r\n%s\r\n0\r\n\r\n" % (len(body), body)
        head = "HTTP/1.1 %d Refused\r\nTransfer-Encoding: chunked\r\nContent-Type: application/json\r\n\r\n" % status
    else:
        payload = body
        head = "HTTP/1.1 %d Refused\r\nContent-Length: %d\r\nContent-Type: application/json\r\n\r\n" % (status, len(body))
    return head.encode("ascii") + payload


class HandshakeRefusals(unittest.TestCase):
    def refused(self, response):
        server = RefusingServer(response); self.addCleanup(server.close)
        with self.assertRaises(transport.TransportError) as caught:
            transport.probe_room(server.url, "ABC234", timeout=2)
        self.assertTrue(server.requests[0].startswith(b"GET /r/ABC234/join HTTP/1.1\r\n"))
        return caught.exception

    def test_stable_worker_codes_become_fixed_messages(self):
        for status, code in [(404, "room_not_found"), (410, "room_gone"), (409, "room_full"),
                             (409, "host_not_connected"), (429, "connect_rate_limited"), (503, "rooms_disabled")]:
            for chunked in (False, True):
                with self.subTest(code=code, chunked=chunked):
                    error = self.refused(refusal(status, json.dumps({"error": code}).encode(), chunked))
                    self.assertEqual(error.reason, code)
                    self.assertEqual(str(error), transport.ROOM_ERRORS[code])

    def test_wrong_and_expired_codes_read_differently_from_a_full_room(self):
        missing = self.refused(refusal(404, b'{"error":"room_not_found"}'))
        gone = self.refused(refusal(410, b'{"error":"room_gone"}'))
        full = self.refused(refusal(409, b'{"error":"room_full"}'))
        self.assertIn("Check it with the host", str(missing)); self.assertIn("6 hours", str(missing))
        self.assertIn("create a new room", str(gone)); self.assertIn("full", str(full))

    def test_status_only_fallback_and_untrusted_text_is_never_echoed(self):
        self.assertEqual(self.refused(refusal(410, b"")).reason, "room_gone")
        self.assertEqual(self.refused(refusal(404, b"<html>nope</html>")).reason, "room_not_found")
        hostile = self.refused(refusal(409, b'{"error":"you_have_been_hacked","message":"<script>x</script>"}'))
        self.assertEqual(hostile.reason, "")
        self.assertEqual(str(hostile), "Room unavailable, full, expired, or credentials refused")
        self.assertNotIn("script", str(hostile)); self.assertNotIn("hacked", str(hostile))

    def test_unknown_path_means_wrong_service_setting(self):
        error = self.refused(refusal(404, b'{"error":"not_found"}'))
        self.assertEqual(error.reason, "not_found"); self.assertIn("setting", str(error))

    def test_close_reason_is_recorded_for_expired_rooms(self):
        reason = b"Room expired"
        wire = bytes((0x88, 2 + len(reason))) + struct.pack("!H", 1001) + reason
        a, b = socket.socketpair(); self.addCleanup(a.close); self.addCleanup(b.close)
        ws = transport.WebSocket(a, wire)
        self.assertIsNone(ws.recv())
        self.assertEqual(ws.close_reason, "Room expired")
        self.assertIn("6 hours", transport.CLOSE_REASONS[ws.close_reason])

    def closed(self, code, reason=b""):
        wire = bytes((0x88, 2 + len(reason))) + struct.pack("!H", code) + reason
        a, b = socket.socketpair(); self.addCleanup(a.close); self.addCleanup(b.close)
        ws = transport.WebSocket(a, wire)
        self.assertIsNone(ws.recv())
        return ws

    def test_every_worker_close_reason_has_player_text(self):
        source = (ROOT / "server/rooms/worker.mjs").read_text()
        reasons = set(re.findall(r'\b(?:stop|disconnect)\(\w+, \d+, "([^"]+)"\)', source))
        reasons |= set(re.findall(r'\brevoke\("([^"]+)"\)', source))
        self.assertIn("Guest backpressure", reasons); self.assertIn("Host backpressure", reasons)
        reasons.discard("Peer disconnected")  # sent only to a socket that is already closing
        self.assertEqual(sorted(reasons - set(transport.CLOSE_REASONS)), [])

    def test_backpressure_closes_are_actionable_not_generic(self):
        guest = self.closed(1013, b"Guest backpressure")
        self.assertEqual(guest.close_code, 1013)
        message = transport.close_message(guest, "Online room disconnected")
        self.assertIn("internet connection", message); self.assertIn("rejoin", message)
        host = self.closed(1001, b"Host backpressure")
        self.assertIn("host", transport.close_message(host, "Online room disconnected"))
        # The host's own socket closes with a reason only when its room is gone: the host is told
        # to create a new room, never to rejoin or to ask the host.
        told = transport.close_message(host, "Room relay disconnected", guest=False)
        self.assertIn("internet connection", told); self.assertIn("reate a new room", told)

    def test_host_socket_close_texts_address_the_host(self):
        for reason in transport.CLOSE_REASONS:
            told = transport.close_message(self.closed(1001, reason.encode()), "Room relay disconnected", guest=False)
            self.assertNotEqual(told, "Room relay disconnected", reason)
            self.assertIn("reate a new room", told, reason)
            self.assertNotIn("Ask the host", told, reason); self.assertNotIn("ejoin", told, reason)
            self.assertNotIn("dropped you", told, reason)

    def test_reasonless_host_channel_close_uses_its_code_for_guests_only(self):
        busy = self.closed(1013)
        self.assertEqual(transport.close_message(busy, "Online room disconnected"), transport.CLOSE_CODES[1013])
        self.assertEqual(transport.close_message(busy, "Room relay disconnected", guest=False), "Room relay disconnected")
        refused = self.closed(1011)
        self.assertIn("game connection", transport.close_message(refused, "Online room disconnected"))
        # Unknown host-chosen text is never displayed; the code or the default stands in.
        hostile = self.closed(1000, b"<script>x</script>")
        self.assertEqual(transport.close_message(hostile, "Online room disconnected"), "Online room disconnected")


class CreateRoomRefusals(unittest.TestCase):
    def serve(self, status, body):
        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass
            def do_POST(self):
                raw = body if isinstance(body, bytes) else json.dumps(body).encode()
                self.send_response(status); self.send_header("Content-Length", str(len(raw)))
                self.send_header("Content-Type", "application/json"); self.end_headers(); self.wfile.write(raw)
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.addCleanup(server.server_close); self.addCleanup(server.shutdown)
        return "http://127.0.0.1:%d" % server.server_address[1]

    def test_rate_limit_and_disabled_service_are_explained(self):
        with self.assertRaises(transport.TransportError) as caught:
            transport.create_room(self.serve(429, {"error": "create_rate_limited"}))
        self.assertEqual(caught.exception.reason, "create_rate_limited")
        self.assertIn("Wait a minute", str(caught.exception))
        with self.assertRaises(transport.TransportError) as caught:
            transport.create_room(self.serve(429, b""))
        self.assertEqual(caught.exception.reason, "create_rate_limited")
        with self.assertRaises(transport.TransportError) as caught:
            transport.create_room(self.serve(503, {"error": "rooms_disabled"}))
        self.assertEqual(str(caught.exception), transport.ROOM_ERRORS["rooms_disabled"])
        # A bare 404/410 on creation is a wrong service address, never a guest's "no room" text.
        with self.assertRaises(transport.TransportError) as caught:
            transport.create_room(self.serve(404, b""))
        self.assertEqual(caught.exception.reason, "not_found"); self.assertIn("setting", str(caught.exception))
        with self.assertRaises(transport.TransportError) as caught:
            transport.create_room(self.serve(410, b"<html></html>"))
        self.assertEqual(str(caught.exception), "Room creation was refused")

    def test_room_version_mismatch_asks_for_an_update(self):
        good = {"version": 2, "code": "ABC234", "host_token": "a" * 64, "max_guests": 3,
                "max_data_bytes": 32768, "credit_ack": True, "envelope_bytes": 8}
        with self.assertRaises(transport.TransportError) as caught:
            transport.create_room(self.serve(201, good))
        self.assertEqual(caught.exception.reason, "version_mismatch")
        self.assertIn("Update SST", str(caught.exception))
        self.assertNotIn("a" * 64, str(caught.exception))
        with self.assertRaises(transport.TransportError):
            transport.create_room(self.serve(201, b"[1,2,3]"))


class Tunnel:
    def __init__(self, *args, **kwargs):
        self.closed = False
    def start(self):
        return self
    def address(self):
        return ("127.0.0.1", 34567)
    def status(self):
        return {"state": "listening", "message": "Local game bridge ready", "connections": 0}
    def close(self):
        self.closed = True


class JoinCodeEntry(unittest.TestCase):
    def test_typed_code_is_normalised_and_probed_before_the_bridge(self):
        calls = []
        with mock.patch.object(online, "probe_room", side_effect=lambda *a, **k: calls.append(a[1])), \
             mock.patch.object(online, "GuestTunnel", Tunnel):
            for typed in (" abc-234 ", "abc 234", "ABC234\n"):
                session = online.OnlineSession("https://example.invalid")
                session.join(typed); self.assertEqual(session.code, "ABC234"); session.close()
        self.assertEqual(calls, ["ABC234"] * 3)

    def test_codes_typed_or_pasted_with_unicode_lookalikes_still_join(self):
        # Full-width IME input, no-break spaces, zero-width characters and typographic
        # dashes from chat apps are the same code; the error must not blame the alphabet.
        calls = []
        with mock.patch.object(online, "probe_room", side_effect=lambda *a, **k: calls.append(a[1])), \
             mock.patch.object(online, "GuestTunnel", Tunnel):
            for typed in ("\uff41\uff42\uff43\uff12\uff13\uff14", "ABC\u3000234", "ABC\u00a0234", "ABC\u200b234",
                          "\ufeffABC234", "ABC\u2013234", "ABC\u2010234", "ABC\u2212234", "ABC\u2011234"):
                with self.subTest(typed=typed):
                    session = online.OnlineSession("https://example.invalid")
                    session.join(typed); self.assertEqual(session.code, "ABC234"); session.close()
        self.assertEqual(len(calls), 9)
        self.assertEqual(online.normalize_code("ABC\u2013234"), "ABC234")
        self.assertEqual(online.normalize_code(None), "")

    def test_malformed_codes_explain_the_alphabet_without_network(self):
        with mock.patch.object(online, "probe_room") as probe, mock.patch.object(online, "GuestTunnel") as tunnel:
            for typed, text in [("ABC10O", "never 0, 1, I or O"), ("ABCI23", "never 0, 1, I or O"),
                                ("ABC23", "6-character"), ("ABC2345", "6-character"), ("", "6-character"),
                                ("ABC23!", "never 0"), ("\uff21\uff22\uff23\uff11\uff12\uff13", "never 0, 1, I or O"),
                                ("ABC\u200b23", "6-character")]:
                with self.subTest(typed=typed):
                    with self.assertRaisesRegex(online.TransportError, re.escape(text)):
                        online.OnlineSession("https://example.invalid").join(typed)
            probe.assert_not_called(); tunnel.assert_not_called()

    def test_refused_probe_starts_no_bridge_and_leaves_no_lease(self):
        refused = transport.TransportError(transport.ROOM_ERRORS["room_gone"], reason="room_gone")
        with tempfile.TemporaryDirectory() as temp, mock.patch.object(online, "probe_room", side_effect=refused), \
                mock.patch.object(online, "GuestTunnel") as tunnel:
            session = online.OnlineSession("https://example.invalid", lease=Path(temp) / "guest.lease")
            with self.assertRaises(online.TransportError) as caught:
                session.join("ABC234")
            self.assertEqual(str(caught.exception), transport.ROOM_ERRORS["room_gone"])
            tunnel.assert_not_called(); self.assertFalse((Path(temp) / "guest.lease").exists())
            self.assertEqual(session.environment(), {})

    def test_monitor_keeps_the_transports_specific_failure(self):
        session = online.OnlineSession("https://example.invalid")
        session.tunnel = mock.Mock(); session.code = "ABC234"; session.role = "guest"
        session.tunnel.status.return_value = {"state": "error", "message": transport.ROOM_ERRORS["room_full"]}
        session._start_monitor(); session._monitor.join(3)
        snapshot = session.snapshot()
        self.assertEqual(snapshot["state"], "error"); self.assertEqual(snapshot["message"], transport.ROOM_ERRORS["room_full"])

    def test_protocol_constant_matches_native_and_relay(self):
        native = int(re.search(r"^#define SST_PROTO (\d+)$", (ROOT / "client/src/sst_net.h").read_text(), re.M)[1])
        relay = int(re.search(r"^const PROTO = (\d+);", (ROOT / "server/relay.js").read_text(), re.M)[1])
        self.assertEqual(online.SST_PROTO, native); self.assertEqual(relay, native)


@unittest.skipUnless(shutil.which("node") and HELPER.is_file(),
                     "Requires Node and the parent-built asset-free native session host")
class ActualWorkerRoomCodes(unittest.TestCase):
    child = e2e.ActualWorkerTests.child

    def hosted(self, temporary):
        node, ready = self.child([shutil.which("node"), str(ROOT / "scripts/rooms-dev-server.mjs")])
        host = online.OnlineSession(ready["url"], helper=HELPER, lease=Path(temporary) / "host.lease")
        self.addCleanup(host.close); host.host()
        creator = Peer(host.tunnel.address(), host.code, "Room-code creator")
        self.addCleanup(creator.close); creator.scene(); creator.pose()
        return ready["url"], host, creator

    def test_unknown_code_is_refused_before_any_bridge_or_game_launch(self):
        with tempfile.TemporaryDirectory(prefix="sst-room-codes-") as temporary:
            url, host, _ = self.hosted(temporary)
            wrong = "ABC234" if host.code != "ABC234" else "ABC235"
            guest = online.OnlineSession(url, lease=Path(temporary) / "guest.lease")
            with self.assertRaises(online.TransportError) as caught:
                guest.join(wrong)
            self.assertEqual(caught.exception.reason, "room_not_found")
            self.assertEqual(str(caught.exception), transport.ROOM_ERRORS["room_not_found"])
            self.assertIsNone(guest.tunnel); self.assertEqual(guest.environment(), {})
            self.assertFalse((Path(temporary) / "guest.lease").exists())

    def test_probe_leaves_no_host_channel_and_the_real_join_still_plays(self):
        with tempfile.TemporaryDirectory(prefix="sst-room-codes-") as temporary:
            url, host, creator = self.hosted(temporary)
            for _ in range(3):
                transport.probe_room(url, host.code)
            self.assertTrue(wait_for(lambda: host.tunnel.status()["connections"] == 0))
            guest = online.OnlineSession(url, lease=Path(temporary) / "guest.lease")
            self.addCleanup(guest.close); guest.join(host.code.lower())
            peer = Peer(guest.tunnel.address(), host.code, "Room-code guest")
            self.addCleanup(peer.close); peer.scene(); peer.pose()
            creator.until(0x11, lambda body: body[:2] == struct.pack("<H", peer.id))
            self.assertEqual(host.tunnel.status()["connections"], 1)

    def test_joined_session_survives_a_session_full_refusal(self):
        """The game retries "Session full"; the launcher session must still be there when a seat frees."""
        with tempfile.TemporaryDirectory(prefix="sst-room-codes-") as temporary:
            url, host, _ = self.hosted(temporary)
            late = online.OnlineSession(url, lease=Path(temporary) / "late.lease")
            self.addCleanup(late.close); late.join(host.code)  # joined while the room had a seat
            guests = []
            for index in range(3):
                bridge = transport.GuestTunnel(url, host.code).start(); self.addCleanup(bridge.close)
                peer = Peer(bridge.address(), host.code, "Guest %d" % index); self.addCleanup(peer.close)
                guests.append((bridge, peer))
            sock = socket.create_connection(late.tunnel.address(), timeout=5); self.addCleanup(sock.close)
            body = struct.pack("<H", online.SST_PROTO) + string("Late") + string(host.code) + string("") + os.urandom(16)
            sock.sendall(struct.pack("<IB", len(body) + 1, 1) + body)
            data = b""
            while True:
                try:
                    chunk = sock.recv(4096)
                except OSError:
                    break
                if not chunk:
                    break
                data += chunk
            self.assertTrue(data[6:6 + data[5]].startswith(b"Session full"), data)
            sock.close()
            time.sleep(0.6)  # several lifecycle polls
            self.assertIsNotNone(late.tunnel, "the refusal ended the online session")
            self.assertNotIn(late.tunnel.status()["state"], ("error", "closed", "failed"))
            guests[0][1].close(); guests[0][0].close()
            def seated():
                try:
                    peer = Peer(late.tunnel.address(), host.code, "Late"); self.addCleanup(peer.close); return True
                except Exception:
                    return False
            self.assertTrue(wait_for(seated, 5), "the retry after a seat freed did not join")

    def test_full_and_closed_rooms_are_named_for_the_guest(self):
        with tempfile.TemporaryDirectory(prefix="sst-room-codes-") as temporary:
            url, host, _ = self.hosted(temporary)
            guests = []
            for index in range(3):
                bridge = transport.GuestTunnel(url, host.code).start(); self.addCleanup(bridge.close)
                peer = Peer(bridge.address(), host.code, "Guest %d" % index); self.addCleanup(peer.close)
                guests.append((bridge, peer))
            fourth = online.OnlineSession(url)
            with self.assertRaises(online.TransportError) as caught:
                fourth.join(host.code)
            self.assertEqual(caught.exception.reason, "room_full")
            # A bridge that is already running when the room fills (a reconnect racing the
            # worker's stale socket, or a fifth player) hands the game the host's retryable
            # "Session full" rejection instead of a bare close.
            bridge = transport.GuestTunnel(url, host.code).start(); self.addCleanup(bridge.close)
            sock = socket.create_connection(bridge.address(), timeout=5); self.addCleanup(sock.close)
            body = struct.pack("<H", online.SST_PROTO) + string("Fifth") + string(host.code) + string("") + os.urandom(16)
            sock.sendall(struct.pack("<IB", len(body) + 1, 1) + body)  # the game speaks first
            data = b""
            while True:
                try:
                    chunk = sock.recv(4096)
                except OSError:
                    break
                if not chunk:
                    break
                data += chunk
            self.assertGreaterEqual(len(data), 6, data)
            size, kind = struct.unpack_from("<IB", data)
            self.assertEqual(kind, 0x05)
            self.assertTrue(data[6:6 + data[5]].startswith(b"Session full"), data)
            code = host.code
            host.close()
            # Guests already in the room learn that the host left, not a generic drop.
            self.assertTrue(wait_for(lambda: guests[0][0].status()["state"] == "error", 5))
            self.assertEqual(guests[0][0].status()["message"], transport.CLOSE_REASONS["Host disconnected"])
            late = online.OnlineSession(url)
            with self.assertRaises(online.TransportError) as caught:
                late.join(code)
            self.assertEqual(caught.exception.reason, "room_gone")
            self.assertIn("create a new room", str(caught.exception))

    def test_older_build_gets_the_native_protocol_mismatch_through_the_room(self):
        with tempfile.TemporaryDirectory(prefix="sst-room-codes-") as temporary:
            url, host, _ = self.hosted(temporary)
            bridge = transport.GuestTunnel(url, host.code).start(); self.addCleanup(bridge.close)
            sock = socket.create_connection(bridge.address(), timeout=3); self.addCleanup(sock.close)
            body = struct.pack("<H", online.SST_PROTO - 1) + string("Old build") + string(host.code) + string("") + os.urandom(16)
            sock.sendall(struct.pack("<IB", len(body) + 1, 1) + body)
            data = b""
            while True:
                try:
                    chunk = sock.recv(4096)
                except OSError:
                    break
                if not chunk:
                    break
                data += chunk
            self.assertGreaterEqual(len(data), 5); self.assertEqual(data[4], 5)
            self.assertIn(b"protocol mismatch", data)


if __name__ == "__main__":
    unittest.main()
