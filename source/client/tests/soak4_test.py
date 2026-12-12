#!/usr/bin/env python3
"""Seeded four-player chaos soak through the built-in C host and the Node relay.

Four real C clients (tests/soak4_agent.c, one process each because sst_net is a process
singleton) plus a fifth contending for a slot ("Session full") play through a fault proxy:
TCP cuts, stalls (black hole both ways) and slow readers on every connection, and UDP loss,
reorder, duplication and one-way partitions (vendored Co-op Anything chaos relay, in front of the
C host and the Node relay alike: both offer UDP movement). The seeded schedule joins, quits, kills and
rejoins players, changes areas, dies, enters cutscenes, races pickups (including a full area,
refused with PICKUP direction 3), contends for carried objects (carry/throw/drop/place/break),
streams enemy MOTION through owner handoffs, and sends story/scene/item flags and chest receipts,
including multi-thousand-flag catch-ups.

Chaos runs in rounds. After each round the faults heal and every invariant must hold within a
bounded settle time:
  * no crash, no ASan/UBSan/LSan report, graceful quits exit 0;
  * at most four players are admitted; a waiting fifth sees "Session full" and appears in nobody's
    roster or notices; every online roster matches the online ground truth and areas;
  * every online player converges on the same flags (OR-merged) and chest receipts, which include
    everything any online player sent;
  * no pickup claim is stuck in an outgoing queue; players sharing an area agree on its consumed
    pickups; a flood past 256 receipts in one area is refused (direction 3) and retired;
  * one enemy-motion owner per occupied area, agreed by everyone there, and movement only from it;
  * bounded heap and send queues (clients, host heap; relay heap, RSS and per-player send queue);
  * UDP movement is actually used: some player reports UDP active during the session;
  * no false "joined" notice: per observer, never more for a player than the backend admitted it
    (WELCOMEs seen by the proxy, including ones a fault kept from the client).

  soak4_test.py [--backend host|relay|both] [--seconds N] [--seed N] [--quiet]
               [--relay-restart off|memory|state]
--relay-restart adds a chaos event to relay sessions: the relay is killed (SIGKILL) and restarted
on the same port, memory only or with --state-dir (a fresh directory per session); every player
must reconnect and the same invariants hold after the round.
--seconds is the total chaos time, split across backends. Exit status 0 only if every check held.
"""
import argparse
import errno
import json
import os
from pathlib import Path
import queue
import random
import select
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "client/build"
AGENT = BUILD / "soak4_agent"
RELAY_WRAPPER = ROOT / "client/tests/soak4_relay.js"
sys.path.insert(0, str(ROOT / "third_party/coop-anything-chaos"))
from relay import Relay  # noqa: E402

AREAS = 4
SLOTS = 5          # four players plus one contending for a slot
SETTLE_S = 45      # bound for convergence after the faults heal (reconnect backoff reaches 30 s)
SESSION_S = 150    # longest single session
DRAIN_S = 3        # backlog measured after a deaf reader recovers
# What a backend may still owe a reader that stopped reading: the C host releases it at its
# 128 KiB send queue (TX_MAX); kernel socket buffers on both proxy legs add some more.
DEAF_BACKLOG_MAX = 768 << 10
HEAP_MAX = 96 << 20
QUEUE_MAX = 1 << 20
RELAY_RSS_MAX = 256 << 20
RELAY_QUEUE_MAX = (128 << 10) + (64 << 10)  # sst_host.c TX_MAX plus one replay step / frame
SANITIZER = re.compile(r"AddressSanitizer|LeakSanitizer|UndefinedBehaviorSanitizer|runtime error:|ThreadSanitizer")

quiet = False
t0 = time.monotonic()


def log(msg):
    if not quiet:
        print(f"{time.monotonic() - t0:8.2f} {msg}", flush=True)


class Child:
    """A child process with line-oriented stdout and captured stderr."""

    def __init__(self, command, name, env=None):
        self.name = name
        self.p = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                  text=True, bufsize=1, env=env, start_new_session=True)
        self.lines = queue.Queue()
        self.errors = []
        self.expected_exit = False

        def out():
            for line in self.p.stdout:
                self.lines.put(line.rstrip("\n"))
            self.lines.put(None)

        trace = os.environ.get("SOAK4_TRACE_DIR")
        sink = open(Path(trace) / f"{name.replace(' ', '')}-{self.p.pid}.log", "w") if trace else None

        def err():
            for line in self.p.stderr:
                if sink:
                    sink.write(f"{time.monotonic() - t0:8.3f} {line}")
                    sink.flush()
                if not line.startswith("TRACE"):
                    self.errors.append(line.rstrip("\n"))

        self.threads = [threading.Thread(target=out, daemon=True), threading.Thread(target=err, daemon=True)]
        for t in self.threads:
            t.start()

    def line(self, timeout=15):
        try:
            line = self.lines.get(timeout=timeout)
        except queue.Empty:
            raise RuntimeError(f"{self.name}: no answer within {timeout} s")
        if line is None:
            raise RuntimeError(f"{self.name}: exited ({self.p.poll()}); stderr tail {self.errors[-5:]}")
        return line

    def command(self, text, timeout=15):
        self.p.stdin.write(text + "\n")
        self.p.stdin.flush()
        return self.line(timeout)

    def alive(self):
        return self.p.poll() is None

    def kill(self):
        self.expected_exit = True
        if self.alive():
            os.killpg(self.p.pid, signal.SIGKILL)
        self.p.wait()
        for t in self.threads:
            t.join(timeout=5)

    def quit(self):
        """Graceful stop; returns a problem string or None."""
        self.expected_exit = True
        try:
            self.p.stdin.write("quit\n")
            self.p.stdin.flush()
            self.p.stdin.close()
        except (BrokenPipeError, ValueError):
            pass
        try:
            self.p.wait(timeout=20)
        except subprocess.TimeoutExpired:
            os.killpg(self.p.pid, signal.SIGKILL)
            self.p.wait()
            return f"{self.name} did not stop within 20 s"
        for t in self.threads:
            t.join(timeout=5)
        if self.p.returncode != 0:
            return f"{self.name} exited {self.p.returncode}: {self.errors[-8:]}"
        return None

    def sanitizer_lines(self):
        return [line for line in self.errors if SANITIZER.search(line)]


# ---------------------------------------------------------------- fault proxy (TCP)
class Conn:
    def __init__(self, client, upstream):
        self.c, self.u = client, upstream
        self.c2u, self.u2c = bytearray(), bytearray()
        self.name = None       # from the HELLO frame
        self.hello = bytearray()
        self.head = bytearray()  # first backend frame header: WELCOME (0x02) means admitted
        self.closed = False


class TcpFaultProxy:
    """Per-player TCP faults: cut, stall (black hole both ways) and slow reader (the proxy stops
    draining the backend at a trickle, so the backend's send queue fills like a stalled client)."""

    def __init__(self, port, target):
        self.target = target
        self.listener = socket.socket()
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", port))
        self.listener.listen(16)
        self.listener.setblocking(False)
        self.port = self.listener.getsockname()[1]
        self.lock = threading.Lock()
        self.conns = []
        self.stall_until = {}    # name -> monotonic deadline
        self.slow_until = {}
        self.deaf_until = {}     # name -> deadline: the client keeps sending but reads nothing
        self.drains = []         # (name, bytes read from the backend in DRAIN_S after deafness)
        self.welcomes = {}       # name -> backend admissions (WELCOMEs sent, delivered or not)
        self.cuts = []           # names to cut
        self.stop = threading.Event()
        self.counts = {"accepted": 0, "cut": 0, "stall": 0, "slow": 0}
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def close(self):
        self.stop.set()
        self.thread.join(timeout=5)
        for c in self.conns:
            self._close(c)
        self.listener.close()

    def cut(self, name):
        with self.lock:
            self.cuts.append(name)
            self.counts["cut"] += 1

    def stall(self, name, seconds):
        with self.lock:
            self.stall_until[name] = time.monotonic() + seconds
            self.counts["stall"] += 1

    def slow(self, name, seconds):
        with self.lock:
            self.slow_until[name] = time.monotonic() + seconds
            self.counts["slow"] += 1

    def deaf(self, name, seconds):
        with self.lock:
            self.deaf_until[name] = time.monotonic() + seconds
            self.counts["deaf"] = self.counts.get("deaf", 0) + 1

    def take_drains(self):
        with self.lock:
            out, self.drains = self.drains, []
            return out

    def unfault(self, name):
        with self.lock:
            for faults in (self.stall_until, self.slow_until, self.deaf_until):
                faults.pop(name, None)

    def heal(self):
        with self.lock:
            self.stall_until.clear()
            self.slow_until.clear()
            self.deaf_until.clear()

    @staticmethod
    def _close(c):
        if not c.closed:
            c.closed = True
            for s in (c.c, c.u):
                try:
                    s.close()
                except OSError:
                    pass

    def _note_head(self, c, data):
        if len(c.head) < 5:
            c.head += data[:5 - len(c.head)]
            if len(c.head) == 5 and c.head[4] == 2:
                with self.lock:
                    self.welcomes[c.name] = self.welcomes.get(c.name, 0) + 1

    def _peek_head(self, c):
        if len(c.head) >= 5 or c.closed:
            return
        try:
            data = c.u.recv(5, socket.MSG_PEEK | socket.MSG_DONTWAIT)
        except OSError:
            return
        if len(data) == 5:
            self._note_head(c, data)

    def _sniff(self, c, data):
        if c.name is not None or len(c.hello) > 512:
            return
        c.hello += data
        b = c.hello
        if len(b) >= 8 and b[4] == 1:
            k = b[7]
            if len(b) >= 8 + k:
                c.name = b[8:8 + k].decode("utf-8", "replace")

    def run(self):
        while not self.stop.is_set():
            now = time.monotonic()
            with self.lock:
                cuts, self.cuts = self.cuts, []
                stalled = {n for n, t in self.stall_until.items() if t > now}
                slowed = {n for n, t in self.slow_until.items() if t > now}
                deaf = {n for n, t in self.deaf_until.items() if t > now}
            for c in self.conns:
                if c.name in deaf:
                    c.was_deaf = True
                elif getattr(c, "was_deaf", False):
                    c.was_deaf, c.drain_end, c.drain = False, now + DRAIN_S, 0
                if getattr(c, "drain_end", 0) and now >= c.drain_end:
                    c.drain_end = 0
                    with self.lock:
                        self.drains.append((c.name, c.drain))
            for c in self.conns:
                if c.name in cuts:
                    self._peek_head(c)
                    if len(c.head) < 5 and c.name:  # HELLO sent, answer unknown: count it as possible
                        with self.lock:
                            self.welcomes[c.name] = self.welcomes.get(c.name, 0) + 1
                    self._close(c)
            self.conns = [c for c in self.conns if not c.closed]
            rlist, wlist = [self.listener], []
            for c in self.conns:
                if len(c.head) < 5 and c.name and (c.name in stalled or c.name in deaf):
                    self._peek_head(c)  # admissions are counted even when a fault withholds them
                if c.name in stalled:
                    continue
                if len(c.c2u) < 1 << 18:
                    rlist.append(c.c)
                if len(c.u2c) < 1 << 18 and (c.name not in slowed or not c.u2c) and c.name not in deaf:
                    rlist.append(c.u)
                if c.c2u:
                    wlist.append(c.u)
                if c.u2c:
                    wlist.append(c.c)
            try:
                r, w, _ = select.select(rlist, wlist, [], 0.005)
            except (OSError, ValueError):
                self.conns = [c for c in self.conns if not c.closed]
                continue
            r, w = set(r), set(w)
            if self.listener in r:
                try:
                    client, _ = self.listener.accept()
                    up = socket.create_connection(self.target, 3)
                    up.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 16384)
                    for s in (client, up):
                        s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                        s.setblocking(False)
                    self.conns.append(Conn(client, up))
                    self.counts["accepted"] += 1
                except OSError:
                    try:
                        client.close()
                    except (OSError, UnboundLocalError):
                        pass
            for c in self.conns:
                try:
                    if c.c in r:
                        data = c.c.recv(65536)
                        if not data:
                            self._close(c)
                            continue
                        self._sniff(c, data)
                        c.c2u += data
                    if c.u in r:
                        data = c.u.recv(512 if c.name in slowed else 65536)
                        if not data:
                            # Deliver what the backend sent before closing (its ERROR reason).
                            c.c.setblocking(True)
                            c.c.settimeout(1)
                            try:
                                c.c.sendall(bytes(c.u2c))
                            except OSError:
                                pass
                            self._close(c)
                            continue
                        c.u2c += data
                        self._note_head(c, data)
                        if getattr(c, "drain_end", 0):
                            c.drain += len(data)
                    if c.u in w and c.c2u:
                        n = c.u.send(c.c2u)
                        del c.c2u[:n]
                    if c.c in w and c.u2c:
                        n = c.c.send(c.u2c)
                        del c.u2c[:n]
                except (BlockingIOError, InterruptedError):
                    pass
                except OSError:
                    self._close(c)
            if slowed:
                time.sleep(0.02)  # the trickle: ~25 KB/s at most per slowed connection


def start_proxy(target, udp):
    """TCP fault proxy, plus the UDP chaos relay on the same port number when the backend has UDP."""
    if not udp:
        return None, TcpFaultProxy(0, target)
    for _ in range(32):
        relay = Relay(target, profile="lan", seed=1).start()
        try:
            return relay, TcpFaultProxy(relay.port, target)
        except OSError as error:
            relay.close()
            if error.errno != errno.EADDRINUSE:
                raise
    raise RuntimeError("no shared TCP/UDP port")


# ---------------------------------------------------------------- the soak
def parse_pairs(text):
    out = {}
    if text:
        for item in text.split(","):
            k, v = item.split(":")
            out[int(k, 16)] = int(v, 16)
    return out


def rss_bytes(pid):
    try:
        for line in Path(f"/proc/{pid}/status").read_text().splitlines():
            if line.startswith("VmRSS:"):
                return int(line.split()[1]) * 1024
    except OSError:
        pass
    return 0


class Soak:
    def __init__(self, backend, seed, seconds, relay_restart="off"):
        self.backend, self.seed, self.seconds = backend, seed, seconds
        self.relay_restart = relay_restart if backend == "relay" else "off"
        self.state_dir = tempfile.mkdtemp(prefix="sst-soak4-state-") if self.relay_restart == "state" else None
        self.backend_port = 0
        self.rng = random.Random(seed * 7919 + (0 if backend == "host" else 1))
        self.violations = []
        self.agents = [None] * SLOTS
        self.ever_online = [False] * SLOTS
        self.flood_areas = set()
        self.flooding = False
        self.events = {}
        self.rounds = 0
        self.backend_proc = None
        self.udp = self.tcp = None

    def violation(self, text):
        self.violations.append(f"[{self.backend} seed {self.seed} @{time.monotonic() - t0:.1f}s] {text}")
        print("VIOLATION", self.violations[-1], flush=True)

    def count(self, name):
        self.events[name] = self.events.get(name, 0) + 1

    # ---- processes
    def start_backend(self):
        env = dict(os.environ)
        if self.backend == "host":
            self.backend_proc = Child([str(AGENT), "--host", "coop"], "host", env)
            port = int(self.backend_proc.line())
        else:
            if self.state_dir:
                env["SST_SOAK_RELAY_STATE_DIR"] = self.state_dir
            self.backend_proc = Child(["node", str(RELAY_WRAPPER)], "relay", env)
            port = int(self.backend_proc.line())
        self.backend_port = port
        self.udp, self.tcp = start_proxy(("127.0.0.1", port), True)
        log(f"{self.backend} on {port}, proxy on {self.tcp.port}")

    def restart_relay(self):
        """SIGKILL the relay and start a new one on the same port (the proxy keeps forwarding there)."""
        old = self.backend_proc
        old.kill()
        self.check_sanitizer(old)
        env = dict(os.environ, SST_SOAK_RELAY_PORT=str(self.backend_port))
        if self.state_dir:
            env["SST_SOAK_RELAY_STATE_DIR"] = self.state_dir
        self.backend_proc = Child(["node", str(RELAY_WRAPPER)], "relay", env)
        port = int(self.backend_proc.line())
        if port != self.backend_port:
            raise RuntimeError(f"restarted relay listens on {port}, not {self.backend_port}")
        self.count("relay_restart")
        log(f"relay restarted ({self.relay_restart})")

    def name(self, slot):
        return f"Soak {slot + 1}"

    def join(self, slot):
        a = Child([str(AGENT), str(self.tcp.port), self.name(slot), "1"], self.name(slot))
        if a.line() != "ready":
            raise RuntimeError("agent did not start")
        a.area = self.rng.randrange(2)  # agents start in area 0; move most to the shared areas
        a.command(f"area {a.area}")
        a.dead = a.cutscene = False
        a.carry = None
        a.pinned_until = 0
        self.agents[slot] = a
        self.count("join")
        log(f"{self.name(slot)} joins")

    def stats(self, slot, full=False):
        a = self.agents[slot]
        s = json.loads(a.command("dump" if full else "stats"))
        a.last = s
        if s["online"]:
            self.ever_online[slot] = True
        if s.get("udp"):
            self.count("udp_active_samples")
        return s

    def leave(self, slot, how):
        a = self.agents[slot]
        try:
            self.stats(slot)
        except RuntimeError as e:
            self.violation(f"{a.name} unresponsive before leaving: {e}")
        self.retire(slot, a, how)
        self.count(how)
        log(f"{a.name} {how}")

    def retire(self, slot, a, how):
        if how == "kill":
            a.kill()
        else:
            problem = a.quit()
            if problem:
                self.violation(problem)
        self.check_sanitizer(a)
        self.agents[slot] = None

    def check_sanitizer(self, child):
        bad = child.sanitizer_lines()
        if bad:
            self.violation(f"{child.name}: sanitizer report: {bad[:3]} ... {child.errors[-20:]}")

    def check_processes(self):
        for slot, a in enumerate(self.agents):
            if a and not a.alive():
                self.violation(f"{a.name} died (rc {a.p.returncode}): {a.errors[-15:]}")
                self.check_sanitizer(a)
                self.agents[slot] = None
        if not self.backend_proc.alive():
            self.violation(f"{self.backend} died (rc {self.backend_proc.p.returncode}): {self.backend_proc.errors[-20:]}")
            raise RuntimeError("backend died")

    def live(self):
        return [i for i, a in enumerate(self.agents) if a]

    # ---- chaos
    def chaos_event(self):
        r = self.rng
        live = self.live()
        empty = [i for i in range(SLOTS) if not self.agents[i]]
        kind = r.choices(
            ["join", "leave", "cut", "stall", "slow", "area", "dead", "cutscene", "flags", "bigflags", "chest",
             "pickup_race", "pickup_flood", "props", "udp", "deaf", "restart"],
            [6 if len(live) < 4 else 2, 3, 4, 3, 2, 10, 3, 3, 6, 1, 4, 5, 0.6, 6, 2, 1,
             0.4 if self.relay_restart != "off" else 0])[0]
        if kind == "restart":
            self.restart_relay()
            return
        if kind == "join" and empty:
            self.join(r.choice(empty))
            return
        if not live:
            return
        now = time.monotonic()
        free = [i for i in live if self.agents[i].pinned_until <= now]
        if kind not in ("flags", "bigflags", "chest", "pickup_race", "props", "udp", "pickup_flood"):
            live = free
            if not live:
                return
        slot = r.choice(live)
        a = self.agents[slot]
        name = a.name
        if kind in ("cut", "stall", "slow", "deaf"):
            log(f"{name} {kind}")
        if kind == "leave" and len(live) > 1:
            self.leave(slot, r.choice(["quit", "kill"]))
        elif kind == "cut":
            self.tcp.cut(name)
            self.count("cut")
        elif kind == "stall":
            self.tcp.stall(name, r.uniform(0.3, 10) if r.random() < 0.8 else r.uniform(10, 40))
            self.count("stall")
        elif kind == "slow":
            self.tcp.slow(name, r.uniform(1, 8))
            self.count("slow")
        elif kind == "deaf":
            # A reader that stops reading but keeps sending (so no idle timeout) while it requests
            # world replays and moves: the backend must bound what it queues for it.
            self.tcp.deaf(name, r.uniform(4, 12))
            # Each replay is the whole cache (thousands of flags): together more than loopback
            # kernel buffers absorb, so the backend's own queue bound is what holds.
            a.command(f"world {r.randrange(20, 80)}")
            self.count("deaf")
        elif kind == "area":
            a.area = r.randrange(2) if r.random() < 0.75 else r.randrange(AREAS)
            a.command(f"area {a.area}")
            self.count("area")
        elif kind == "dead":
            a.dead = not a.dead
            a.command(f"dead {int(a.dead)}")
            self.count("dead")
        elif kind == "cutscene":
            a.cutscene = not a.cutscene
            a.command(f"cutscene {int(a.cutscene)}")
            self.count("cutscene")
        elif kind == "flags":
            a.command(f"flags {r.randrange(1, 40)} {r.randrange(1 << 30)}")
            self.count("flags")
        elif kind == "bigflags":
            a.command(f"flags {r.randrange(1500, 6000)} {r.randrange(1 << 30)}")
            self.count("bigflags")
        elif kind == "chest":
            a.command(f"chest {r.randrange(1 << 20)}")
            self.count("chest")
        elif kind == "pickup_race":
            # Several players in one area claim overlapping placed IDs at once.
            base = r.randrange(0, 300)
            for s in live:
                if self.agents[s].area == a.area or r.random() < 0.3:
                    self.agents[s].command(f"pickup {base} {r.randrange(1, 6)}")
            self.count("pickup_race")
        elif kind == "pickup_flood" and not self.flooding:
            # Past the 256-receipt area limit: the rest must be refused (direction 3) and retired.
            # Everyone in the area claims a disjoint share, and stays put until the claims drain,
            # so the area incarnation (and its receipt count) survives.
            members = [s for s in free if self.agents[s].area == a.area] or [slot]
            others = [s for s in free if s not in members]
            if len(members) < 2 and others:  # one bridge queue holds 256 claims: bring a second claimer
                b = self.agents[r.choice(others)]
                b.area = a.area
                b.command(f"area {a.area}")
                members.append(self.agents.index(b))
            base, total = 1000 + r.randrange(0, 64), r.randrange(300, 360)
            share = (total + len(members) - 1) // len(members)
            for i, s in enumerate(members):
                m = self.agents[s]
                self.tcp.unfault(m.name)  # an earlier long stall would drop its claims with the link
                m.command("dead 0"); m.command("cutscene 0")  # only living, playable players collect
                m.dead = m.cutscene = False
                m.flood_gen = self.stats(s)["gen"]
                m.command(f"pickup {base + i * share} {share}")
                self.agents[s].pinned_until = now + 25
            self.flooding = True
            self.flood_areas.add(a.area)
            self.count("pickup_flood")
        elif kind == "props":
            key = 20 + r.randrange(3)
            for s in live:
                b = self.agents[s]
                if b.area == a.area and r.random() < 0.7:
                    b.command(f"carry {key}")
            finish = r.choice(["throw", "drop", "place", "break", None])
            if finish:
                self.agents[r.choice(live)].command(finish)
            self.count("props")
        elif kind == "udp" and self.udp:
            if r.random() < 0.25:
                self.udp.partition(r.choice(["c2s", "s2c"]), True, duration_ms=int(r.uniform(300, 3000)))
            else:
                self.udp.set_params({"loss": r.uniform(0, 0.3), "reorder": r.uniform(0, 0.4),
                                     "duplicate": r.uniform(0, 0.2), "latency_ms": r.uniform(0, 80),
                                     "jitter_ms": r.uniform(0, 30)})
            self.count("udp")

    def heal(self):
        self.tcp.heal()
        if self.udp:
            self.udp.set_profile("lan")
            self.udp.partition("both", False)
        for slot in self.live():
            a = self.agents[slot]
            for cmd in ("dead 0", "cutscene 0", "drop"):
                a.command(cmd)
            a.dead = a.cutscene = False

    # ---- invariants after a round
    def settle_and_check(self):
        self.heal()
        deadline = time.monotonic() + SETTLE_S
        problems = ["not checked"]
        while time.monotonic() < deadline:
            self.check_processes()
            problems = self.converged()
            if not problems:
                break
            time.sleep(0.5)
        for p in problems:
            self.violation(p)
        self.static_checks()
        self.rounds += 1
        settle = SETTLE_S - max(0.0, deadline - time.monotonic())
        summary = " ".join(f"{self.name(s)}:{'on' if a.last['online'] else 'off'}/a{a.last['area']}/f{len(parse_pairs(a.last.get('flags', '')))}"
                           f"/c{len(parse_pairs(a.last.get('chests', '')))}/p{len(a.last.get('consumed', []))}"
                           f"/r{a.last['receipts']}/x{a.last["refusals"]}/ab{a.last["abandoned"]}/d{a.last["claims_dropped"]}/m{a.last['motions']}"
                           for s, a in ((s, self.agents[s]) for s in self.live()))
        log(f"round {self.rounds}: {'ok' if not problems else f'{len(problems)} problem(s)'} after {settle:.1f} s; {summary}")

    def converged(self):
        live = self.live()
        stats = {s: self.stats(s, full=True) for s in live}
        online = [s for s in live if stats[s]["online"]]
        problems = []
        if len(online) > 4:
            problems.append(f"{len(online)} players admitted: {[self.name(s) for s in online]}")
        if len(live) >= 4 and len(online) < 4:
            problems.append(f"only {len(online)} of {len(live)} players admitted: "
                            f"{[(self.name(s), stats[s]['why']) for s in live]}")
        self.events["session_full_seen"] = max(self.events.get("session_full_seen", 0),
                                               sum(1 for s in live if stats[s]["session_full"]))
        for s in live:
            if s not in online and len(online) >= 4 and not stats[s]["session_full"]:
                problems.append(f"{self.name(s)} waits without 'Session full' ({stats[s]['why']!r})")
        ids = {s: stats[s]["id"] for s in online}
        for s in online:
            roster = {p[0]: p for p in stats[s]["players"]}
            want = {ids[o]: o for o in online if o != s}
            if set(roster) != set(want):
                problems.append(f"{self.name(s)} roster {sorted(roster)} != online {sorted(want)}")
                continue
            for pid, o in want.items():
                if roster[pid][1] != stats[o]["area"] or roster[pid][3] != self.name(o):
                    problems.append(f"{self.name(s)} sees {self.name(o)} as {roster[pid]} (area {stats[o]['area']})")
        # Progress: identical views, which include every online player's own sends.
        views = {s: parse_pairs(stats[s]["flags"]) for s in online}
        chests = {s: parse_pairs(stats[s]["chests"]) for s in online}
        for s in online:
            for o in online:
                if o == s:
                    continue
                missing = {k: v for k, v in parse_pairs(stats[o]["flags_sent"]).items() if views[s].get(k, 0) & v != v}
                if missing:
                    problems.append(f"{self.name(s)} lacks {len(missing)} flags sent by {self.name(o)} "
                                    f"(e.g. {list(missing.items())[:3]})")
                miss_c = {k for k in parse_pairs(stats[o]["chests_sent"]) if k not in chests[s]}
                if miss_c:
                    problems.append(f"{self.name(s)} lacks chests {sorted(miss_c)[:5]} sent by {self.name(o)}")
        if online:
            ref = online[0]
            for s in online[1:]:
                if views[s] != views[ref]:
                    diff = {k for k in set(views[s]) | set(views[ref]) if views[s].get(k) != views[ref].get(k)}
                    problems.append(f"flag views differ between {self.name(ref)} and {self.name(s)} at {len(diff)} keys "
                                    f"(e.g. {[(hex(k), views[ref].get(k), views[s].get(k)) for k in sorted(diff)[:3]]})")
                if chests[s] != chests[ref]:
                    problems.append(f"chest views differ between {self.name(ref)} and {self.name(s)}")
        for s in online:
            if stats[s]["chest_conflicts"]:
                problems.append(f"{self.name(s)} saw {stats[s]['chest_conflicts']} conflicting chest items")
        # Pickups.
        for s in online:
            if stats[s]["claims_queued"]:
                problems.append(f"{self.name(s)} has {stats[s]['claims_queued']} pickup claims queued "
                                f"(oldest {stats[s]['claim_oldest']} ms)")
        by_area = {}
        for s in online:
            by_area.setdefault(stats[s]["area"], []).append(s)
        for area, members in by_area.items():
            sets = {s: (stats[s]["epoch"], tuple(sorted(stats[s]["consumed"]))) for s in members}
            if len(set(sets.values())) > 1:
                problems.append(f"area {area} consumed pickups differ: " +
                                "; ".join(f"{self.name(s)} id {ids[s]} epoch {e} n={len(c)} seen {stats[s]['epochs']}"
                                          for s, (e, c) in sets.items()))
            # Enemy motion: one owner, agreed, present, and the only sender.
            owners = {stats[s]["owner"] for s in members}
            if len(owners) != 1:
                problems.append(f"area {area} motion owners disagree: {[(self.name(s), stats[s]['owner']) for s in members]}")
                continue
            owner = owners.pop()
            if owner not in {ids[s] for s in members}:
                problems.append(f"area {area} motion owner {owner} is not a player there ({[ids[s] for s in members]})")
            for s in members:
                senders = {f for f, a in stats[s]["motion_from"] if a == area}
                if senders - {owner}:
                    problems.append(f"{self.name(s)} got area {area} motion from {sorted(senders)} (owner {owner})")
                if len(members) > 1 and ids[s] != owner and owner not in senders:
                    problems.append(f"{self.name(s)} gets no motion from owner {owner} in area {area}")
            if len(members) > 1 and not any(stats[s]["motion_foreign"] == 0 for s in members):
                pass  # foreign-area movement is checked by the queue-level tests; counted for the report only
        return problems

    def static_checks(self):
        """Checks that do not need convergence: memory, queues, notices."""
        live = self.live()
        stats = {s: self.agents[s].last for s in live}
        for s in live:
            st = stats[s]
            if st["heap"] > HEAP_MAX:
                self.violation(f"{self.name(s)} heap {st['heap']} bytes")
            if st["queued"] > QUEUE_MAX:
                self.violation(f"{self.name(s)} send queue {st['queued']} bytes after settling")
            if st["claims_dropped"]:
                pass  # the bridge's 256-slot queue was full: native claims are simply not shared
        if self.backend == "host":
            heap = json.loads(self.backend_proc.command("stats"))["heap"]
            if heap > HEAP_MAX:
                self.violation(f"host heap {heap} bytes")
        else:
            rss = rss_bytes(self.backend_proc.p.pid)
            if rss > RELAY_RSS_MAX:
                self.violation(f"relay RSS {rss} bytes")
            relay = json.loads(self.backend_proc.command("stats"))
            self.events["relay_queue_max"] = max(self.events.get("relay_queue_max", 0), relay["queue_max"])
            if relay["queue_max"] > RELAY_QUEUE_MAX:
                self.violation(f"relay queued {relay['queue_max']} bytes for one player (C host bound: 128 KiB)")
            if relay["heap"] > HEAP_MAX:
                self.violation(f"relay heap {relay['heap']} bytes")
        # False "joined" notices: an observer can announce a player at most once per admission of
        # that player by the backend (a WELCOME, even one a fault kept from reaching the client);
        # a player that was never admitted is never announced.
        with self.tcp.lock:
            total = dict(self.tcp.welcomes)
        for s in live:
            per = {}
            for _, name, _ in stats[s]["joined"]:
                per[name] = per.get(name, 0) + 1
            self.events["joined_notices"] = self.events.get("joined_notices", 0) + sum(per.values())
            for name, n in per.items():
                if not total.get(name):
                    self.violation(f"{self.name(s)} announced {name!r} joined, but the backend never admitted it")
                elif n > total[name]:
                    self.violation(f"{self.name(s)} announced {name} joined {n} times; the backend admitted it "
                                   f"only {total[name]} time(s)")
        for s in live:
            st = stats[s]
            if not st["online"]:
                continue
            for p in st["players"]:
                slot = int(p[3].split()[-1]) - 1 if p[3].startswith("Soak ") else -1
                if slot < 0 or not self.agents[slot] or not self.agents[slot].last.get("online"):
                    self.violation(f"{self.name(s)} lists {p} who is not an admitted player")

    def drain_check(self):
        for name, n in self.tcp.take_drains():
            self.events["max_deaf_backlog"] = max(self.events.get("max_deaf_backlog", 0), n)
            # Node writes straight into kernel socket buffers (megabytes on loopback), so for the
            # relay this proxy-side figure includes the kernel; its own queue is gauged directly
            # (relay_queue_max in static_checks).
            if self.backend == "host" and n > DEAF_BACKLOG_MAX:
                self.violation(f"{self.backend} queued {n} bytes for {name} while it did not read "
                               f"(the C host releases such a reader at 128 KiB)")

    def flood_check(self):
        if not self.flooding:
            return
        refused = sum(self.agents[s].last.get("refusals", 0) for s in self.live())
        pinned = [s for s in self.live() if self.agents[s].pinned_until > 0]
        self.events["refusals_seen"] = self.events.get("refusals_seen", 0) + refused
        # A reconnect (new handshake generation) clears the bridge's claims, like the native bridge.
        intact = len(pinned) >= 2 and all(self.agents[s].last["online"] and self.agents[s].last["gen"] == self.agents[s].flood_gen
                                          for s in pinned)
        if intact and not refused:
            self.violation(f"pickup flood in area(s) {sorted(self.flood_areas)} past 256 receipts drew no refusal")
        for s in pinned:
            self.agents[s].pinned_until = 0
        self.flooding = False
        self.flood_areas.clear()

    def run(self):
        self.start_backend()
        try:
            for slot in range(SLOTS):
                self.join(slot)
            # Round 0: five players for four slots. One must wait with "Session full", unseen.
            self.settle_and_check()
            if not self.events.get("session_full_seen"):
                self.violation("five players joined but nobody was refused with 'Session full'")
            end = time.monotonic() + self.seconds
            round_s = min(20.0, max(6.0, self.seconds / 3))
            while time.monotonic() < end:
                round_end = min(end, time.monotonic() + round_s)
                while time.monotonic() < round_end:
                    self.check_processes()
                    self.chaos_event()
                    time.sleep(self.rng.uniform(0.02, 0.25))
                self.settle_and_check()
                self.flood_check()
                self.drain_check()
                if len(self.violations) > 40:
                    break
            if not self.events.get("udp_active_samples"):
                self.violation(f"no player ever reported UDP movement active through the {self.backend}")
        finally:
            self.shutdown()
        return not self.violations

    def shutdown(self):
        if getattr(self, "down", False):
            return
        self.down = True
        for slot in self.live():
            a = self.agents[slot]
            if a.alive():
                problem = a.quit()
                if problem:
                    self.violation(problem)
            self.check_sanitizer(a)
            self.agents[slot] = None
        if self.tcp:
            self.tcp.close()
        if self.udp:
            self.udp.close()
        if self.backend_proc:
            proc = self.backend_proc
            proc.expected_exit = True
            try:
                proc.p.stdin.close()
            except OSError:
                pass
            try:
                proc.p.wait(timeout=20)
            except subprocess.TimeoutExpired:
                proc.p.kill()
                proc.p.wait()
                self.violation(f"{self.backend} did not stop")
            for t in proc.threads:
                t.join(timeout=5)
            if self.backend == "host" and proc.p.returncode != 0:
                self.violation(f"host exited {proc.p.returncode}: {proc.errors[-10:]}")
            self.check_sanitizer(proc)
        if self.state_dir:
            shutil.rmtree(self.state_dir, ignore_errors=True)


def main():
    global quiet
    ap = argparse.ArgumentParser()
    ap.add_argument("--backend", choices=["host", "relay", "both"], default="both")
    ap.add_argument("--seconds", type=float, default=30)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--quiet", action="store_true")
    ap.add_argument("--relay-restart", choices=["off", "memory", "state"], default="off")
    args = ap.parse_args()
    quiet = args.quiet
    backends = ["host", "relay"] if args.backend == "both" else [args.backend]
    ok = True
    for backend in backends:
        # Long runs are split into sessions (fresh backend and players): progress views saturate
        # after a couple of minutes, which would hide later divergence.
        total = args.seconds / len(backends)
        sessions = max(1, round(total / SESSION_S))
        for session in range(sessions):
            seed = args.seed if session == 0 else args.seed * 1000 + session
            soak = Soak(backend, seed, total / sessions, args.relay_restart)
            try:
                soak.run()
            except RuntimeError as e:
                soak.violation(f"harness: {e}")
                soak.shutdown()
            ok &= not soak.violations
            print(f"soak4 {backend} seed {seed}: {soak.rounds} rounds in {total / sessions:.0f} s, "
                  f"events {json.dumps(soak.events, sort_keys=True)}, proxy {soak.tcp.counts if soak.tcp else {}}: "
                  f"{'PASS' if not soak.violations else f'FAIL ({len(soak.violations)})'}", flush=True)
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
