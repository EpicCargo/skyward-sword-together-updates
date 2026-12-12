#!/usr/bin/env python3
"""Client-to-relay blackout and half-open TCP against server/relay.js (COOP-REMAINING item 6).

Two real clients (tests/soak4_agent.c) play through their own proxy in front of the Node relay:
"Dark" (joins first, so it holds the lower id and the enemy-motion ownership, and carries pot 7)
and "Keep", who keeps playing. Each proxy forwards TCP and UDP on one port, like a home router.

Scenarios (all run in parallel, each with its own relay):
  blackout-3, blackout-10, blackout-40
      Dark's path blacks out for 3, 10 and 40 s: TCP stalls both ways with no FIN or RST, UDP is
      dropped both ways, and new connections hang until the path returns (a lost SYN is retried).
      Then the path recovers.
  halfopen-reset
      Dark's side of the connection is reset (Dark reconnects at once) while the relay's side
      stays open and silent: the relay still thinks the old connection is alive.
  halfopen-crash
      Same, but Dark's game is gone (process killed) and a new Dark (a new session) joins.

Checked, per scenario:
  * Keep takes the enemy-motion ownership while Dark is dark, and both agree on one owner after.
  * Keep's view of Dark's carried pot ends within the CARRY freshness window (the pot parks); after
    recovery the pot can be placed (re-rested) and lifted by Keep with no REVOKE.
  * No ghost: a player the relay can no longer hear leaves every roster within the relay's 30 s
    idle window (also while teammates keep sending it traffic), and after recovery every roster and
    the relay hold each player exactly once (no duplicate session entry).
  * Reconnect: a 3 or 10 s blackout needs no reconnect; a 40 s one reconnects within a few seconds
    of the path returning; a reset half-open connection is replaced within a few seconds.
  * Story catch-up: flags either player set before, during and after the outage converge.
  * No sanitizer report; every process stops cleanly.

Exit status 0 only if every check held. `--only blackout-3,halfopen-reset` picks scenarios.
"""
import argparse
import errno
import json
from pathlib import Path
import select
import socket
import struct
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import soak4_test  # noqa: E402  (Child, paths; importing runs nothing)
from soak4_test import AGENT, RELAY_WRAPPER, Child  # noqa: E402

IDLE_S = 30          # server/relay.js: a connection it hears nothing from for this long is dropped
CLIENT_SILENCE_S = 20  # sst_net.c: the client gives up on a relay silent this long
PROP = 7
t0 = time.monotonic()
print_lock = threading.Lock()


def now():
    return time.monotonic()


# ---------------------------------------------------------------- the proxy (TCP + UDP, one port)
class Pair:
    def __init__(self, c):
        self.c, self.u = c, None
        self.c2u, self.u2c = bytearray(), bytearray()
        self.closed = False


class BlackoutProxy:
    """Forwards TCP and UDP from one local port to the relay. dark(s) blacks the path out; orphan()
    resets the client's side of every connection and keeps the relay's side open and silent."""

    def __init__(self, relay_port):
        self.target = ("127.0.0.1", relay_port)
        for _ in range(64):
            self.listener = socket.socket()
            self.listener.bind(("127.0.0.1", 0))
            self.port = self.listener.getsockname()[1]
            self.udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            try:
                self.udp.bind(("127.0.0.1", self.port))
                break
            except OSError as e:
                self.listener.close()
                self.udp.close()
                if e.errno != errno.EADDRINUSE:
                    raise
        else:
            raise RuntimeError("no shared TCP/UDP port")
        self.listener.listen(8)
        self.listener.setblocking(False)
        self.udp.setblocking(False)
        self.upstream = {}       # client UDP address -> upstream UDP socket
        self.clients = {}        # upstream UDP socket -> client UDP address
        self.pairs = []
        self.ghosts = []         # relay-side sockets of orphaned connections: never read or written
        self.dark_until = 0.0
        self.orphan_request = False
        self.lock = threading.Lock()
        self.stop = threading.Event()
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def dark(self, seconds):
        with self.lock:
            self.dark_until = now() + seconds

    def orphan(self):
        with self.lock:
            self.orphan_request = True
        while True:
            with self.lock:
                if not self.orphan_request:
                    return
            time.sleep(0.01)

    def ghost_open(self):
        """How many orphaned relay-side connections the relay has not closed yet (reads and discards
        what the relay queued on them, so call it only once the relay should have closed them)."""
        n = 0
        with self.lock:
            for g in self.ghosts:
                try:
                    while g.recv(65536, socket.MSG_DONTWAIT):
                        pass
                    continue  # FIN from the relay
                except BlockingIOError:
                    n += 1
                except OSError:
                    continue  # reset by the relay
        return n

    def close(self):
        self.stop.set()
        self.thread.join(timeout=5)
        for p in self.pairs:
            self._close(p)
        for s in self.ghosts + list(self.upstream.values()) + [self.listener, self.udp]:
            s.close()

    @staticmethod
    def _close(p):
        if not p.closed:
            p.closed = True
            for s in (p.c, p.u):
                if s:
                    try:
                        s.close()
                    except OSError:
                        pass

    def run(self):
        while not self.stop.is_set():
            t = now()
            with self.lock:
                dark = t < self.dark_until
                if self.orphan_request:
                    for p in self.pairs:
                        # RST, not FIN: the client's connection is simply gone.
                        p.c.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
                        p.c.close()
                        if p.u:
                            self.ghosts.append(p.u)
                        p.closed = True
                    self.pairs = []
                    self.orphan_request = False
            if not dark:
                for p in self.pairs:
                    if p.u is None and not p.closed:  # held while dark: its SYN retry gets through now
                        try:
                            p.u = socket.create_connection(self.target, 3)
                            p.u.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 16384)
                            p.u.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                            p.u.setblocking(False)
                        except OSError:
                            self._close(p)
            self.pairs = [p for p in self.pairs if not p.closed]
            rlist, wlist = [self.listener, self.udp] + list(self.upstream.values()), []
            if not dark:
                for p in self.pairs:
                    if len(p.c2u) < 1 << 18:
                        rlist.append(p.c)
                    if len(p.u2c) < 1 << 18:
                        rlist.append(p.u)
                    if p.c2u:
                        wlist.append(p.u)
                    if p.u2c:
                        wlist.append(p.c)
            else:
                # A connection made while dark never reached the relay: keep what the client sends
                # for later, but one the client gave up on must not reach the relay afterwards
                # (its kernel stops retrying the SYN), or its stale HELLO would replace the live one.
                rlist += [p.c for p in self.pairs if p.u is None]
            try:
                r, w, _ = select.select(rlist, wlist, [], 0.02)
            except (OSError, ValueError):
                self.pairs = [p for p in self.pairs if not p.closed]
                continue
            r, w = set(r), set(w)
            if self.listener in r:
                try:
                    c, _ = self.listener.accept()
                    c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                    c.setblocking(False)
                    self.pairs.append(Pair(c))
                except OSError:
                    pass
            if self.udp in r:
                try:
                    data, addr = self.udp.recvfrom(65536)
                    if not dark:
                        up = self.upstream.get(addr)
                        if up is None:
                            up = self.upstream[addr] = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                            up.bind(("127.0.0.1", 0))
                            up.connect(self.target)
                            up.setblocking(False)
                            self.clients[up] = addr
                        up.send(data)
                except OSError:
                    pass
            for up in list(self.upstream.values()):
                if up in r:
                    try:
                        data = up.recv(65536)
                        if not dark:
                            self.udp.sendto(data, self.clients[up])
                    except OSError:
                        pass
            for p in self.pairs:
                try:
                    if p.c in r:
                        data = p.c.recv(65536)
                        if not data:
                            self._close(p)
                            continue
                        p.c2u += data
                    if p.u is not None and p.u in r:
                        data = p.u.recv(65536)
                        if not data:
                            p.c.setblocking(True)
                            p.c.settimeout(1)
                            try:
                                p.c.sendall(bytes(p.u2c))  # the relay's last words (ERROR)
                            except OSError:
                                pass
                            self._close(p)
                            continue
                        p.u2c += data
                    if p.u in w and p.c2u:
                        del p.c2u[:p.u.send(p.c2u)]
                    if p.c in w and p.u2c:
                        del p.u2c[:p.c.send(p.u2c)]
                except (BlockingIOError, InterruptedError):
                    pass
                except OSError:
                    self._close(p)


# ---------------------------------------------------------------- one scenario
class Scenario:
    def __init__(self, name, verbose):
        self.name, self.verbose = name, verbose
        self.problems = []
        self.notes = []
        self.children = []
        self.proxies = []

    def log(self, msg):
        if self.verbose:
            with print_lock:
                print(f"{now() - t0:7.2f} [{self.name}] {msg}", flush=True)

    def fail(self, msg):
        self.problems.append(msg)
        with print_lock:
            print(f"{now() - t0:7.2f} [{self.name}] FAIL {msg}", flush=True)

    def agent(self, proxy, name):
        a = Child([str(AGENT), str(proxy.port), name, "1"], f"{self.name}/{name}")
        self.children.append(a)
        if a.line() != "ready":
            raise RuntimeError(f"{name} did not start")
        return a

    def stats(self, a, full=False):
        return json.loads(a.command("dump" if full else "stats"))

    def relay_state(self):
        return json.loads(self.relay.command("state"))

    def wait(self, what, pred, timeout, step=0.1):
        end = now() + timeout
        while True:
            value = pred()
            if value:
                return value
            if now() >= end:
                raise RuntimeError(f"timed out after {timeout} s waiting for {what}")
            time.sleep(step)

    @staticmethod
    def entries(s, name):
        return [p for p in s["players"] if p[3] == name]

    def fresh_pair(self, a, b, a_name, b_name):
        """Both online, each sees the other exactly once with a fresh pose."""
        sa, sb = self.stats(a), self.stats(b)
        if not (sa["online"] and sb["online"]):
            return None
        ea, eb = self.entries(sa, b_name), self.entries(sb, a_name)
        if len(ea) == 1 and len(eb) == 1 and 0 <= ea[0][4] < 1000 and 0 <= eb[0][4] < 1000:
            return sa, sb
        return None

    def setup(self):
        self.relay = Child(["node", str(RELAY_WRAPPER)], f"{self.name}/relay")
        self.children.append(self.relay)
        port = int(self.relay.line())
        self.pd, self.pk = BlackoutProxy(port), BlackoutProxy(port)
        self.proxies += [self.pd, self.pk]
        self.dark = self.agent(self.pd, "Dark")
        self.wait("Dark online", lambda: self.stats(self.dark)["online"], 15)
        self.keep = self.agent(self.pk, "Keep")
        sd, sk = self.wait("both online and visible", lambda: self.fresh_pair(self.dark, self.keep, "Dark", "Keep"), 15)
        self.dark_id, self.keep_id = sd["id"], sk["id"]
        self.wait("UDP movement on both", lambda: self.stats(self.dark)["udp"] and self.stats(self.keep)["udp"], 10)
        # Dark holds the lower id: it owns enemy motion in the shared area.
        self.wait("both agree Dark owns enemy motion",
                  lambda: self.stats(self.dark)["owner"] == self.dark_id == self.stats(self.keep)["owner"], 10)
        self.dark.command(f"carry {PROP}")
        self.wait("Keep sees Dark carry the pot",
                  lambda: [PROP, 1, self.dark_id] in self.stats(self.keep)["props"], 5)
        self.keep.command("flags 40 101")
        self.dark.command("flags 40 102")
        self.handshakes = self.stats(self.dark)["handshakes"]
        self.log(f"ready: Dark #{self.dark_id}, Keep #{self.keep_id}")

    # -- checks shared by every scenario
    def outage_checks(self, since, s):
        """Keep's view while Dark is unreachable (s = Keep's stats, since = outage start)."""
        age = now() - since
        if age > 2.0 and any(p[1] == 1 and p[2] == self.dark_id for p in s["props"]):
            self.fail(f"pot still carried by the unreachable Dark {age:.1f} s into the outage: {s['props']}")
        for e in self.entries(s, "Dark"):
            if e[0] == self.dark_id and age > 1.5 and 0 <= e[4] < 1000:
                self.fail(f"Keep still gets fresh poses from the unreachable Dark at {age:.1f} s")
        if age > 4.0 and s["owner"] != self.keep_id and s["online"]:
            self.fail(f"enemy motion not handed to Keep {age:.1f} s into the outage (owner {s['owner']})")

    def recovered_checks(self, dark, dark_id):
        st = self.relay_state()
        names = sorted(p[1] for p in st["players"])
        if names != ["Dark", "Keep"] or st["sessions"] != 2 or not all(p[3] for p in st["players"]):
            self.fail(f"relay does not hold each player once: {st}")
        sk, sd = self.stats(self.keep), self.stats(dark)
        if [p[0] for p in self.entries(sk, "Dark")] != [dark_id] or len(sk["players"]) != 1:
            self.fail(f"Keep's roster after recovery: {sk['players']} (want Dark #{dark_id} once)")
        if [p[0] for p in self.entries(sd, "Keep")] != [self.keep_id] or len(sd["players"]) != 1:
            self.fail(f"Dark's roster after recovery: {sd['players']}")
        # One enemy-motion owner, agreed by both; motion arrives only from it.
        try:
            owner = self.wait("one agreed enemy-motion owner", lambda: (lambda a, b: a["owner"] if a["owner"] and
                              a["owner"] == b["owner"] else 0)(self.stats(self.keep), self.stats(dark)), 6)
            time.sleep(1.0)
            for who, s in (("Keep", self.stats(self.keep)), ("Dark", self.stats(dark))):
                senders = {m[0] for m in s["motion_from"]}
                if s["owner"] != owner or senders - {owner}:
                    self.fail(f"{who}: owner {s['owner']} (agreed {owner}), motion from {sorted(senders)}")
            self.notes.append(f"owner after: {'Dark' if owner == dark_id else 'Keep'}")
        except RuntimeError as e:
            self.fail(str(e))
        # Story catch-up: everything either side set converges.
        def converged():
            dk, dd = self.stats(self.keep, True), self.stats(dark, True)
            fk = soak4_test.parse_pairs(dk["flags"])
            fd = soak4_test.parse_pairs(dd["flags"])
            want = {}
            for d in (dk, dd):
                for k, v in soak4_test.parse_pairs(d["flags_sent"]).items():
                    want[k] = want.get(k, 0) | v
            missing = [k for k, v in want.items() if (fk.get(k, 0) & v) != v or (fd.get(k, 0) & v) != v]
            self.last_missing = missing
            return not missing
        try:
            self.wait("flags to converge", converged, 10, 0.3)
        except RuntimeError as e:
            self.fail(f"{e}: {len(self.last_missing)} flags missing")

    def pot_checks(self, dark, dark_id, dark_holds):
        """After recovery: the pot comes to rest and Keep can lift it with no REVOKE."""
        if dark_holds:
            # Dark never put it down: its carry stream resumes, then it places the pot.
            try:
                self.wait("Keep sees Dark's carry resume", lambda: [PROP, 1, dark_id] in self.stats(self.keep)["props"], 5)
            except RuntimeError as e:
                self.fail(str(e))
            dark.command("place")
            try:
                self.wait("Keep sees the pot placed by Dark", lambda: [PROP, 2, dark_id] in self.stats(self.keep)["props"], 5)
            except RuntimeError as e:
                self.fail(str(e))
        time.sleep(1.6)  # past the CARRY freshness window
        revokes = self.stats(self.keep)["revokes"]
        self.keep.command(f"carry {PROP}")
        try:
            self.wait("Dark sees Keep carry the pot", lambda: [PROP, 1, self.keep_id] in self.stats(dark)["props"], 5)
        except RuntimeError as e:
            self.fail(str(e))
        time.sleep(0.5)
        if self.stats(self.keep)["revokes"] != revokes:
            self.fail("Keep's lift of the pot was revoked after recovery")
        self.keep.command("place")
        try:
            self.wait("Dark sees the pot placed by Keep", lambda: [PROP, 2, self.keep_id] in self.stats(dark)["props"], 5)
        except RuntimeError as e:
            self.fail(str(e))

    # -- scenarios
    def blackout(self, seconds):
        start = now()
        self.pd.dark(seconds)
        self.log(f"Dark blacked out for {seconds} s")
        offline_at = gone_at = None
        flagged = ghost = False
        while now() < start + seconds:
            age = now() - start
            sk = self.stats(self.keep)
            # Stats read after the path came back (the proxy restores on its own timer) are not outage evidence.
            if now() < start + seconds - 0.3:
                self.outage_checks(start, sk)
            if not flagged and age > 1:
                self.keep.command("flags 40 201")  # story progress Dark misses while dark
                self.dark.command("flags 40 202")  # and progress Dark makes while it cannot send
                flagged = True
            if offline_at is None and not self.stats(self.dark)["online"]:
                offline_at = age
                self.log(f"Dark gave up on the relay at {age:.1f} s")
            if gone_at is None and not self.entries(sk, "Dark"):
                gone_at = age
                self.log(f"Dark left Keep's roster at {age:.1f} s")
            if age > IDLE_S + 3 and gone_at is None and not ghost:
                self.fail(f"ghost: the relay still lists the unreachable Dark {age:.1f} s into the blackout "
                          f"(relay: {self.relay_state()['players']})")
                ghost = True
            time.sleep(0.25)
        if seconds < CLIENT_SILENCE_S - 2 and (offline_at is not None or gone_at is not None):
            self.fail(f"a {seconds} s blackout dropped Dark (offline at {offline_at}, left roster at {gone_at})")
        if seconds > IDLE_S + 3:
            if offline_at is None or not CLIENT_SILENCE_S - 1 <= offline_at <= CLIENT_SILENCE_S + 3:
                self.fail(f"Dark did not give up near {CLIENT_SILENCE_S} s of silence (at {offline_at})")
        self.notes.append(f"Dark offline at {offline_at if offline_at is None else round(offline_at, 1)} s, "
                          f"left Keep's roster at {gone_at if gone_at is None else round(gone_at, 1)} s")
        back = now()
        try:
            self.wait("Dark and Keep to see each other again",
                      lambda: self.fresh_pair(self.dark, self.keep, "Dark", "Keep"), 15, 0.05)
        except RuntimeError as e:
            self.fail(str(e))
            return
        took = now() - back
        sd = self.stats(self.dark)
        reconnects = sd["handshakes"] - self.handshakes
        self.notes.append(f"recovered {took:.2f} s after the path returned ({reconnects} reconnect(s))")
        if seconds < CLIENT_SILENCE_S - 2 and reconnects:
            self.fail(f"a {seconds} s blackout forced {reconnects} reconnect(s)")
        if took > (3 if seconds < CLIENT_SILENCE_S else 8):
            self.fail(f"recovery took {took:.1f} s")
        if sd["id"] != self.dark_id:
            self.fail(f"Dark came back as #{sd['id']}, was #{self.dark_id}")
        joined = [j for j in self.stats(self.keep)["joined"] if j[0] == self.dark_id]
        if len(joined) > (1 if seconds < CLIENT_SILENCE_S else 2):
            self.fail(f"Keep was told Dark joined {len(joined)} times")
        self.keep.command("flags 40 301")
        self.dark.command("flags 40 302")
        self.recovered_checks(self.dark, self.dark_id)
        self.pot_checks(self.dark, self.dark_id, dark_holds=seconds < CLIENT_SILENCE_S)

    def halfopen_reset(self):
        start = now()
        self.pd.orphan()
        self.log("Dark's side reset; the relay's side stays open and silent")
        try:
            self.wait("Dark back", lambda: self.fresh_pair(self.dark, self.keep, "Dark", "Keep") and
                      self.stats(self.dark)["handshakes"] > self.handshakes, 8, 0.05)
        except RuntimeError as e:
            self.fail(str(e))
            return
        took = now() - start
        self.notes.append(f"replaced in {took:.1f} s")
        if took > 4:
            self.fail(f"reconnect over a half-open connection took {took:.1f} s")
        if self.stats(self.dark)["id"] != self.dark_id:
            self.fail("Dark came back with a new id")
        try:
            self.wait("the relay to close the replaced connection", lambda: self.pd.ghost_open() == 0, 3)
        except RuntimeError as e:
            self.fail(str(e))
        self.keep.command("flags 40 301")
        self.dark.command("flags 40 302")
        self.recovered_checks(self.dark, self.dark_id)
        self.pot_checks(self.dark, self.dark_id, dark_holds=False)

    def halfopen_crash(self):
        start = now()
        self.pd.orphan()
        self.dark.kill()
        self.children.remove(self.dark)
        self.log("Dark's game is gone; the relay's side stays open and silent")
        self.keep.command("flags 40 201")
        gone_at = None
        while gone_at is None and now() - start < IDLE_S + 3:
            sk = self.stats(self.keep)
            self.outage_checks(start, sk)
            if not self.entries(sk, "Dark"):
                gone_at = now() - start
            time.sleep(0.25)
        if gone_at is None:
            self.fail(f"ghost: the relay still lists the vanished Dark {IDLE_S + 3} s later "
                      f"(relay: {self.relay_state()['players']})")
        else:
            self.notes.append(f"ghost dropped after {gone_at:.1f} s")
        self.dark = self.agent(self.pd, "Dark")
        try:
            sd, _ = self.wait("the new Dark online", lambda: self.fresh_pair(self.dark, self.keep, "Dark", "Keep"), 15)
        except RuntimeError as e:
            self.fail(str(e))
            return
        self.dark.command("flags 40 302")
        self.recovered_checks(self.dark, sd["id"])
        self.pot_checks(self.dark, sd["id"], dark_holds=False)

    def run(self):
        try:
            self.setup()
            if self.name.startswith("blackout-"):
                self.blackout(int(self.name.split("-")[1]))
            elif self.name == "halfopen-reset":
                self.halfopen_reset()
            else:
                self.halfopen_crash()
        except RuntimeError as e:
            self.fail(f"harness: {e}")
        finally:
            self.shutdown()

    def shutdown(self):
        for c in self.children:
            if c is self.relay:
                continue
            problem = c.quit()
            if problem:
                self.fail(problem)
        if hasattr(self, "relay"):
            self.relay.expected_exit = True
            try:
                self.relay.p.stdin.close()
            except OSError:
                pass
            try:
                self.relay.p.wait(timeout=10)
            except Exception:
                self.relay.kill()
        for c in self.children:
            bad = c.sanitizer_lines()
            if bad:
                self.fail(f"{c.name}: sanitizer report: {bad[:3]}")
        for p in self.proxies:
            p.close()


SCENARIOS = ["blackout-3", "blackout-10", "blackout-40", "halfopen-reset", "halfopen-crash"]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default=",".join(SCENARIOS))
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()
    if not AGENT.exists():
        sys.exit(f"build {AGENT} first (make -C client build/soak4_agent)")
    scenarios = [Scenario(n, args.verbose) for n in args.only.split(",")]
    threads = [threading.Thread(target=s.run) for s in scenarios]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    ok = True
    for s in scenarios:
        ok &= not s.problems
        print(f"blackout_test {s.name}: {'PASS' if not s.problems else f'FAIL ({len(s.problems)})'}"
              f"{': ' + '; '.join(s.notes) if s.notes else ''}", flush=True)
        for p in s.problems:
            print(f"  - {p}", flush=True)
    print(f"blackout_test: {'PASS' if ok else 'FAIL'} in {now() - t0:.0f} s", flush=True)
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
