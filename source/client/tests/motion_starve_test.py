"""Enemy MOTION under a collapsed UDP budget, with UDP still active (no full TCP fallback).

The token bucket floor (1500 B/s, credit cap 375) is below the pose reserve plus one MOTION
datagram, so a lossy path can leave MOTION unsendable while poses keep UDP "active". Then:
  host:   the incumbent's MOTION never reaches a lower-ID peer, which elects itself and is
          rejected by the host until an incumbent packet arrives;
  client: an owner's MOTION never leaves, so the host's election (and everyone else's) stalls.
Both sides spill a rate-limited, actor-rotating trickle of MOTION to TCP, like starved POSE.
Also checks that a self-elected client defers again as soon as one incumbent MOTION arrives.
"""
import json
import os
import select
import socket
import struct
import threading
import time

from udp_e2e import Process, ROOT, wait_for

HOST = json.loads(os.environ.get("SST_TEST_HOST_COMMAND", "null")) or [str(ROOT / "client/build/host_fixture")]
CLIENT = json.loads(os.environ.get("SST_UDP_CLIENT_COMMAND", "null")) or [str(ROOT / "client/build/udp_fixture")]
from udp_wire_test import Peer, datagram, pose, string

MOTION, POSE = 0x31, 0x11


def motion_body(index, sequence, stage="D000", room=0):
    data = struct.pack("<HHIIH3f3h3f", 15 + index, 0x16d, 123, sequence, 0x16d,
                       100, 200, 300, 0, 0, 0, 1, 2, 3)
    return string(stage) + bytes([room, 0]) + data


def motion_key(body):
    """Actor index of a MOTION body (stage string first, no sender prefix)."""
    n = body[0]
    return struct.unpack_from("<H", body, 1 + n + 2)[0] - 15


class Drain:
    """Collects TCP frames and datagrams of a wire Peer in the background."""
    def __init__(self, peer):
        self.peer, self.tcp, self.udp = peer, [], []
        self.stop = threading.Event()
        self.buffer = bytearray()
        peer.tcp.setblocking(False)
        peer.udp.setblocking(False)
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def run(self):
        while not self.stop.is_set():
            readable, _, _ = select.select([self.peer.tcp, self.peer.udp], [], [], .02)
            now = time.monotonic()
            if self.peer.udp in readable:
                try:
                    while True:
                        b = self.peer.udp.recv(193)
                        self.udp.append((now, b[24], bytes(b[29:])))
                except BlockingIOError:
                    pass
            if self.peer.tcp in readable:
                try:
                    data = self.peer.tcp.recv(65536)
                except BlockingIOError:
                    data = b"-"
                if not data:
                    return
                if data != b"-":
                    self.buffer.extend(data)
                while len(self.buffer) >= 4:
                    n, = struct.unpack_from("<I", self.buffer)
                    if len(self.buffer) < n + 4:
                        break
                    self.tcp.append((now, self.buffer[4], bytes(self.buffer[5:n + 4])))
                    del self.buffer[:n + 4]

    def motions(self, since):
        """(transport, sender, actor) of every MOTION received since `since`."""
        out = [("tcp", struct.unpack_from("<H", b)[0], motion_key(b[2:])) for t, k, b in list(self.tcp)
               if k == MOTION and t >= since]
        out += [("udp", struct.unpack_from("<H", b)[0], motion_key(b[10:])) for t, k, b in list(self.udp)
                if k == MOTION and t >= since]
        return out

    def close(self):
        self.stop.set()
        self.thread.join(timeout=2)


def host_downlink():
    host = Process(HOST)
    port = int(host.line())
    peers, drains = [], []
    try:
        low, owner = Peer(port), Peer(port)
        peers += [low, owner]
        assert low.id < owner.id
        for peer in peers:
            peer.scene()
            peer.probe()
        # The higher ID owns first (the lower one has no pose yet) and stays the sticky incumbent.
        owner.send(POSE, pose(1))
        owner.send(MOTION, motion_body(0, 1))
        owner.barrier()
        low.send(POSE, pose(1))
        # Two lost probe round trips, then one good one: rate 6000 -> 3000 -> 1500 -> 2000,
        # UDP stays ready. The owner's 100 Hz UDP poses keep the receiver's credit below
        # reserve + MOTION, exactly as on a lossy link with a busy avatar stream.
        low.send(9, struct.pack("<I", 0))
        low.send(9, struct.pack("<I", 0))
        low.probe()
        drains = [Drain(low), Drain(owner)]
        start = time.monotonic()
        tick = sequence = 1
        while time.monotonic() - start < 2.5:
            tick += 1
            owner.live(tick)
            if tick % 10 == 0:
                sequence += 1
                for actor in range(4):  # owner streams 4 actors at 10 Hz
                    owner.send(MOTION, motion_body(actor, sequence))
                low.send(MOTION, motion_body(0, sequence))  # self-elected lower ID: rejected
                low.send(POSE, pose(tick))
            if tick % 40 == 0:
                low.sequence += 1  # keep the receiver's UDP address live without feedback
                low.udp.send(datagram(low.token, low.sequence, 0, struct.pack("<I", 0x10000 + tick)))
            time.sleep(.01)
        time.sleep(.1)
        settled = start + .5
        got = drains[0].motions(settled)
        assert all(sender == owner.id for _, sender, _ in got), got
        actors = {a for _, _, a in got}
        # 2 s of starved forwarding: the old host delivered nothing at all.
        assert len(got) >= 5 and len(actors) >= 3, ("starved MOTION never reached the peer", got)
        assert not drains[1].motions(start), "host relayed the rejected lower-ID claimant"
        return {"delivered": len(got), "actors": len(actors), "tcp": sum(t == "tcp" for t, _, _ in got)}
    finally:
        for d in drains:
            d.close()
        for p in peers:
            p.close()
        host.close()


class Server:
    """Scripted host for the real C client: acknowledges every `ack_every`-th UDP probe.

    With `ack_late` the acknowledgement is held until the client's next probe arrives, so it
    lands after the client has already penalised the probe as lost. Ordered by probe arrival,
    not by wall-clock delays, so CPU load cannot shift it."""
    def __init__(self, ack_every=1, peer=False, ack_late=False):
        # A free TCP port's UDP twin may be held by another check: retry with a new port.
        for attempt in range(20):
            self.tcp = socket.socket()
            self.tcp.bind(("127.0.0.1", 0))
            self.port = self.tcp.getsockname()[1]
            self.udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            try:
                self.udp.bind(("127.0.0.1", self.port))
                break
            except OSError:
                self.udp.close()
                self.tcp.close()
                if attempt == 19:
                    raise
        self.tcp.listen(1)
        self.token = os.urandom(16)
        self.ack_every, self.peer, self.ack_late = ack_every, peer, ack_late
        self.held = None  # (probe body, address) whose ack waits for the next probe
        self.probe_times = []
        self.lock = threading.RLock()
        self.stop = threading.Event()
        self.probes = self.sequence = 0
        self.epoch = 100
        self.motions = []  # (time, transport, actor)
        self.errors = []
        self.connection = None
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def send(self, kind, body):
        with self.lock:
            self.connection.sendall(struct.pack("<IB", len(body) + 1, kind) + body)

    def run(self):
        try:
            self.connection, _ = self.tcp.accept()
            buffer = bytearray()
            while not self.stop.is_set():
                readable, _, _ = select.select([self.connection, self.udp], [], [], .05)
                now = time.monotonic()
                if self.connection in readable:
                    data = self.connection.recv(65536)
                    if not data:
                        break
                    buffer.extend(data)
                    while len(buffer) >= 4:
                        n, = struct.unpack_from("<I", buffer)
                        if len(buffer) < n + 4:
                            break
                        kind, body = buffer[4], bytes(buffer[5:n + 4])
                        del buffer[:n + 4]
                        if kind == 1:
                            self.send(2, struct.pack("<HB", 1, 0))
                            self.send(8, self.token)
                            if self.peer:
                                self.send(3, struct.pack("<H", 2) + string("Owner Link") + string("team"))
                                self.send(0x10, struct.pack("<H", 2) + string("D000") + bytes([0, 0, 0]))
                        elif kind == 6:
                            self.send(7, body)
                        elif kind == 10:
                            self.epoch += 1
                            self.send(10, struct.pack("<HII", 1, struct.unpack("<I", body)[0], self.epoch))
                        elif kind == MOTION:
                            self.motions.append((now, "tcp", motion_key(body)))
                if self.udp in readable:
                    data, self.address = self.udp.recvfrom(193)
                    if len(data) >= 33 and data[24] == 0:
                        self.probes += 1
                        self.probe_times.append(now)
                        held, self.held = self.held, None
                        if held:
                            self.ack(*held)
                        if self.probes % self.ack_every == 0:
                            if self.ack_late:
                                self.held = (data[29:], self.address)
                            else:
                                self.ack(data[29:], self.address)
                    elif len(data) >= 34 and data[24] == MOTION:
                        self.motions.append((now, "udp", motion_key(data[33:])))
        except Exception as error:
            self.errors.append(repr(error))

    def ack(self, nonce, address):
        with self.lock:
            self.sequence += 1
            self.udp.sendto(datagram(self.token, self.sequence, 0, nonce), address)

    def recent(self, since):
        return [m for m in list(self.motions) if m[0] >= since]

    def close(self):
        self.stop.set()
        self.thread.join(timeout=3)
        if self.connection:
            self.connection.close()
        self.tcp.close()
        self.udp.close()
        assert not self.thread.is_alive() and not self.errors, self.errors


def client_uplink():
    # Every other probe is lost and the other is acknowledged only after the client's next probe,
    # i.e. after its loss penalty. The budget then spends each second half at its 1500 B/s floor
    # (credit cap 375 < reserve + MOTION: no MOTION fits) and half at 2000 B/s (a few fit), while
    # an ack per second keeps UDP active. Promptly acknowledged probes (the old setup) put the
    # budget back at 2000 B/s within a round trip, so UDP carried MOTION almost every 100 ms and
    # the spill only filled jitter gaps: under CPU load sometimes none in the whole window.
    server = Server(ack_every=2, ack_late=True)
    client = Process(CLIENT + [str(server.port), "1", "Starved Owner"])
    try:
        assert client.line() == "ready"
        client.command("actors 4")
        wait_for([client], lambda s: s[0]["udp"])
        time.sleep(2)  # the budget settles into its 1500/2000 B/s cycle
        before = client.stats()
        start = time.monotonic()
        time.sleep(2.5)
        after = client.stats()
        elapsed = time.monotonic() - start
        assert after["udp"] and after["fallbacks"] == before["fallbacks"], (before, after)
        got = server.recent(start)
        tcp = [a for _, t, a in got if t == "tcp"]
        # The sole player owns the area; with UDP still active the old client sent no MOTION by
        # TCP at all, so the host never heard from its owner.
        assert len(got) >= 10 and len(set(a for _, _, a in got)) == 4, got
        # At least two starved half-seconds fall inside 2.5 s, each spilling several MOTIONs
        # (one per 100 ms, about 4 per phase): rotating through the actors, never faster.
        assert len(tcp) >= 4 and len(set(tcp)) >= 3, ("starved MOTION did not spill to TCP", tcp, elapsed)
        assert len(tcp) <= elapsed * 1000 / 100 + 2, ("unbounded TCP spill", len(tcp), elapsed)
        return {"motions": len(got), "tcp": len(tcp)}
    finally:
        client.close()
        server.close()


def client_recovery():
    server = Server(peer=True)
    client = Process(CLIENT + [str(server.port), "1", "Lower Link"])
    sequence = [0]

    def owner_motion():
        sequence[0] += 1
        server.send(MOTION, struct.pack("<H", 2) + motion_body(0, sequence[0]))

    def owner_pose(tick):
        server.send(POSE, struct.pack("<H", 2) + pose(tick))

    try:
        assert client.line() == "ready"
        wait_for([client], lambda s: s[0]["udp"] and s[0]["players"] == 1)
        # The higher-ID peer streams: the lower-ID client defers to the incumbent.
        end = time.monotonic() + 2
        tick = 0
        while time.monotonic() < end:
            tick += 1
            owner_pose(tick)
            owner_motion()
            time.sleep(.1)
        start = time.monotonic()
        assert not server.recent(start - 1), "client claimed while the incumbent streamed"
        # The incumbent's MOTION stops arriving (lost), its poses do not: after 1 s the client
        # elects itself. The host would reject these; the client has no corrections to apply.
        end = time.monotonic() + 1.6
        while time.monotonic() < end:
            tick += 1
            owner_pose(tick)
            time.sleep(.1)
        assert server.recent(start), "client never self-elected"
        # One incumbent packet ends the split immediately.
        owner_motion()
        time.sleep(.15)
        resumed = time.monotonic()
        end = resumed + .8
        while time.monotonic() < end:
            tick += 1
            owner_pose(tick)
            if tick % 3 == 0:
                owner_motion()
            time.sleep(.1)
        assert not server.recent(resumed), ("client kept claiming after the incumbent returned", server.recent(resumed))
        # A pause (or cutscene) skips the game's owner election, so the 1.2 s listen window does
        # not re-arm on return. The network thread still records the incumbent's MOTION during
        # the pause, so the returning lower ID defers at once instead of claiming.
        client.command("pause 1")
        end = time.monotonic() + 2
        while time.monotonic() < end:
            tick += 1
            owner_pose(tick)
            owner_motion()
            time.sleep(.1)
        client.command("pause 0")
        unpaused = time.monotonic()
        end = unpaused + 1
        while time.monotonic() < end:
            tick += 1
            owner_pose(tick)
            owner_motion()
            time.sleep(.1)
        assert not server.recent(unpaused), ("client claimed after a pause", server.recent(unpaused))
        return {"stuck_claims": len(server.recent(start))}
    finally:
        client.close()
        server.close()


def main():
    results = {"host_downlink": host_downlink(), "client_uplink": client_uplink(), "client_recovery": client_recovery()}
    print("MOTION starve PASS: starved host and client spill MOTION to TCP (rate-limited, rotating), "
          "self-elected client defers on the first incumbent packet and after a pause " + json.dumps(results))


if __name__ == "__main__":
    main()
