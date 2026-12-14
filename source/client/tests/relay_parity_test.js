// SPDX-License-Identifier: MIT
// Relay parity: the same scripted frame sequences run against the built-in C host (a
// host_fixture binary built from the client sources) and the standalone Node relay
// (server/relay.js). For the optional SKEL 0x12, ENEMY_ANIM 0x35 and object messages
// 0x32/0x34/0x36, every receiver must get the same frames in the same order, byte for byte
// (sender IDs are mapped to player names). The same holds for FLAG merging, CHEST/FLAG/POSE
// world replay order, PICKUP 0x33 receipts, reconnect/rejoin state and fatal ERROR replies.
// Backpressure is compared by property, since both thresholds sit behind kernel socket buffers.
// Optional UDP movement (0x08/0x09/0x0a and SSU1 datagrams) runs the same way: offer, probe/ready,
// epochs, area scope, rejected datagrams, NAT rebinding and token replacement must give every
// receiver the same datagrams (sequence numbers included) and TCP frames; budget starvation and
// its TCP spills are compared by property.
// Usage: node tests/relay_parity_test.js build/host_fixture
// SST_PARITY_ONLY=<name part> runs matching scenarios only; SST_PARITY_TRACE=1 prints the host traces.
'use strict';
const assert = require('assert');
const net = require('net');
const dgram = require('dgram');
const path = require('path');
const { spawn } = require('child_process');
// SST_RELAY_JS lets a reviewer point the same script at another relay build.
const { createRelay, PROTO, frame, strBuf, udpPack, udpCrc } = require(process.env.SST_RELAY_JS ? path.resolve(process.env.SST_RELAY_JS) : path.join(__dirname, '../../server/relay.js'));

const HELLO = 0x01, WELCOME = 0x02, JOIN = 0x03, LEAVE = 0x04, ERROR = 0x05, PING = 0x06, PONG = 0x07, SCENE = 0x10, POSE = 0x11,
  SKEL = 0x12, FLAG = 0x20, WORLD_REQUEST = 0x21, RESYNC = 0x22, CHEST = 0x23, WORLD_DONE = 0x24, ENEMY = 0x30,
  MOTION = 0x31, PROP = 0x32, PICKUP = 0x33, PROPS_ALL = 0x34, ANIM = 0x35, PROP_EVENT = 0x36;
const UDP_OFFER = 0x08, UDP_READY = 0x09, UDP_SCENE = 0x0a;
const COMPARED = new Set([ERROR, SKEL, PROP, PROPS_ALL, ANIM, PROP_EVENT]);
// PICKUP and WORLD_DONE are host-originated without a sender ID prefix.
const FORWARDED = new Set([UDP_SCENE, SCENE, POSE, SKEL, FLAG, RESYNC, CHEST, ENEMY, MOTION, PROP, PROPS_ALL, ANIM, PROP_EVENT]);
const ROOM = 'room', TEAM = 'team';
const fixture = process.argv[2] ? path.resolve(process.argv[2]) : path.join(__dirname, '../build/host_fixture');
const wait = ms => new Promise(r => setTimeout(r, ms));

// ---- backends
function startHost(room = ROOM) {
  return new Promise((resolve, reject) => {
    const child = spawn(fixture, ['0', room], { stdio: ['pipe', 'pipe', 'pipe'] });
    let out = '', err = '', started = false;
    const exited = new Promise(r => child.on('exit', (code, signal) => r({ code, signal })));
    child.stderr.on('data', d => { err += d; });
    child.stdout.on('data', d => {
      out += d;
      const m = /^(\d+)\n/.exec(out);
      if (m && !started) {
        started = true;
        resolve({ name: 'C host', port: Number(m[1]), async stop() {
          child.stdin.end();
          const { code, signal } = await exited;
          if (code !== 0 || /AddressSanitizer|runtime error|LeakSanitizer/.test(err))
            throw new Error(`host fixture exit ${code} ${signal || ''}\n${err}`);
        } });
      }
    });
    child.on('error', reject);
    exited.then(({ code }) => { if (!started) reject(new Error(`host fixture failed (${code}): ${err}`)); });
  });
}
async function startRelay() {
  // Port 0 picks a free TCP port; retry until its UDP twin is free too, like the host normally gets.
  for (let attempt = 0; ; attempt++) {
    const relay = createRelay();
    const { port, udp } = await relay.listen(0, '127.0.0.1');
    if (!udp && attempt < 16) { await new Promise(r => relay.server.close(r)); continue; }
    return { name: 'Node relay', port, async stop() { await new Promise(r => relay.server.close(r)); } };
  }
}

// ---- raw protocol peers
function connect(port, name, session, team = TEAM, room = ROOM) {
  return new Promise((resolve, reject) => {
    const c = { name, sock: null, frames: [], buf: Buffer.alloc(0), closed: false, waiters: [], id: 0 };
    c.done = new Promise(r => { c.onClose = r; });
    c.sock = net.connect(port, '127.0.0.1', () => {
      c.sock.setNoDelay(true);
      const hello = Buffer.alloc(2); hello.writeUInt16LE(PROTO);
      // A Buffer name goes out byte for byte (strBuf would already trim an incomplete character).
      const raw = s => Buffer.isBuffer(s) ? Buffer.concat([Buffer.from([s.length]), s]) : strBuf(s);
      c.sock.write(frame(HELLO, hello, raw(name), strBuf(room), raw(team), Buffer.alloc(16, session)));
    });
    c.sock.on('data', chunk => {
      c.buf = Buffer.concat([c.buf, chunk]);
      while (c.buf.length >= 4 && c.buf.length >= 4 + c.buf.readUInt32LE(0)) {
        const len = c.buf.readUInt32LE(0);
        const f = { type: c.buf[4], body: Buffer.from(c.buf.subarray(5, 4 + len)), at: performance.now() };
        c.buf = c.buf.subarray(4 + len);
        c.frames.push(f);
        if (f.type === WELCOME && !c.id) { c.id = f.body.readUInt16LE(0); resolve(c); }
        c.waiters = c.waiters.filter(w => !w(f));
      }
    });
    c.sock.on('close', () => { c.closed = true; c.onClose(); if (!c.id) reject(new Error(`${name} refused`)); });
    c.sock.on('error', () => {});
  });
}
function until(c, match, ms = 5000) {
  return new Promise((resolve, reject) => {
    const t = setTimeout(() => reject(new Error(`${c.name}: timed out waiting`)), ms);
    c.waiters.push(f => { if (!match(f)) return false; clearTimeout(t); resolve(f); return true; });
  });
}
let token = 1;
function ping(c) {
  if (c.closed) return Promise.resolve();
  const b = Buffer.alloc(4); b.writeUInt32LE(token++);
  const done = until(c, f => f.type === PONG && f.body.equals(b));
  c.sock.write(frame(PING, b));
  return done;
}

// ---- bodies
function pose({ tick = 100, flags = 0x20, health = 24 } = {}) {
  const b = Buffer.alloc(36); b.writeUInt32LE(tick, 0); b.writeUInt16LE(health, 30); b[32] = 24; b[34] = flags;
  return b;
}
function scene(stage, room, layer, entrance = 0) { return Buffer.concat([strBuf(stage), Buffer.from([room, layer, entrance])]); }
function skel(n, marker) {
  const b = Buffer.alloc(n);
  for (let i = 0; i < n; i++) b[i] = (i * 7 + marker) & 0xff;
  return b;
}
function enemy({ stage = 'D100', room = 2, layer = 0, seq = 1 } = {}) {
  const d = Buffer.alloc(19); d.writeUInt16LE(42, 0); d.writeUInt16LE(0x16d, 2); d.writeUInt32LE(seq, 8); d[18] = 0;
  return Buffer.concat([strBuf(stage), Buffer.from([room, layer]), d]);
}
function motion({ stage = 'D100', room = 2, layer = 0, profile = 0x16d, seq = 1 } = {}) {
  const d = Buffer.alloc(44);
  d.writeUInt16LE(42, 0); d.writeUInt16LE(profile, 2); d.writeUInt32LE(123, 4); d.writeUInt32LE(seq, 8);
  d.writeUInt16LE(profile, 12); [100, 200, 300].forEach((v, i) => d.writeFloatLE(v, 14 + 4 * i));
  [1, 2, 3].forEach((v, i) => d.writeFloatLE(v, 32 + 4 * i));
  return Buffer.concat([strBuf(stage), Buffer.from([room, layer]), d]);
}
function anim({ stage = 'D100', room = 2, layer = 0, profile = 0x16d, clip = 0x1000, frameAt = 3, length = 60, speed = 30, rate = 0, mode = 0, seq = 1 } = {}) {
  const d = Buffer.alloc(41);
  d.writeUInt16LE(42, 0); d.writeUInt16LE(profile, 2); d.writeUInt32LE(123, 4);
  d.writeUInt32LE(seq, 8); d.writeUInt16LE(profile, 12);
  d.writeUInt32LE(0x51, 14); d[18] = 1; d.writeUInt32LE(clip, 19); d[23] = 2; d[24] = mode;
  d.writeFloatLE(frameAt, 25); d.writeFloatLE(length, 29); d.writeFloatLE(speed, 33); d.writeFloatLE(rate, 37);
  return Buffer.concat([strBuf(stage), Buffer.from([room, layer]), d]);
}
// Pickup request 0x33 (direction 0): placed class0 by default; placed 0xffff + token for a drop.
function pickup({ stage = 'F001r', room = 1, layer = 1, entrance = 5, placed = 5, params = (255 << 10) | 2, item = 2, seq = 1, token = 0n } = {}) {
  const t = Buffer.alloc(23);
  t.writeUInt16LE(placed, 0); t.writeUInt32LE(params >>> 0, 2); t.writeUInt16LE(item, 6); t.writeUInt32LE(seq >>> 0, 8);
  t.writeBigUInt64LE(BigInt(token), 12);
  return Buffer.concat([Buffer.from([0]), strBuf(stage), Buffer.from([room, layer, entrance]), t.subarray(0, 20)]);
}
const flag = (kind, index, value) => Buffer.from([kind, index & 0xff, index >> 8, value]);
const chest = (index, item) => { const b = Buffer.alloc(4); b.writeUInt16LE(index, 0); b.writeUInt16LE(item, 2); return b; };
const PH = { CARRY: 1, PLACE: 2, THROW: 3, BREAK: 4, DROP: 5, REVOKE: 6 };
function prop(phase, seq, { stage = 'F001r', room = 1, layer = 1, entrance = 5, placed = 9, profile = 0x1f1, params = 0,
  keyRoom = room, keyLayer = layer, tick = 100, matrix = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0], pos = [0, 0, 0],
  origin = [0, 0, 0], velocity = phase === PH.THROW ? [400, 0, 0] : null, holder = phase === PH.REVOKE ? 3 : null } = {}) {
  const n = stage.length, b = Buffer.alloc(103 + n);
  let o = 0;
  b[o++] = n; b.write(stage, o, 'latin1'); o += n;
  b[o++] = room; b[o++] = layer; b[o++] = entrance;
  b.writeUInt16LE(placed, o); o += 2; b.writeUInt16LE(profile, o); o += 2; b.writeUInt32LE(params >>> 0, o); o += 4;
  b[o++] = keyRoom; b[o++] = keyLayer;
  b.writeUInt32LE(seq >>> 0, o); o += 4; b[o++] = phase; b.writeUInt32LE(tick >>> 0, o); o += 4;
  for (const v of origin) { b.writeFloatLE(v, o); o += 4; }
  b.writeInt16LE(0x123, o); o += 2;
  for (const v of matrix) { b.writeFloatLE(v, o); o += 4; }
  for (const v of pos) { b.writeFloatLE(v, o); o += 4; }
  for (let i = 0; i < 3; i++) { b.writeInt16LE(i * 100, o); o += 2; }
  const tail = [];
  if (velocity) { const t = Buffer.alloc(12); velocity.forEach((v, i) => t.writeFloatLE(v, 4 * i)); tail.push(t); }
  if (holder !== null) { const t = Buffer.alloc(2); t.writeUInt16LE(holder); tail.push(t); }
  return Buffer.concat([b, ...tail]);
}

// ---- scenario context
class Session {
  constructor(backend) { this.backend = backend; this.peers = new Map(); this.byId = new Map([[0, 'host']]); this.session = 1; this.sessions = new Map(); }
  async join(...names) { // sequential, so both backends hand out identical IDs
    for (const name of names) await this.joinRoom(name, ROOM);
  }
  async joinRoom(name, room) {
    const session = this.sessions.get(name) ?? this.session++;
    const c = await connect(this.backend.port, name, session, TEAM, room);
    this.sessions.set(name, session); this.peers.set(name, c); this.byId.set(c.id, name);
  }
  // Same session again: replaces a live connection (kept as `alias`) or rejoins after a disconnect.
  async rejoin(name, alias) {
    const old = this.peer(name);
    if (alias) this.peers.set(alias, old);
    await this.joinRoom(name, ROOM);
    if (alias && !old.closed) await old.done;
  }
  // A malformed frame: the built-in host answers ERROR(reason) and closes.
  async fatal(name, type, body) {
    const c = this.peer(name); c.sock.write(frame(type, body));
    await Promise.race([c.done, wait(1500)]);
  }
  // Tagged WORLD_REQUEST: the host's flag replay is incremental, so wait for its WORLD_DONE.
  async request(name, tag) {
    const c = this.peer(name), b = Buffer.alloc(4); b.writeUInt32LE(tag);
    const done = until(c, f => f.type === WORLD_DONE && f.body.equals(b), 3000).catch(() => {});
    c.sock.write(frame(WORLD_REQUEST, b)); await done; await ping(c);
  }
  // A join the backend refuses (ERROR then close), stored as `alias` for the trace; the session
  // is kept so a later join(name) is the same client retrying.
  async refused(name, alias) {
    const session = this.sessions.get(name) ?? this.session++;
    this.sessions.set(name, session);
    const probe = await new Promise(resolve => {
      const sock = net.connect(this.backend.port, '127.0.0.1', () => {
        const hello = Buffer.alloc(2); hello.writeUInt16LE(PROTO);
        sock.write(frame(HELLO, hello, strBuf(name), strBuf(ROOM), strBuf(TEAM), Buffer.alloc(16, session)));
      });
      let buf = Buffer.alloc(0); const frames = [];
      sock.on('data', d => { buf = Buffer.concat([buf, d]); });
      sock.on('error', () => {});
      sock.on('close', () => {
        while (buf.length >= 4 && buf.length >= 4 + buf.readUInt32LE(0)) {
          const len = buf.readUInt32LE(0); frames.push({ type: buf[4], body: Buffer.from(buf.subarray(5, 4 + len)) }); buf = buf.subarray(4 + len);
        }
        resolve({ name, frames, closed: true, id: 0, sock });
      });
    });
    assert.ok(probe.frames.every(f => f.type !== WELCOME), `${name} was admitted`);
    this.peers.set(alias, probe);
  }
  peer(name) { return this.peers.get(name); }
  // Writes one frame and waits for the host to have processed it, so sends from different
  // peers keep the script's order on both backends.
  async send(name, type, body) { const c = this.peer(name); c.sock.write(frame(type, body)); await ping(c); }
  async burst(name, type, bodies) { const c = this.peer(name); for (const b of bodies) c.sock.write(frame(type, b)); await ping(c); }
  async place(name, stage, room, layer, entrance = 0) { await this.send(name, SCENE, scene(stage, room, layer, entrance)); }
  async pose(name, opts) { await this.send(name, POSE, pose(opts)); }
  // Round 1: every earlier frame is processed. Round 2: every receiver has read what that queued.
  async sync() {
    const live = [...this.peers.values()].filter(c => !c.closed);
    await Promise.all(live.map(ping)); await Promise.all(live.map(ping));
  }
  async disconnect(name) {
    const c = this.peer(name), id = c.id;
    const others = [...this.peers.values()].filter(o => o !== c && !o.closed);
    const left = others.map(o => until(o, f => f.type === LEAVE && f.body.readUInt16LE(0) === id));
    c.sock.end();
    await Promise.all(left);
  }
  trace(compared = COMPARED) {
    const out = {};
    for (const [name, c] of this.peers) {
      out[name] = c.frames.filter(f => compared.has(f.type)).map(f => {
        if (!FORWARDED.has(f.type)) return `${f.type.toString(16)} ${f.body.toString('hex')}`;
        const from = this.byId.get(f.body.readUInt16LE(0)) ?? `#${f.body.readUInt16LE(0)}`;
        return `${f.type.toString(16)} from=${from} ${f.body.subarray(2).toString('hex')}`;
      });
      out[name].push(c.closed ? 'closed' : 'open');
    }
    return out;
  }
  ids() { return Object.fromEntries([...this.peers].map(([n, c]) => [n, c.id])); }
  close() { for (const c of this.peers.values()) { c.sock.destroy(); for (const u of c.udps || []) u.close(); } }

  // ---- optional UDP movement, driven like sst_net.c (one tx sequence for probes and movement)
  async udpUp(name) { // the private offer, a probe answered on this socket, then UDP_READY over TCP
    const c = this.peer(name);
    await offer(c);
    c.udp = await udpOpen(c);
    const nonce = await this.probe(name);
    assert.ok(nonce, `${this.backend.name}: ${name} got no probe answer`);
    await this.send(name, UDP_READY, u32(nonce));
  }
  // A probe from `sock` (default: the current socket). Resolves to the nonce once answered, or 0.
  async probe(name, { sock, token, gap = true, answer = true } = {}) {
    const c = this.peer(name);
    if (gap) await wait(Math.max(0, 120 - (Date.now() - (c.probeAt || 0)))); // host: >= 100 ms apart
    const nonce = c.nonce = (c.nonce || 0) + 1, from = sock || c.udp;
    const heard = answer ? udpUntil(c, d => d.type === 0 && d.sock === from && d.body.readUInt32LE(0) === nonce, 1500).then(() => nonce, () => 0)
      : Promise.resolve(0);
    c.probeAt = Date.now();
    await udpWrite(this.backend.port, from, udpPack(token || c.token, ++c.useq, 0, u32(nonce)));
    return heard;
  }
  async udpScene(name) { // UDP_SCENE barrier: the reply carries this player's epoch
    const c = this.peer(name), cookie = c.cookie = (c.cookie || 0) + 1;
    const reply = until(c, f => f.type === UDP_SCENE && f.body.readUInt16LE(0) === c.id && f.body.readUInt32LE(2) === cookie);
    c.sock.write(frame(UDP_SCENE, u32(cookie)));
    c.epoch = (await reply).body.readUInt32LE(6);
    await this.sync();
  }
  // A movement datagram: u32 sender epoch + POSE/MOTION body. Returns the bytes sent.
  async udpMove(name, type, body, { epoch, sock, token, seq, settle = true } = {}) {
    const c = this.peer(name);
    const bytes = udpPack(token || c.token, seq ?? ++c.useq, type, Buffer.concat([u32(epoch ?? c.epoch), body]));
    await udpWrite(this.backend.port, sock || c.udp, bytes);
    if (settle) await this.flush();
    return bytes;
  }
  async udpRaw(name, bytes, sock) { await udpWrite(this.backend.port, sock || this.peer(name).udp, bytes); await this.flush(); }
  // UDP has no in-band barrier: TCP pings settle the backend, a short wait the loopback datagrams.
  async flush() { await this.sync(); await wait(25); await this.sync(); }
  udpTrace() {
    const out = {};
    for (const [name, c] of this.peers) {
      if (!c.dgrams) continue;
      out[name] = c.dgrams.map(d => {
        const where = d.sock === c.udp ? '' : ` sock=${c.udps.indexOf(d.sock)}`;
        if (!d.type) return `0 seq=${d.seq}${where} ${d.body.toString('hex')}`;
        const from = this.byId.get(d.body.readUInt16LE(0)) ?? `#${d.body.readUInt16LE(0)}`;
        return `${d.type.toString(16)} seq=${d.seq}${where} from=${from} ${d.body.subarray(2).toString('hex')}`;
      });
      out[name].push(`rejected=${c.rejected}`);
    }
    return out;
  }
}
const u32 = v => { const b = Buffer.alloc(4); b.writeUInt32LE(v >>> 0); return b; };
async function offer(c) {
  const f = c.frames.find(x => x.type === UDP_OFFER) || await until(c, x => x.type === UDP_OFFER, 2000);
  assert.strictEqual(f.body.length, 16);
  c.token = f.body; c.useq = c.useq || 0;
  return f.body;
}
// A client datagram socket. Only datagrams carrying this connection's token and a valid CRC count;
// anything else is tallied as rejected (it would be a reflection or a corrupt answer).
function udpOpen(c, address = '127.0.0.1') {
  return new Promise((resolve, reject) => {
    const u = dgram.createSocket('udp4');
    c.dgrams = c.dgrams || []; c.udps = c.udps || []; c.udpWaiters = c.udpWaiters || []; c.rejected = c.rejected || 0;
    u.on('message', m => {
      if (m.length < 29 || m.length > 192 || m.toString('latin1', 0, 4) !== 'SSU1' || !m.subarray(4, 20).equals(c.token) ||
        m.readUInt32LE(25) !== udpCrc(m)) { c.rejected++; return; }
      const d = { sock: u, type: m[24], seq: m.readUInt32LE(20), body: Buffer.from(m.subarray(29)), at: performance.now() };
      c.dgrams.push(d);
      c.udpWaiters = c.udpWaiters.filter(w => !w(d));
    });
    u.on('error', reject);
    u.bind(0, address, () => { c.udps.push(u); resolve(u); });
  });
}
function udpUntil(c, match, ms = 2000) {
  return new Promise((resolve, reject) => {
    const t = setTimeout(() => reject(new Error(`${c.name}: no datagram`)), ms);
    c.udpWaiters.push(d => { if (!match(d)) return false; clearTimeout(t); resolve(d); return true; });
  });
}
const udpWrite = (port, sock, bytes) => new Promise(r => sock.send(bytes, port, '127.0.0.1', () => r()));
const udpCount = (lines, type, from) => lines.filter(l => l.startsWith(`${type.toString(16)} seq=`) && (!from || l.includes(` from=${from} `))).length;
const count = (lines, type, from) => lines.filter(l => l.startsWith(`${type.toString(16)} `) && (!from || l.includes(` from=${from} `))).length;
const phaseOf = line => { // phase byte of a forwarded prop body in a trace line
  const hex = line.split(' ')[2], b = Buffer.from(hex, 'hex');
  return b[b[0] + 18];
};

// ---- scenarios: same script on both backends; `check` sanity-checks the shared trace so a
// scenario cannot pass by both sides delivering nothing.
const scenarios = [
  { name: 'POSE/ENEMY/MOTION exact stage+room+layer scope, late-join pose replay', compare: new Set([POSE, ENEMY, MOTION]), async run(s) {
    await s.join('A', 'B', 'C', 'D');
    await s.place('A', 'D100', 2, 0); await s.place('B', 'D100', 2, 0, 4); // entrance is not area identity
    await s.place('C', 'D100', 3, 0); await s.place('D', 'D100', 2, 1);    // same stage: other room / layer
    for (const n of ['A', 'B', 'C', 'D']) await s.pose(n, { tick: 100 + n.charCodeAt(0) });
    await s.send('A', ENEMY, enemy());
    await s.send('A', MOTION, motion());                   // A: lowest eligible ID in its area
    await s.send('B', MOTION, motion({ seq: 2 }));        // not the owner
    await s.send('C', MOTION, motion({ room: 3 }));       // alone in its room: owns it
    await s.send('A', ENEMY, enemy({ room: 3, seq: 2 })); // not the sender's area: dropped
    await s.disconnect('D');
    for (const n of ['A', 'B', 'C']) await s.pose(n, { tick: 100 + n.charCodeAt(0) }); // fresh (< 1 s) at join
    await s.join('E');                                     // fresh poses of every area replayed on join
    for (const n of ['A', 'B', 'C', 'E']) await s.place(n, 'D', 2, 0);
    for (const n of ['B', 'A']) await s.pose(n);
    await s.send('A', MOTION, motion({ stage: 'D', seq: 3 })); // one-character stage
    await s.sync();
  }, check(t) {
    assert.strictEqual(count(t.B, POSE, 'A'), 3);
    const first = (l, from, tick) => l.filter(x => x.startsWith(`11 from=${from} ${tick}`)).length; // first-area poses
    assert.strictEqual(first(t.C, 'A', 'a5') + first(t.D, 'A', 'a5') + first(t.A, 'C', 'a7') + first(t.A, 'D', 'a8'), 0);
    assert.strictEqual(count(t.B, ENEMY, 'A'), 1);
    assert.strictEqual(count(t.C, ENEMY) + count(t.D, ENEMY), 0);
    assert.strictEqual(count(t.B, MOTION, 'A'), 2);
    assert.strictEqual(count(t.A, MOTION) + count(t.D, MOTION), 0);
    assert.strictEqual(count(t.C, MOTION), 1);              // only A's, once all share stage 'D'
    assert.strictEqual(count(t.E, POSE), 3 + 2);
    assert.strictEqual(count(t.E, MOTION, 'A'), 1);
  } },
  { name: 'SKEL 0x12 area scope, pose gate, size limits', async run(s) {
    await s.join('A', 'B', 'C', 'D');
    await s.place('A', 'F001r', 1, 1); await s.place('B', 'F001r', 1, 1);
    await s.place('C', 'F001r', 2, 1); await s.place('D', 'F001r', 1, 2);
    await s.send('A', SKEL, skel(64, 1)); // before the sender's first pose in the area: dropped
    for (const n of ['A', 'B', 'C', 'D']) await s.pose(n);
    for (const [n, m] of [[6, 2], [7, 3], [510, 4], [511, 5], [0, 6]]) await s.send('A', SKEL, skel(n, m));
    await s.send('C', SKEL, skel(100, 7)); // alone in its room
    await s.place('A', 'F001r', 1, 1, 3);  // re-announced scene clears the pose
    await s.send('A', SKEL, skel(64, 8));
    await s.pose('A'); await s.send('A', SKEL, skel(64, 9));
    await s.sync();
  }, check(t) {
    assert.strictEqual(count(t.B, SKEL, 'A'), 3);
    assert.strictEqual(count(t.C, SKEL) + count(t.D, SKEL) + count(t.A, SKEL), 0);
  } },
  { name: 'ENEMY_ANIM 0x35 owner, validation, stale owner handoff', async run(s) {
    await s.join('A', 'B', 'C');
    for (const n of ['A', 'B', 'C']) { await s.place(n, 'D100', 2, 0); await s.pose(n); }
    await s.send('A', ANIM, anim());
    await s.send('B', ANIM, anim({ seq: 2 }));                       // not the owner
    const bad = [anim({ room: 3 }), anim({ profile: 0x1f0 }), anim({ frameAt: 70 }), anim({ speed: NaN }),
      anim({ mode: 5 }), anim({ speed: 601 }), anim({ clip: 0 }), anim({ clip: 0, frameAt: 0, length: 0, speed: 1 }),
      anim({ frameAt: 0, length: 0 }), anim({ length: 70000, frameAt: 1 }), anim({ stage: 'F403' }),
      anim({ rate: 0.2 }), anim({ rate: 4.5 }), anim({ rate: -1 }), anim({ rate: NaN }), anim({ rate: Infinity }),
      anim({ clip: 0, frameAt: 0, length: 0, speed: 0, rate: 1 }), anim().subarray(0, anim().length - 4),
      Buffer.from([4, 0x44]), Buffer.alloc(0), Buffer.concat([anim(), Buffer.from([0])])];
    for (const b of bad) await s.send('A', ANIM, b);
    await s.send('A', ANIM, anim({ clip: 0, frameAt: 0, length: 0, speed: 0, seq: 3 })); // unknown clip: valid
    await s.send('A', ANIM, anim({ frameAt: 60, seq: 4, rate: 1.07 })); // frame at clip end, native rate
    await s.pose('A', { flags: 0x60 });                              // owner enters an event state
    await s.send('B', ANIM, anim({ seq: 5 }));                       // B is now the lowest eligible
    await s.pose('A');
    await s.send('B', ANIM, anim({ seq: 6 }));                       // A is back: B dropped
    await wait(1600); await s.pose('B'); await s.pose('C');          // A's pose goes stale
    await s.send('B', ANIM, anim({ seq: 7 }));
    // A one-character stage is a valid area for the host codec.
    for (const n of ['A', 'B', 'C']) { await s.place(n, 'D', 2, 0); await s.pose(n); }
    await s.send('A', ANIM, anim({ stage: 'D', seq: 8 }));
    await s.sync();
  }, check(t) {
    assert.strictEqual(count(t.C, ANIM, 'A'), 4);
    assert.strictEqual(count(t.C, ANIM, 'B'), 2);
    assert.strictEqual(count(t.B, ANIM), 4);
  } },
  { name: 'PROP_EVENT 0x36 forwarding, gates, forged phases, tombstone', async run(s) {
    await s.join('A', 'B', 'C', 'D');
    for (const n of ['A', 'B', 'C']) await s.place(n, 'F001r', 1, 1, 5);
    await s.place('D', 'F001r', 2, 1);
    for (const n of ['A', 'B', 'C', 'D']) await s.pose(n);
    await s.send('A', PROPS_ALL, prop(PH.CARRY, 1));
    await s.send('A', PROP, prop(PH.CARRY, 2, { profile: 0x1f0, placed: 3 }));
    await s.send('A', PROP_EVENT, prop(PH.THROW, 3));
    // Ignored, never fatal: junk, truncated, forged host phases, bad velocity, wrong tail,
    // out-of-area, profile not reviewed, legacy phase on 0x36, oversize.
    const ignored = [Buffer.from([1, 2, 3]), prop(PH.THROW, 4).subarray(0, 110), prop(PH.REVOKE, 4, { holder: 1 }),
      prop(PH.PLACE, 4), prop(PH.THROW, 4, { velocity: [3001, 0, 0] }), prop(PH.THROW, 4, { velocity: [NaN, 0, 0] }),
      Buffer.concat([prop(PH.BREAK, 4), Buffer.alloc(2)]), prop(PH.THROW, 4, { room: 2, keyRoom: 2 }),
      prop(PH.THROW, 4, { profile: 0x1f2 }), prop(PH.CARRY, 4), prop(PH.THROW, 4, { pos: [3001, 0, 0] }),
      prop(PH.BREAK, 4, { matrix: [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, 0] }), Buffer.alloc(123, 5),
      prop(PH.THROW, 4, { stage: 'F001r', tick: 200 }), prop(PH.THROW, 4, { keyLayer: 0 })];
    for (const b of ignored) await s.send('A', PROP_EVENT, b);
    await s.send('A', PROP_EVENT, prop(PH.THROW, 5, { pos: [1500, 0, 0], matrix: [0, -1, 0, 1500, 1, 0, 0, 0, 0, 0, 1, 0], velocity: [0, 2999, 0] }));
    await s.pose('B', { flags: 0x60 });
    await s.send('B', PROP_EVENT, prop(PH.THROW, 1, { placed: 7 }));   // event state: THROW not eligible
    await s.pose('B');
    await s.send('A', PROP_EVENT, prop(PH.BREAK, 6));
    await s.send('B', PROPS_ALL, prop(PH.CARRY, 2));                    // tombstoned key: dropped
    await s.send('B', PROP_EVENT, prop(PH.THROW, 3));
    await s.send('B', PROP_EVENT, prop(PH.DROP, 1, { placed: 8 }));     // untracked DROP passes
    await s.sync();
  }, check(t) {
    assert.strictEqual(count(t.B, PROP_EVENT, 'A'), 3);
    assert.strictEqual(count(t.C, PROPS_ALL, 'A'), 1);
    assert.strictEqual(count(t.C, PROP, 'A'), 1);
    assert.strictEqual(count(t.D, PROP_EVENT) + count(t.D, PROPS_ALL), 0);
    assert.strictEqual(count(t.C, PROP_EVENT, 'B'), 1);
    for (const n of ['A', 'B', 'C', 'D']) assert.strictEqual(t[n].at(-1), 'open');
  } },
  { name: 'PROP_EVENT 0x36 defeat DROP and last BREAK from a dead or in-event carrier', async run(s) {
    await s.join('A', 'B');
    for (const n of ['A', 'B']) { await s.place(n, 'F001r', 1, 1, 5); await s.pose(n); }
    await s.pose('A', { health: 0 });
    await s.send('A', PROP_EVENT, prop(PH.THROW, 1));                  // dead: THROW refused
    await s.send('A', PROP_EVENT, prop(PH.BREAK, 2, { placed: 7 }));   // dead: BREAK passes
    await s.send('A', PROP_EVENT, prop(PH.DROP, 3, { placed: 8 }));    // dead: DROP passes
    await s.pose('A', { health: 0, flags: 0x60 });
    await s.send('A', PROP_EVENT, prop(PH.DROP, 4, { placed: 9 }));    // dead in event: DROP passes
    await s.send('A', PROP_EVENT, prop(PH.BREAK, 5, { placed: 11 }));  // dead in event: BREAK passes
    await s.send('A', PROP_EVENT, prop(PH.THROW, 6, { placed: 12 }));  // dead in event: THROW refused
    await s.pose('A', { flags: 0x60 });
    await s.send('A', PROP_EVENT, prop(PH.BREAK, 7, { placed: 13 }));  // alive in event: BREAK passes
    await s.pose('A', { health: 0, flags: 0xa0 });
    await s.send('A', PROP_EVENT, prop(PH.DROP, 8, { placed: 10 }));   // boss flag: DROP refused
    await s.send('A', PROP_EVENT, prop(PH.BREAK, 9, { placed: 14 }));  // boss flag: BREAK refused
    await s.sync();
  }, check(t) {
    assert.strictEqual(count(t.B, PROP_EVENT, 'A'), 5);
    for (const n of ['A', 'B']) assert.strictEqual(t[n].at(-1), 'open');
  } },
  { name: 'PROP_EVENT 0x36 contention REVOKE and resend spacing', async run(s) {
    await s.join('A', 'B', 'C', 'D');
    for (const n of ['A', 'B', 'C', 'D']) { await s.place(n, 'F001r', 1, 1, 5); await s.pose(n); }
    await s.send('C', PROPS_ALL, prop(PH.CARRY, 5));
    await s.send('B', PROPS_ALL, prop(PH.CARRY, 7));   // lower ID within 250 ms: takes over
    await s.send('C', PROPS_ALL, prop(PH.CARRY, 6));   // loser keeps streaming: suppressed + REVOKE
    await s.send('C', PROP_EVENT, prop(PH.THROW, 7));  // within 250 ms of that REVOKE: no resend
    await s.send('B', PROPS_ALL, prop(PH.CARRY, 8));
    await wait(300); await s.pose('B'); await s.pose('C');
    await s.send('C', PROP_EVENT, prop(PH.THROW, 8));  // spacing elapsed: REVOKE again
    await s.send('C', PROPS_ALL, prop(PH.PLACE, 9));   // loser's putdown cannot move it
    await s.send('A', PROPS_ALL, prop(PH.CARRY, 1));   // lower ID, but outside the window
    await s.send('B', PROP_EVENT, prop(PH.THROW, 9, { velocity: [0, 0, 500] }));
    await s.send('D', PROP_EVENT, prop(PH.BREAK, 1));  // non-holder cannot destroy a held object
    await s.send('B', PROPS_ALL, prop(PH.PLACE, 10));
    await s.send('D', PROPS_ALL, prop(PH.CARRY, 2));   // settled: anyone may pick it up
    await s.send('A', PROPS_ALL, prop(PH.PLACE, 2));   // bystander's older placement is relayed only
    await s.sync();
  }, check(t) {
    const revokes = l => l.filter(x => x.startsWith('36 from=host ') && phaseOf(x) === PH.REVOKE);
    assert.strictEqual(revokes(t.C).length, 3);
    assert.strictEqual(revokes(t.A).length, 1);
    assert.strictEqual(count(t.A, PROPS_ALL, 'C'), 1);
    assert.strictEqual(count(t.D, PROP_EVENT, 'D') + count(t.A, PROP_EVENT, 'D'), 0);
  } },
  { name: 'PROP_EVENT 0x36 rate allowances', async run(s) {
    await s.join('A', 'B');
    for (const n of ['A', 'B']) { await s.place(n, 'F001r', 1, 1); await s.pose(n); }
    await s.burst('A', PROP_EVENT, Array.from({ length: 31 }, (_, i) => prop(PH.THROW, 10 + i)));
    await s.burst('A', PROP_EVENT, Array.from({ length: 17 }, (_, i) => prop(PH.DROP, 100 + i, { placed: 20 + i })));
    await s.place('A', 'F001r', 1, 1); await s.pose('A');              // SCENE resets the allowances
    await s.send('A', PROP_EVENT, prop(PH.DROP, 200, { placed: 50 }));
    await s.sync();
  }, check(t) {
    assert.strictEqual(count(t.B, PROP_EVENT, 'A'), 30 + 16 + 1);
  } },
  { name: 'PROP_EVENT 0x36 release on SCENE/disconnect, arrival snapshots, slot order, prune', async run(s) {
    await s.join('A', 'B', 'C', 'D');
    for (const n of ['A', 'B', 'C']) { await s.place(n, 'F001r', 1, 1, 5); await s.pose(n); }
    await s.place('D', 'F001r', 2, 1); await s.pose('D');
    await s.send('B', PROPS_ALL, prop(PH.CARRY, 1, { placed: 20 }));  // slot 0
    await s.send('A', PROPS_ALL, prop(PH.PLACE, 1, { placed: 21 }));  // slot 1
    await s.send('B', PROP_EVENT, prop(PH.DROP, 2, { placed: 20 }));  // frees slot 0
    await s.send('A', PROP_EVENT, prop(PH.BREAK, 2, { placed: 22 })); // reuses slot 0
    await s.send('A', PROP, prop(PH.PLACE, 3, { placed: 23, profile: 0x1f0 }));
    await s.place('D', 'F001r', 1, 1, 6);                              // arrival: three snapshots
    await s.pose('D');
    await s.send('B', PROPS_ALL, prop(PH.CARRY, 3, { placed: 30 }));
    await s.place('B', 'F001r', 2, 1);                                 // leaving releases the hold
    await s.send('C', PROPS_ALL, prop(PH.CARRY, 1, { placed: 30 }));  // no REVOKE
    await s.send('C', PROPS_ALL, prop(PH.CARRY, 2, { placed: 31 }));
    await s.disconnect('C');
    await s.send('A', PROPS_ALL, prop(PH.CARRY, 4, { placed: 31 }));  // no REVOKE
    await s.place('B', 'F001r', 1, 1, 2);                              // B returns: snapshots again
    for (const n of ['A', 'B', 'D']) await s.place(n, 'F001r', 2, 1);  // everyone leaves: prune
    await s.place('D', 'F001r', 1, 1);
    await s.place('A', 'B100', 1, 1);                                  // boss stage: no snapshots
    await s.sync();
  }, check(t) {
    const snaps = l => l.filter(x => x.startsWith('36 from=host '));
    assert.deepStrictEqual(snaps(t.D).map(phaseOf), [PH.BREAK, PH.PLACE, PH.PLACE]);
    assert.deepStrictEqual(snaps(t.B).map(phaseOf), [PH.BREAK, PH.PLACE, PH.PLACE]);
    assert.strictEqual(snaps(t.A).length + snaps(t.C).length, 0);
    assert.strictEqual(count(t.A, PROPS_ALL, 'C'), 2);
    assert.strictEqual(count(t.D, PROPS_ALL, 'A'), 1);
  } },
  { name: 'PICKUP 0x33 claims, duplicates, team-wide ACK, gates, arrival snapshots, prune', compare: new Set([PICKUP, ERROR]), async run(s) {
    await s.join('A', 'B', 'C');
    await s.place('A', 'F001r', 1, 1, 5); await s.place('B', 'F001r', 1, 1, 2); await s.place('C', 'F001r', 2, 1);
    for (const n of ['A', 'B', 'C']) await s.pose(n);
    await s.send('A', PICKUP, pickup());                                   // NEW: every teammate, every area
    await s.send('B', PICKUP, pickup({ entrance: 2 }));                    // DUPLICATE: snapshot to B only
    await s.send('A', PICKUP, pickup());                                   // A's own retry: snapshot to A
    await s.send('A', PICKUP, pickup({ seq: 0 }));                         // zero sequence: ignored
    await s.send('A', PICKUP, pickup({ seq: 0xffffffff, placed: 6 }));     // older than A's last: ignored
    await s.send('A', PICKUP, pickup({ seq: 1, placed: 6 }));              // same sequence, other key: ignored
    const drop = { placed: 0xffff, params: 0x001bfc06, item: 6, token: 0x1234567890abcdefn };
    await s.send('A', PICKUP, pickup({ ...drop, seq: 2 }));                // dynamic drop: keyed by collector
    await s.send('B', PICKUP, pickup({ ...drop, seq: 2 }));                // same token, other collector: NEW
    await s.send('A', PICKUP, pickup({ placed: 0xffff, token: 7n, seq: 3 })); // class0 dynamic
    await s.send('A', PICKUP, pickup({ placed: 0xffff, token: 7n, seq: 4, params: (255 << 10) | 3, item: 3 })); // other reward: refused (direction 3, A only)
    await s.send('C', PICKUP, pickup({ seq: 1, placed: 7 }));              // not in that area: ignored
    await s.send('B', PICKUP, pickup({ seq: 4, placed: 8, params: (12 << 10) | 63, item: 171 })); // rarity resolution
    await s.send('A', PICKUP, pickup({ seq: 5, placed: 8, params: (12 << 10) | 63, item: 173 })); // other roll: duplicate
    await s.pose('B', { flags: 0x60 });
    await s.send('B', PICKUP, pickup({ seq: 5, placed: 9 }));              // event state: not eligible
    await s.join('D');
    await s.place('D', 'F001r', 1, 1);                                     // arrival: snapshots in slot order
    await s.place('C', 'F001r', 1, 1, 7);
    await s.pose('D');
    await s.request('D', 77);                                              // WORLD_REQUEST replays them too
    for (const n of ['A', 'B', 'C', 'D']) await s.place(n, 'F001r', 3, 1); // everyone leaves: area pruned
    await s.place('A', 'F001r', 1, 1); await s.pose('A');                  // new epoch, no snapshots
    await s.send('A', PICKUP, pickup({ seq: 6 }));
    await s.disconnect('A'); await s.rejoin('A', 'A0');                    // the last occupant left: pruned
    await s.place('A', 'F001r', 1, 1);                                     // so no snapshots
    await s.fatal('D', PICKUP, pickup().subarray(0, 20));                  // malformed request: ERROR + close
    await s.sync();
  }, check(t) {
    const lines = (l, kind) => l.filter(x => x.startsWith(`33 0${kind}`));
    // A, A drop, B drop, A dynamic, B rarity, then A's new-epoch claim: every teammate, any area.
    for (const n of ['A0', 'B', 'C', 'D']) assert.strictEqual(lines(t[n], 1).length, n === 'D' ? 1 : 6);
    assert.strictEqual(lines(t.B, 2).length, 1);
    assert.strictEqual(lines(t.A0, 2).length, 2);
    assert.deepStrictEqual(t.A, ['open']);
    assert.strictEqual(lines(t.D, 2).length, 10);      // five on arrival, five on WORLD_REQUEST
    assert.strictEqual(lines(t.C, 2).length, 5);
    assert.ok(t.D.some(l => l.startsWith('5 ')) && t.D.at(-1) === 'closed');
  } },
  { name: 'PICKUP area full: the 257th claim gets a refusal (direction 3) to the claimer only', compare: new Set([PICKUP]), async run(s) {
    await s.join('A', 'B', 'C');
    for (const n of ['A', 'B']) await s.place(n, 'F001r', 1, 1, 5);
    await s.place('C', 'F001r', 2, 1);
    for (const n of ['A', 'B', 'C']) await s.pose(n);
    // SST_PICKUPS_PER_AREA receipts fill the area; every one is a NEW team commit.
    await s.burst('A', PICKUP, Array.from({ length: 256 }, (_, i) => pickup({ seq: i + 1, placed: 10 + i })));
    await s.send('A', PICKUP, pickup({ seq: 257, placed: 300 }));         // area full: refused, A only
    await s.send('A', PICKUP, pickup({ seq: 257, placed: 300 }));         // its retry: refused again
    await s.send('B', PICKUP, pickup({ seq: 1, placed: 10 }));            // a recorded key stays a duplicate
    await s.send('B', PICKUP, pickup({ seq: 2, placed: 0xffff, token: 9n })); // B's own new claim: refused too
    await s.send('A', PICKUP, pickup({ placed: 10, seq: 258, params: (255 << 10) | 3, item: 3 })); // conflicting reward: refused
    await s.sync();
  }, check(t) {
    const lines = (l, kind) => l.filter(x => x.startsWith(`33 0${kind}`));
    for (const n of ['A', 'B', 'C']) assert.strictEqual(lines(t[n], 1).length, 256, `${n}: 256 live commits`);
    assert.strictEqual(lines(t.A, 3).length, 3);
    assert.strictEqual(lines(t.B, 3).length, 1);
    assert.strictEqual(lines(t.C, 3).length, 0);
    assert.strictEqual(lines(t.B, 2).length, 1);
    // The refusal body is the exact request with direction 3.
    assert.strictEqual(lines(t.A, 3)[0].split(' ')[1], '03' + pickup({ seq: 257, placed: 300 }).subarray(1).toString('hex'));
  } },
  { name: 'UTF-8 names: forwarded whole, an incomplete trailing character dropped, never cut mid-character',
    compare: new Set([JOIN]), async run(s) {
    await s.join('A');
    const whole = Buffer.concat([Buffer.from('a'.repeat(61)), Buffer.from('\u00e9')]);   // 63 bytes, ends in a 2-byte char
    const cut = Buffer.concat([Buffer.from('b'.repeat(60)), Buffer.from('\u20ac').subarray(0, 2)]); // 62 bytes, 3-byte char cut
    const lead = Buffer.concat([Buffer.from('\u4e16\u754c'.repeat(10)), Buffer.from([0xf0])]); // 61 bytes, a dangling 4-byte lead
    // Untraced joiners: their own roster arrives as JOINs after an empty WELCOME list on both backends.
    const joined = [];
    for (const [i, name] of [whole, cut, lead].entries()) joined.push(await connect(s.backend.port, name, 50 + i));
    await s.sync();
    for (const c of joined) { c.sock.destroy(); await c.done; }
  }, check(t) {
    const names = t.A.filter(l => l.startsWith('3 ')).map(l => { const b = Buffer.from(l.split(' ')[1], 'hex'); return b.subarray(3, 3 + b[2]); });
    assert.deepStrictEqual(names.map(b => b.length), [63, 60, 60]);
    assert.ok(names[0].toString('utf8').endsWith('\u00e9') && !names.some(b => b.toString('utf8').includes('\ufffd')));
  } },
  { name: 'PICKUP live commit races a joiner\'s barrier PING: the same receipt follows its PONG as a snapshot', compare: new Set([PICKUP]), async run(s) {
    // A commit queued to J before the backend processed J's [PING, SCENE] is ignored by J's client
    // (sst_net.c scene_barrier). The backend handles PING then SCENE in stream order, so the SCENE's
    // area replay re-sends that receipt (same epoch, key, collector) after the PONG: J loses nothing.
    await s.join('A', 'J');
    await s.place('A', 'F001r', 1, 1, 5); await s.place('J', 'F001r', 2, 1);
    for (const n of ['A', 'J']) await s.pose(n);
    await s.send('A', PICKUP, pickup());                                   // live to J, still in room 2
    const j = s.peer('J'), barrier = Buffer.from([1, 0, 0, 0xb0]);
    const pong = until(j, f => f.type === PONG && f.body.equals(barrier));
    j.sock.write(Buffer.concat([frame(PING, barrier), frame(SCENE, scene('F001r', 1, 1))]));
    await pong; await s.sync();
    const at = j.frames.findIndex(f => f.type === PONG && f.body.equals(barrier));
    const receipts = j.frames.map((f, i) => ({ f, i })).filter(x => x.f.type === PICKUP);
    assert.strictEqual(receipts.length, 2, 'J: one live commit, one replayed snapshot');
    const [live, snap] = receipts;
    assert.ok(live.f.body[0] === 1 && live.i < at, 'live commit precedes the barrier PONG');
    assert.ok(snap.f.body[0] === 2 && snap.i > at, 'snapshot follows the barrier PONG');
    assert.ok(live.f.body.subarray(1).equals(snap.f.body.subarray(1)), 'same receipt: epoch, key, collector');
  }, check(t) {
    const lines = (l, kind) => l.filter(x => x.startsWith(`33 0${kind}`));
    assert.strictEqual(lines(t.J, 1).length, 1); assert.strictEqual(lines(t.J, 2).length, 1);
  } },
  { name: 'PICKUP prune ignores a teammate whose stage is valid for SCENE but not for pickups', compare: new Set([PICKUP]), async run(s) {
    // B's "F-00" is a legal SCENE stage but occupies no pickup area. Counting it made every prune a
    // no-op, so A's 17th area found all 16 area slots taken and its claim was refused.
    await s.join('A', 'B');
    await s.place('B', 'F-00', 1, 1); await s.pose('B');
    for (let room = 1; room <= 17; room++) {
      await s.place('A', 'F001r', room, 1); await s.pose('A');
      await s.send('A', PICKUP, pickup({ room, seq: room, placed: 20 + room }));
    }
    await s.sync();
  }, check(t) {
    const lines = (l, kind) => l.filter(x => x.startsWith(`33 0${kind}`));
    for (const n of ['A', 'B']) assert.strictEqual(lines(t[n], 1).length, 17, `${n}: 17 live commits`);
    assert.strictEqual(lines(t.A, 3).length, 0, 'A was refused');
  } },
  { name: 'four players race one PICKUP and one CHEST: one winner, losers get their own snapshot, other area NEW', compare: new Set([PICKUP, CHEST]), async run(s) {
    await s.join('A', 'B', 'C', 'D');
    for (const n of ['A', 'B', 'C']) await s.place(n, 'F001r', 1, 1, 5);
    await s.place('D', 'F001r', 2, 1);
    for (const n of ['A', 'B', 'C', 'D']) await s.pose(n);
    // Raw peers never apply a commit, so each claim is sent as if none had arrived yet; the
    // script orders them (C, then B, then A) so both backends see the same arrival order.
    for (const n of ['C', 'B', 'A']) await s.send(n, PICKUP, pickup({ seq: 1 }));
    for (const n of ['B', 'C', 'A']) await s.send(n, CHEST, chest(900, 3));
    await s.sync();
  }, check(t) {
    const lines = (l, kind) => l.filter(x => x.startsWith(`33 0${kind}`));
    for (const n of ['A', 'B', 'C', 'D']) assert.strictEqual(lines(t[n], 1).length, 1, `${n}: one live commit`);
    for (const n of ['A', 'B']) assert.strictEqual(lines(t[n], 2).length, 1, `${n}: its duplicate answered`);
    assert.strictEqual(lines(t.C, 2).length + lines(t.D, 2).length, 0);
    // The first CHEST (B's) is cached and forwarded once to the three others; later claims are dropped.
    for (const n of ['A', 'C', 'D']) assert.deepStrictEqual(t[n].filter(l => l.startsWith('23 ')).map(l => l.split(' ')[1]), ['from=B']);
    assert.strictEqual(t.B.filter(l => l.startsWith('23 ')).length, 0);
  } },
  { name: 'FLAG merge/validation, exact CHEST identities, claims never retire switches, WORLD_REQUEST replay order', compare: new Set([POSE, FLAG, CHEST, WORLD_DONE, ERROR]), async run(s) {
    await s.join('A', 'B');
    for (const n of ['A', 'B']) await s.place(n, 'F001r', 1, 1);
    await s.send('A', FLAG, flag(2, 10, 1));
    await s.send('A', FLAG, flag(0, 5, 1));
    await s.send('A', FLAG, flag(0, 5, 2));     // forwarded as the merged value 3
    await s.send('A', FLAG, flag(0, 5, 1));     // nothing new: not forwarded
    await s.send('A', FLAG, flag(0, 6, 0));     // zero value: neither forwarded nor cached
    await s.send('A', FLAG, flag(0, 206, 1));   // reserved trial flag: never shared
    await s.send('A', FLAG, flag(2, 4141, 1));  // beyond the scene-chest range: cached
    await s.send('A', FLAG, flag(2, 32, 1));    // catalogued scene receipt 864: never a switch
    await s.send('A', CHEST, chest(4973, 94));  // shop location: leaves scene 2/4141 and story 813 alone
    await s.send('A', CHEST, chest(2000, 2));
    await s.send('A', CHEST, chest(900, 3));    // uncatalogued: the item is advisory, receivers use native data
    await s.send('A', CHEST, chest(900, 4));    // one cached claim per location
    await s.send('A', FLAG, flag(2, 68, 1));    // chest 900's switch: a claim never suppresses or retires it
    await s.send('A', FLAG, flag(2, 1026, 1));
    await s.send('A', CHEST, chest(1858, 3));   // uncatalogued scene claim after its switch 2/1026 was cached
    await s.pose('A');
    await s.request('B', 9);                     // CHEST by index, POSE, FLAG by key, WORLD_DONE
    await s.join('C', 'D');
    await s.fatal('C', FLAG, Buffer.concat([flag(0, 7, 1), Buffer.from([0])]));
    await s.fatal('D', FLAG, flag(16, 7, 1));
    await s.join('E', 'F');
    await s.fatal('E', CHEST, chest(2, 14));     // catalogued Practice Sword chest: forged True Master Sword
    await s.fatal('F', CHEST, chest(864, 33));   // catalogued scene heart piece: forged Gold Rupee
    await s.join('G', 'H');
    await s.fatal('G', CHEST, chest(993, 33));   // freestanding heart receipt: only item 94
    await s.fatal('H', CHEST, chest(1352, 3));   // key-piece dig spot: only item 28
    await s.sync();
  }, check(t) {
    assert.strictEqual(count(t.B, FLAG, 'A'), 6);
    assert.ok(t.B.includes(`20 from=A 00050003`));
    assert.ok(t.B.includes(`20 from=A 02440001`)); // 2/68 forwarded after CHEST 900
    assert.strictEqual(count(t.B, FLAG, 'host'), 5);   // 0/5, 2/10, 2/68, 2/1026 and 2/4141 all survive the CHESTs
    assert.ok(t.B.includes(`20 from=host 02020401`));
    assert.deepStrictEqual(t.B.filter(l => l.startsWith('23 from=host')).map(l => l.slice(-8)), ['84030300', '42070300', 'd0070200', '6d135e00']);
    assert.deepStrictEqual(t.C.slice(-2), ['5 13496e76616c69642073686172656420666c6167', 'closed']);
    assert.strictEqual(t.D.at(-1), 'closed');
    for (const n of ['E', 'F', 'G', 'H']) {
      assert.strictEqual(t[n].at(-1), 'closed');
      assert.strictEqual(Buffer.from(t[n].at(-2).split(' ')[1], 'hex').subarray(1).toString(), 'Unsupported chest reward');
    }
    assert.ok(!t.B.some(l => /^23 from=[EFGH]/.test(l)));
  } },
  // soak4 seed 1 (relay vs host): the C host cached and forwarded generic item FLAGs for the extra
  // wallet 199 and the pouch/wallet counters 490/508, which protocol.md and the relay keep to their
  // receipt transactions; two players' different bits then never converged on the relay.
  { name: 'transaction-only item FLAGs 199/490/508 are neither forwarded nor cached', compare: new Set([FLAG, WORLD_DONE]), async run(s) {
    await s.join('A', 'B');
    for (const n of ['A', 'B']) await s.place(n, 'F001r', 1, 1);
    for (const index of [199, 490, 508, 9]) await s.send('A', FLAG, flag(1, index, 0x11));
    await s.request('B', 3);
    await s.sync();
  }, check(t) {
    assert.deepStrictEqual(t.B.filter(l => l.startsWith('20 ')), ['20 from=A 01090011', '20 from=host 01090011']);
  } },
  { name: 'reconnect starts a fresh connection, rejoin keeps the id, fatal ERROR replies', compare: new Set([POSE, PICKUP, ERROR]), async run(s) {
    await s.join('A', 'B');
    for (const n of ['A', 'B']) { await s.place(n, 'F001r', 1, 1); await s.pose(n); }
    await s.send('A', PICKUP, pickup({ seq: 5 }));
    await s.rejoin('A', 'A0');                    // replacement connection: no scene, pose or pickup order yet
    await s.pose('A');                            // not in B's area until its SCENE: not forwarded
    await s.place('A', 'F001r', 1, 1); await s.pose('A');
    await s.send('A', PICKUP, pickup({ seq: 1, placed: 6 }));
    await s.place('B', 'F001r', 2, 1);
    await s.rejoin('A', 'A1');                    // A was alone in room 1: its receipts end
    await s.place('A', 'F001r', 1, 1);            // no snapshots on return
    await s.join('C');
    const c = s.peer('C').id;
    await s.disconnect('C');
    await s.rejoin('C');                          // a recent session gets its id back
    assert.strictEqual(s.peer('C').id, c);
    await s.fatal('C', PING, Buffer.from([1, 2, 3]));
    await s.join('D');
    await s.fatal('D', SCENE, Buffer.concat([scene('F001r', 1, 1), Buffer.from([0])]));
    await s.sync();
  }, check(t) {
    assert.strictEqual(count(t.B, POSE, 'A'), 1);         // only after the replacement's SCENE
    assert.strictEqual(t.A1.filter(l => l.startsWith('33 01')).length, 1);
    assert.strictEqual(t.A.filter(l => l.startsWith('33')).length, 0);
    assert.deepStrictEqual(t.C.slice(-2), ['5 0c496e76616c69642070696e67', 'closed']);
    assert.deepStrictEqual(t.D.slice(-2), ['5 0d496e76616c6964207363656e65', 'closed']);
  } },
  { name: 'fatal ERROR reasons for malformed core frames; MOTION/ENEMY stage bytes', compare: new Set([ERROR, MOTION, ENEMY]), async run(s) {
    await s.join('A', 'B');
    for (const n of ['A', 'B']) await s.place(n, 'D-1', 2, 0);              // any 1..7 non-NUL stage bytes
    for (const n of ['A', 'B']) await s.pose(n);
    await s.send('A', MOTION, motion({ stage: 'D-1' }));
    await s.send('A', ENEMY, enemy({ stage: 'D-1' }));
    const long = 'D'.repeat(64), nul = Buffer.concat([Buffer.from([2, 0x44, 0]), Buffer.from([2, 0])]);
    const bad = [[POSE, pose().subarray(0, 35)], [WORLD_REQUEST, Buffer.alloc(4)], [RESYNC, Buffer.alloc(1)],
      [ENEMY, Buffer.concat([enemy().subarray(0, -1), Buffer.from([2])])],
      [ENEMY, Buffer.concat([nul, Buffer.alloc(19)])], [MOTION, motion().subarray(0, -1)],
      [MOTION, Buffer.concat([strBuf(long), motion().subarray(5)])], [CHEST, Buffer.alloc(3)], [CHEST, chest(0, 0)],
      [SCENE, Buffer.concat([Buffer.from([2, 0x46, 0]), Buffer.from([1, 1, 0])])], [FLAG, Buffer.alloc(3)]];
    for (let i = 0; i < bad.length; i++) {
      const name = `X${i}`;
      await s.join(name); await s.fatal(name, ...bad[i]);
    }
    await s.sync();
  }, check(t) {
    assert.strictEqual(count(t.B, MOTION, 'A') + count(t.B, ENEMY, 'A'), 2);
    const reasons = Object.keys(t).filter(n => n.startsWith('X')).sort((a, b) => a.slice(1) - b.slice(1))
      .map(n => { assert.strictEqual(t[n].at(-1), 'closed'); const b = Buffer.from(t[n].at(-2).split(' ')[1], 'hex'); return b.subarray(1).toString(); });
    assert.deepStrictEqual(reasons, ['Invalid pose', 'Invalid world request', 'Invalid resync request', 'Invalid enemy event',
      'Invalid enemy event', 'Invalid enemy movement', 'Invalid enemy movement', 'Invalid chest reward', 'Unsupported chest reward',
      'Invalid scene', 'Invalid shared flag']);
  } },
  { name: 'four-player cap: a fifth gets "Session full" without spending an id; reconnect while full; slot reuse',
    compare: new Set([ERROR, POSE]), async run(s) {
    await s.join('A', 'B', 'C', 'D');
    for (const n of ['A', 'B', 'C', 'D']) await s.place(n, 'F001r', 1, 1);
    await s.refused('E', 'E0');                   // the fifth teammate: refused before an id is handed out
    await s.rejoin('A', 'A0');                    // a live player's reconnect still fits while full
    await s.place('A', 'F001r', 1, 1);
    await s.disconnect('C');
    await s.join('E');                            // the retry takes the freed seat with the next new id
    await s.place('E', 'F001r', 1, 1);
    await s.refused('F', 'F0');                   // full again
    for (const n of ['A', 'B', 'D', 'E']) await s.pose(n);
    await s.sync();
  }, check(t) {
    for (const n of ['E0', 'F0']) {
      assert.strictEqual(t[n].length, 2, t[n].join('\n'));
      assert.strictEqual(Buffer.from(t[n][0].split(' ')[1], 'hex').subarray(1).toString(), 'Session full (4 players)');
      assert.strictEqual(t[n][1], 'closed');
    }
    for (const n of ['A', 'B', 'D', 'E'])            // each of the four sees the three others' poses
      for (const o of ['A', 'B', 'D', 'E']) if (o !== n) assert.strictEqual(count(t[n], POSE, o), 1, `${n} from ${o}`);
  } },
  { name: 'UDP movement: offer, probe/ready, epochs, area scope, TCP receivers, rejected datagrams',
    compare: new Set([POSE, MOTION, UDP_SCENE]), async run(s) {
    await s.join('A', 'B', 'C', 'D');
    for (const n of ['A', 'B', 'C']) await s.udpUp(n);          // D stays TCP-only
    await s.place('A', 'D100', 2, 0); await s.place('B', 'D100', 2, 0, 4);
    await s.place('C', 'D100', 3, 0); await s.place('D', 'D100', 2, 0);
    for (const n of ['A', 'B', 'C', 'D']) await s.pose(n, { tick: 100 });
    await s.udpMove('A', POSE, pose({ tick: 150 }));             // pending scene barrier: dropped
    for (const n of ['A', 'B', 'C']) await s.udpScene(n);
    await s.udpMove('A', POSE, pose({ tick: 200 }));             // B by UDP, D over TCP, C other room
    await s.udpMove('A', POSE, pose({ tick: 199 }));             // older tick: dropped
    await s.pose('A', { tick: 201 });                            // TCP copy stays TCP for everyone
    await s.udpMove('A', MOTION, motion());                      // owner: B by UDP, D over TCP
    await s.udpMove('B', MOTION, motion({ seq: 2 }));            // not the owner
    await s.send('A', MOTION, motion({ seq: 3 }));               // TCP MOTION still goes by UDP to B
    await s.udpMove('C', POSE, pose({ tick: 300 }));             // alone in its room
    // Rejected: bad CRC, foreign token, replayed sequence, oversize, short, stale epoch, a socket
    // that never probed, NaN position, malformed MOTION, unknown type. None may reach anyone.
    const good = await s.udpMove('A', POSE, pose({ tick: 210 }));
    const crc = Buffer.from(udpPack(s.peer('A').token, ++s.peer('A').useq, POSE, Buffer.concat([u32(s.peer('A').epoch), pose({ tick: 211 })])));
    crc[40] ^= 1; await s.udpRaw('A', crc);
    await s.udpMove('A', POSE, pose({ tick: 212 }), { token: Buffer.alloc(16, 0x5a) });
    await s.udpRaw('A', good);                                   // exact replay
    await s.udpMove('A', POSE, pose({ tick: 213 }), { seq: good.readUInt32LE(20) }); // new body, used sequence
    const big = Buffer.alloc(193); good.copy(big); big.writeUInt32LE(++s.peer('A').useq, 20); big.writeUInt32LE(udpCrc(big), 25);
    await s.udpRaw('A', big);
    await s.udpRaw('A', good.subarray(0, 28));
    await s.udpMove('A', POSE, pose({ tick: 214 }), { epoch: s.peer('A').epoch - 1 });
    const stranger = await udpOpen(s.peer('A'));
    await s.udpMove('A', POSE, pose({ tick: 215 }), { sock: stranger });
    const nan = pose({ tick: 216 }); nan.writeFloatLE(NaN, 4); await s.udpMove('A', POSE, nan);
    await s.udpMove('A', MOTION, motion().subarray(0, 40));
    await s.udpMove('A', SKEL, skel(36, 1));
    await s.udpMove('A', POSE, pose({ tick: 220 }));             // the sentinel arrives
    // A new SCENE (same area) retires the epoch until the next UDP_SCENE barrier.
    await s.place('A', 'D100', 2, 0);
    await s.pose('A', { tick: 230 });
    await s.udpMove('A', POSE, pose({ tick: 231 }));             // old epoch: dropped
    await s.udpScene('A');
    await s.udpMove('A', POSE, pose({ tick: 232 }));
    await s.flush();
  }, check(t, u) {
    assert.strictEqual(udpCount(u.B, POSE, 'A'), 4);             // 200, 210, 220, 232
    assert.strictEqual(udpCount(u.B, MOTION, 'A'), 2);
    assert.strictEqual(count(t.D, POSE, 'A'), 3 + 4);            // TCP 100, 201, 230; UDP 200, 210, 220, 232 over TCP
    assert.strictEqual(count(t.D, MOTION, 'A'), 2);
    assert.strictEqual(udpCount(u.C, POSE) + udpCount(u.C, MOTION) + count(t.C, POSE, 'A') + udpCount(u.A, POSE), 0);
    assert.ok(u.A.every(l => l.startsWith('0 seq=') || l.startsWith('rejected=')), u.A.join('\n'));
    for (const n of ['A', 'B', 'C']) assert.strictEqual(u[n].at(-1), 'rejected=0');
    assert.strictEqual(t.D.filter(l => l.startsWith('a ')).length, 4); // every epoch reply (D is in the room)
  } },
  // udp_e2e.py's startup race, ordered deterministically: all four peers join at once and the
  // highest ID's first POSE+MOTION (by UDP) reaches the host before the lower IDs have posed. It is
  // the only eligible candidate, so it is accepted, and the sticky incumbency (SST_MOTION_INCUMBENT_MS)
  // then keeps it as owner over the lower IDs, whether their MOTION comes by UDP or TCP. Lowest-ID
  // election resumes only after the incumbent has been silent for over a second.
  { name: 'MOTION incumbency: a higher ID that claims before the lower IDs pose keeps the enemies',
    compare: new Set([MOTION]), async run(s) {
    await s.join('A', 'B', 'C', 'D');
    for (const n of ['A', 'B', 'C']) await s.udpUp(n);          // D stays TCP-only
    for (const n of ['A', 'B', 'C', 'D']) await s.place(n, 'D100', 2, 0);
    for (const n of ['A', 'B', 'C']) await s.udpScene(n);
    await s.udpMove('C', POSE, pose({ tick: 100 }));             // C first: alone among the eligible
    await s.udpMove('C', MOTION, motion());                      // accepted, C is the incumbent
    await s.udpMove('A', POSE, pose({ tick: 100 }));
    await s.pose('B', { tick: 100 }); await s.pose('D', { tick: 100 });
    await s.udpMove('A', MOTION, motion({ seq: 2 }));            // lowest ID, by UDP: dropped
    await s.send('A', MOTION, motion({ seq: 3 }));               // lowest ID, by TCP: dropped
    await s.udpMove('B', MOTION, motion({ seq: 4 }));            // dropped
    await s.send('C', MOTION, motion({ seq: 5 }));               // the incumbent by TCP: forwarded
    await s.udpMove('C', MOTION, motion({ seq: 6 }));            // and by UDP
    await wait(1100);                                            // C falls silent past the incumbency window
    for (const n of ['A', 'B', 'C', 'D']) await s.pose(n, { tick: 200 });
    await s.udpMove('C', MOTION, motion({ seq: 7 }));            // no longer the owner: dropped
    await s.udpMove('A', MOTION, motion({ seq: 8 }));            // lowest eligible ID owns again
    await s.flush();
  }, check(t, u) {
    // MOTION sequence numbers per sender; a datagram body starts with the two u32 epochs.
    const seqs = (lines, from) => lines.filter(l => l.startsWith('31 ') && l.includes(` from=${from} `)).map(l => {
      const b = Buffer.from(l.split(' ').at(-1), 'hex'), at = l.startsWith('31 seq=') ? 8 : 0;
      return b.readUInt32LE(at + b[at] + 3 + 8);
    });
    for (const n of ['A', 'B']) assert.deepStrictEqual(seqs(u[n], 'C'), [1, 5, 6], `${n} by UDP from C`);
    assert.deepStrictEqual(seqs(t.D, 'C'), [1, 5, 6]);           // the TCP-only peer gets the same stream
    assert.deepStrictEqual(seqs(u.B, 'A'), [8]); assert.deepStrictEqual(seqs(u.C, 'A'), [8]);
    assert.deepStrictEqual(seqs(t.D, 'A'), [8]);
    assert.strictEqual(udpCount(u.C, MOTION, 'B') + udpCount(u.A, MOTION, 'B') + count(t.D, MOTION, 'B'), 0);
    assert.strictEqual(count(t.A, MOTION) + count(t.B, MOTION) + count(t.C, MOTION), 0); // UDP-live: none spilled
  } },
  { name: 'UDP endpoint: probe rate limit, READY gate, NAT rebinding, foreign address, token after rejoin',
    compare: new Set([POSE, UDP_SCENE]), async run(s) {
    await s.join('A', 'B');
    for (const n of ['A', 'B']) await s.udpUp(n);
    for (const n of ['A', 'B']) await s.place(n, 'F001r', 1, 1);
    for (const n of ['A', 'B']) await s.udpScene(n);
    await s.pose('A', { tick: 10 }); await s.pose('B', { tick: 10 });
    // Two probes 0 ms apart: one answer (the host's 100 ms probe gap).
    await s.probe('A'); await s.probe('A', { gap: false, answer: false }); await s.flush();
    // UDP_READY for a probe never sent leaves A not ready: B's UDP pose reaches A over TCP.
    await s.send('A', UDP_READY, u32(999));
    await s.udpMove('B', POSE, pose({ tick: 11 }));
    await s.send('A', UDP_READY, u32(0));                        // explicit TCP fallback
    await s.udpMove('B', POSE, pose({ tick: 12 }));
    await s.send('A', UDP_READY, u32(s.peer('A').nonce - 1));     // the answered probe: UDP again
    await s.udpMove('B', POSE, pose({ tick: 13 }));
    // NAT rebinding: an authenticated probe from a new port moves A's endpoint there.
    const a = s.peer('A'), moved = await udpOpen(a);
    assert.ok(await s.probe('A', { sock: moved }), `${s.backend.name}: no answer on the new port`);
    await s.udpMove('B', POSE, pose({ tick: 14 }));               // to the new port
    await s.udpMove('A', POSE, pose({ tick: 20 }));               // from the old port: dropped
    await s.udpMove('A', POSE, pose({ tick: 21 }), { sock: moved });
    // A valid token and fresh sequence from another address (127.0.0.2): no answer, no move.
    const foreign = await udpOpen(a, '127.0.0.2');
    await s.probe('A', { sock: foreign, answer: false }); await s.flush();
    // A probe with a foreign token from A's own address: no answer.
    await s.probe('A', { sock: moved, token: Buffer.alloc(16, 7), answer: false }); await s.flush();
    await s.probe('A', { sock: moved });                         // keep the endpoint fresh
    await s.udpMove('B', POSE, pose({ tick: 15 }));               // still the new port
    // Rejoin: the new connection gets a new token; the old one stops working.
    const oldToken = a.token;
    await s.rejoin('A', 'A0');
    await s.place('A', 'F001r', 1, 1);
    await offer(s.peer('A')); s.peer('A').useq = 0;
    assert.ok(!s.peer('A').token.equals(oldToken), 'rejoin reused the UDP token');
    s.peer('A').udp = await udpOpen(s.peer('A'));
    const stale = await udpOpen(s.peer('A'));
    s.peer('A').useq = a.useq;
    await s.probe('A', { sock: stale, token: oldToken, answer: false }); await s.flush();
    s.peer('A').useq = 0;
    await s.udpUp('A'); await s.udpScene('A');
    await s.pose('A', { tick: 30 });
    await s.udpMove('B', POSE, pose({ tick: 16 }));
    await s.udpMove('A', POSE, pose({ tick: 31 }));
    await s.flush();
  }, check(t, u) {
    assert.strictEqual(count(t.A0, POSE, 'B'), 1 + 2);           // B's TCP pose, then 11 and 12 over TCP
    assert.strictEqual(count(t.A, POSE, 'B'), 1);               // the rejoin's fresh-pose replay
    assert.strictEqual(udpCount(u.A0, POSE, 'B'), 3);            // 13 (old port), 14 and 15 (new port)
    assert.strictEqual(u.A0.filter(l => l.includes(' sock=1 ') && l.startsWith('11 ')).length, 2);
    assert.strictEqual(udpCount(u.A, POSE, 'B'), 1);             // the rejoined connection: 16
    assert.strictEqual(udpCount(u.B, POSE, 'A0') + udpCount(u.B, POSE, 'A'), 2); // 21 (new port) and 31
    assert.strictEqual(u.A0.filter(l => l.startsWith('0 ') && l.includes(' sock=2 ')).length, 0); // 127.0.0.2: nothing
    for (const n of ['A', 'A0', 'B']) assert.strictEqual(u[n].at(-1), 'rejected=0');
  } },
  { name: 'empty room and "public" are one room', room: 'public', compare: new Set([POSE]), async run(s) {
    await s.joinRoom('A', ''); await s.joinRoom('B', 'public');
    for (const n of ['A', 'B']) await s.place(n, 'F001r', 1, 1);
    for (const n of ['A', 'B']) await s.pose(n);
    await s.sync();
  }, check(t) {
    assert.strictEqual(count(t.A, POSE, 'B') + count(t.B, POSE, 'A'), 2);
  } },
];

// ---- backpressure: a reader that stops reading loses droppable frames, never reliable ones.
// The flood must outgrow what the kernel absorbs for a paused loopback reader (the sender's
// maximum send buffer plus the reader's default receive buffer), with a 2x margin.
function floodFrames() {
  const fs = require('fs');
  let bytes = 8 << 20;
  try {
    const wmem = fs.readFileSync('/proc/sys/net/ipv4/tcp_wmem', 'utf8').trim().split(/\s+/).map(Number);
    const rmem = fs.readFileSync('/proc/sys/net/ipv4/tcp_rmem', 'utf8').trim().split(/\s+/).map(Number);
    bytes = Math.max(bytes, 2 * (wmem[2] + rmem[1]));
  } catch { /* not Linux: keep the default */ }
  return Math.ceil(bytes / 505 / 500) * 500;
}
async function backpressure(backend) {
  const s = new Session(backend);
  try {
    await s.join('A', 'B');
    for (const n of ['A', 'B']) { await s.place(n, 'D100', 2, 0); await s.pose(n); }
    const b = s.peer('B');
    b.sock.pause();
    const total = floodFrames();
    for (let i = 0; i < total; i += 500)
      await s.burst('A', SKEL, Array.from({ length: 500 }, (_, j) => skel(500, i + j)));
    await s.pose('A');
    await s.send('A', ANIM, anim());     // under the 64 KiB ANIM threshold even with a SKEL backlog
    await s.send('A', RESYNC, Buffer.alloc(0));
    b.sock.resume();
    await until(b, f => f.type === RESYNC, 20000);
    await s.sync();
    const skels = b.frames.filter(f => f.type === SKEL).length;
    assert.ok(skels > 0 && skels < total, `${backend.name}: ${skels} of ${total} SKEL delivered`);
    assert.strictEqual(b.frames.filter(f => f.type === ANIM).length, 1, `${backend.name}: ANIM dropped at the SKEL threshold`);
    assert.ok(!s.peer('A').closed && !b.closed, `${backend.name}: peer disconnected under backpressure`);
    return skels;
  } finally { s.close(); }
}

// ---- UDP budget starvation, compared by property (the refill depends on how long a burst takes):
// B's downlink bucket carries three UDP senders (sst_udp_spend_share), so a 120-pose burst from A
// fills it (cap 6500 * 3 / 4 bytes, 75 bytes a datagram), then at most one POSE per 100 ms spills
// to TCP. MOTION needs the 400-byte pose reserve on top: a starved burst of distinct actors
// trickles over TCP at one per 100 ms instead of converting every sample.
const UDP_CAP = 4875, UDP_PER_MS = 19.5, UDP_RESERVE = 400; // 6500 B/s * 3 senders, a quarter second
async function udpStarvation(backend) {
  const s = new Session(backend);
  try {
    await s.join('A', 'B', 'C', 'D');
    for (const n of ['A', 'B', 'C', 'D']) { await s.udpUp(n); await s.place(n, 'D100', 2, 0); }
    for (const n of ['A', 'B', 'C', 'D']) { await s.udpScene(n); await s.pose(n, { tick: 100 }); }
    const b = s.peer('B'), a = s.peer('A');
    const ofA = (list, ...types) => list.filter(f => types.includes(f.type) && f.body.readUInt16LE(0) === a.id);
    const tcp0 = ofA(b.frames, POSE).length, started = performance.now(); // monotonic: the wall clock can step
    for (let i = 0; i < 120; i++) await s.udpMove('A', POSE, pose({ tick: 1000 + i }), { settle: false });
    // Straight after the poses, while the bucket is still empty: 20 distinct actors.
    for (let i = 0; i < 20; i++) {
      const m = motion({ seq: 10 + i }); m.writeUInt16LE(100 + i, 1 + m[0] + 2);
      await s.udpMove('A', MOTION, m, { settle: false });
    }
    await s.flush();
    // The budget refills on the backend's clock, and a loaded scheduler can let the backend drain
    // the datagram queue long after the sender finished (it often sends all 140 in 1 ms), so the
    // send time does not bound the refill. B's arrival time does: the backend spent the credit for
    // each delivery before B saw it. So, at every delivery in arrival order, the bytes spent so far
    // (POSE 75, MOTION 90, and a MOTION also needs the 400-byte reserve left over when it goes) fit
    // in a full bucket plus the refill until then (+1 ms: the backend counts whole milliseconds).
    const since = f => Math.ceil(f.at - started) + 1;
    let spent = 0;
    for (const [k, d] of ofA(b.dgrams, POSE, MOTION).entries()) {
      const bytes = d.type === POSE ? 75 : 90, ms = since(d), allowed = UDP_CAP + UDP_PER_MS * ms;
      assert.ok(spent + bytes + (d.type === MOTION ? UDP_RESERVE : 0) <= allowed,
        `${backend.name}: UDP datagram #${k + 1} (${d.type === POSE ? 'POSE' : 'MOTION'}) reached B ${ms} ms after the burst began ` +
        `with ${spent} bytes already spent (budget allows ${allowed})`);
      spent += bytes;
    }
    // TCP spills: one POSE and one MOTION per 100 ms, also by arrival time.
    const spilled = (list, what) => list.forEach((f, k) => assert.ok(k + 1 <= 1 + Math.floor(since(f) / 100),
      `${backend.name}: spilled ${what} #${k + 1} reached B ${since(f)} ms after the burst began`));
    const poseSpills = ofA(b.frames, POSE).slice(tcp0), motionSpills = ofA(b.frames, MOTION);
    spilled(poseSpills, 'POSE'); spilled(motionSpills, 'MOTION');
    const udpPoses = ofA(b.dgrams, POSE).length, udpMotions = ofA(b.dgrams, MOTION).length;
    assert.ok(udpPoses >= 65, `${backend.name}: only ${udpPoses} UDP poses (a full 4875-byte bucket holds 65)`);
    assert.ok(udpPoses + poseSpills.length <= 120 && udpMotions + motionSpills.length <= 20, `${backend.name}: duplicated movement`);
    // A starved POSE always spills when none has for 100 ms (the first one does), and a starved
    // MOTION does when no MOTION went by UDP in the last 100 ms (certain when none did).
    if (udpPoses < 120) assert.ok(poseSpills.length >= 1, `${backend.name}: ${120 - udpPoses} starved POSE but none spilled to TCP`);
    if (!udpMotions) assert.ok(motionSpills.length >= 1, `${backend.name}: every MOTION starved but none spilled to TCP`);
    assert.ok(!a.closed && !b.closed);
    // Starvation proper needs the burst to outrun the refill, which a stalled backend may not do.
    return { conclusive: udpPoses < 120 && !udpMotions, udpPoses, spills: poseSpills.length, udpMotions, motionSpills: motionSpills.length };
  } finally { s.close(); }
}

// ---- relay-only: a relay room may hold several teams. UDP movement is team scoped: another team
// in the same area gets neither the datagrams nor TCP conversions of them, only the sender's
// reliable TCP pose copy (as before UDP); teammates there do not count toward its budget share.
async function relayUdpTeams() {
  const backend = await startRelay();
  const s = new Session(backend);
  try {
    await s.join('A', 'B');
    const x = await connect(backend.port, 'X', 99, 'other'); s.peers.set('X', x); s.byId.set(x.id, 'X');
    for (const n of ['A', 'B', 'X']) { await s.udpUp(n); await s.place(n, 'F001r', 1, 1); }
    for (const n of ['A', 'B', 'X']) { await s.udpScene(n); }
    await s.pose('A', { tick: 10 });
    await s.udpMove('A', POSE, pose({ tick: 11 }));
    await s.udpMove('X', POSE, pose({ tick: 12 }));
    const t = s.trace(new Set([POSE])), u = s.udpTrace();
    assert.strictEqual(count(t.X, POSE, 'A'), 1, t.X.join('\n'));      // the TCP copy only
    assert.strictEqual(udpCount(u.X, POSE), 0);
    assert.strictEqual(udpCount(u.B, POSE, 'A'), 1);
    assert.strictEqual(udpCount(u.A, POSE) + udpCount(u.B, POSE, 'X') + count(t.A, POSE, 'X') + count(t.B, POSE, 'X'), 0);
  } finally { s.close(); await backend.stop(); }
}

// ---- relay-only: the relay never disconnects for a malformed optional object message
// (the C host closes on a malformed 0x32/0x34), and scopes object events by team.
async function relayOnly() {
  const backend = await startRelay();
  const s = new Session(backend);
  try {
    await s.join('A', 'B');
    const x = await connect(backend.port, 'X', 99, 'other'); s.peers.set('X', x); s.byId.set(x.id, 'X');
    for (const n of ['A', 'B', 'X']) { await s.place(n, 'F001r', 1, 1, 5); await s.pose(n); }
    for (const b of [Buffer.from([1]), prop(PH.THROW, 1), prop(PH.CARRY, 1, { profile: 0x1f1 }).subarray(0, 50)]) {
      await s.send('A', PROPS_ALL, b); await s.send('A', PROP, b);
    }
    await s.send('A', PROP, prop(PH.CARRY, 2, { profile: 0x1f1 })); // legacy vase type: profile 0x1f0 only
    await s.send('A', PROPS_ALL, prop(PH.CARRY, 3));
    await s.send('X', PROPS_ALL, prop(PH.CARRY, 1));                  // other team: own arbitration
    await s.send('A', PROP_EVENT, prop(PH.THROW, 4));
    await s.send('A', SKEL, skel(600, 1));
    await s.sync();
    const t = s.trace();
    assert.ok(!s.peer('A').closed, 'relay closed a peer for a malformed optional message');
    assert.strictEqual(count(t.B, PROPS_ALL, 'A'), 1);
    assert.strictEqual(count(t.B, PROP, 'A'), 0);
    assert.strictEqual(count(t.B, PROP_EVENT, 'A'), 1);
    assert.strictEqual(count(t.X, PROPS_ALL) + count(t.X, PROP_EVENT) + count(t.B, PROPS_ALL, 'X'), 0);
    assert.strictEqual(t.X.filter(l => l.startsWith('36 from=host ')).length, 0);
    assert.strictEqual(count(t.B, SKEL), 0);
  } finally { s.close(); await backend.stop(); }
  // The relay can hold several teams in one room: the four-player cap is per room+team.
  const cap = await startRelay();
  const c = new Session(cap);
  try {
    await c.join('A', 'B', 'C', 'D');
    const other = await connect(cap.port, 'X', 99, 'other'); c.peers.set('X', other);
    await c.refused('E', 'E0');
    assert.ok(other.id > 0, 'another team in the same room is not counted against this team');
    assert.ok(c.peer('E0').frames.some(f => f.type === ERROR && f.body.subarray(1).toString() === 'Session full (4 players)'));
  } finally { c.close(); await cap.stop(); }
}

// A HELLO from another build (or one too short to carry a version) gets one readable ERROR, then close.
// ---- relay-only: a player that stops reading is released at the C host's TX_MAX (128 KiB)
// instead of being buffered without bound, and a large WORLD_REQUEST replay paces to its reader.
// soak4 (relay, deaf-reader fault) measured up to 336 KB owed to a non-reading player; directly,
// the relay queued 15 MB for one and never let it go, holding its seat ("Session full").
const TX_MAX = 128 * 1024;
async function relaySlowReader() {
  const { server, rooms } = createRelay({ log: m => process.env.SST_PARITY_TRACE && console.log(m) });
  await new Promise(r => server.listen(0, '127.0.0.1', r));
  const port = server.address().port;
  const queueOf = name => { for (const r of rooms.values()) for (const p of r.players.values()) if (p.name === name && p.sock) return p.sock; return null; };
  const peers = [];
  try {
    const frozen = await connect(port, 'F', 101), b = await connect(port, 'B', 102), c = await connect(port, 'C', 103), d = await connect(port, 'D', 104);
    peers.push(frozen, b, c, d);
    for (const x of peers) { x.sock.write(frame(SCENE, scene('F001r', 1, 1))); await ping(x); }
    frozen.sock.pause();                                          // stops reading, keeps sending
    const keepAlive = setInterval(() => frozen.sock.write(frame(PING, Buffer.alloc(4, 1))), 50);
    let maxQueue = 0;
    const sampler = setInterval(() => { const q = queueOf('F'); if (q) maxQueue = Math.max(maxQueue, q.writableLength); }, 1);
    // Reliable same-area POSEs (43 bytes forwarded) past what loopback kernel buffers absorb.
    const poses = Math.ceil(floodFrames() * 505 / 43);
    let released = false;
    for (let i = 0; i < poses && !released; i += 2000) {
      await s_burst(b, Array.from({ length: 2000 }, (_, j) => frame(POSE, pose({ tick: i + j + 1 }))));
      const q = queueOf('F'); released = !q || q.writableEnded;
    }
    clearInterval(keepAlive);
    assert.ok(released, `relay kept a non-reading player (queue ${queueOf('F')?.writableLength} bytes)`);
    assert.ok(maxQueue <= TX_MAX + 64, `relay queued ${maxQueue} bytes for a non-reading player (limit ${TX_MAX})`);
    const left = until(b, f => f.type === LEAVE && f.body.readUInt16LE(0) === frozen.id, 20000);
    frozen.sock.resume();                                         // a recovered game finds an orderly close
    await left; await frozen.done;
    clearInterval(sampler);
    // The seat is free again, and a large cache replays completely to a normal reader.
    // More than loopback kernel buffers absorb, and the reader looks away briefly: only pacing
    // (not one synchronous burst against the 128 KiB bound) delivers it.
    const flags = Math.min(196, Math.ceil(floodFrames() * 505 / 11 / 4000)) * 4000; // kinds 4..15 hold 196 bursts
    for (let i = 0; i < flags; i += 4000)
      await s_burst(b, Array.from({ length: 4000 }, (_, j) => frame(FLAG, flag(4 + ((i + j) >> 16), (i + j) & 0xffff, 1))));
    const e = await connect(port, 'E', 105); peers.push(e);
    const req = Buffer.alloc(4); req.writeUInt32LE(77);
    const done = until(e, f => f.type === WORLD_DONE && f.body.equals(req), 30000);
    e.sock.pause();
    e.sock.write(frame(WORLD_REQUEST, req));
    await new Promise(r => setTimeout(r, 500));
    e.sock.resume();
    await done;
    const replayed = e.frames.filter(f => f.type === FLAG && f.body.readUInt16LE(0) === 0).length;
    assert.strictEqual(replayed, flags, `replay delivered ${replayed} of ${flags} flags`);
    assert.ok(!e.closed, 'a reader of a large replay was released');
  } finally {
    for (const x of peers) x.sock.destroy();
    await new Promise(r => server.close(r));
  }
}
// ---- relay-only: a WORLD_REQUEST in the middle of a replay pass (sst_host.c twin: host_catchup_test
// mid_pass_request). Loopback kernel buffers make the pause point of a real socket arbitrary, so the
// relay gets an in-memory socket whose send queue the test fills and drains itself.
class MemorySocket extends require('events').EventEmitter {
  constructor() { super(); this.remoteAddress = '127.0.0.1'; this.writableLength = 0; this.chunks = []; this.destroyed = false; this.writableEnded = false; }
  setNoDelay() {}
  pause() {}
  resume() {}
  write(b) { this.chunks.push(Buffer.from(b)); this.writableLength += b.length; return true; }
  end(b, cb) { if (typeof b === 'function') [cb, b] = [b, null]; if (b) this.write(b); this.writableEnded = true; if (cb) cb(); }
  destroy() { if (!this.destroyed) { this.destroyed = true; this.emit('close'); } }
  // The reader takes whole frames worth at most `bytes` (each send() is one frame) and any filler.
  read(bytes = Infinity) {
    const frames = [];
    let taken = 0;
    while (this.chunks.length && taken + this.chunks[0].length <= bytes) {
      const c = this.chunks.shift(); taken += c.length;
      assert.strictEqual(c.readUInt32LE(0) + 4, c.length, 'one frame per write');
      frames.push({ type: c[4], body: c.subarray(5) });
    }
    this.writableLength = this.chunks.reduce((n, c) => n + c.length, 0); // the filler goes with the first read
    return frames;
  }
}
// A requester that disconnects mid-pass: the paused replay is dropped, a late 'drain' writes nothing.
async function relayMidPassClose() {
  const { server, rooms } = createRelay({ log: () => {} });
  const sock = new MemorySocket();
  try {
    server.emit('connection', sock);
    const hello = Buffer.alloc(2); hello.writeUInt16LE(PROTO);
    sock.emit('data', frame(HELLO, hello, strBuf('A'), strBuf(ROOM), strBuf(TEAM), Buffer.alloc(16, 1)));
    sock.read();
    const chests = new Map(); for (let i = 0; i < 5388; i++) chests.set(i, 2);
    rooms.get(ROOM).chests.set(TEAM, chests);
    sock.writableLength = TX_MAX / 2 - 1100;
    sock.emit('data', frame(WORLD_REQUEST, Buffer.from([1, 0, 0, 0])));
    const p = [...rooms.get(ROOM).players.values()].find(o => o.name === 'A');
    assert.ok(p && p.replay && p.replay.chests.left, 'request did not stall');
    sock.destroy(); sock.read();
    sock.emit('drain');
    assert.strictEqual(sock.chunks.length, 0, 'a closed requester was written to');
  } finally { await new Promise(r => server.close(() => r())); }
}
async function relayMidPass(tagged, inFlags, learned = false) {
  const { server, rooms } = createRelay({ log: m => process.env.SST_PARITY_TRACE && console.log(m) });
  const sock = new MemorySocket();
  try {
    server.emit('connection', sock);
    const hello = Buffer.alloc(2); hello.writeUInt16LE(PROTO);
    sock.emit('data', frame(HELLO, hello, strBuf('A'), strBuf(ROOM), strBuf(TEAM), Buffer.alloc(16, 1)));
    assert.ok(sock.read().some(f => f.type === WELCOME), 'no WELCOME');
    const r = rooms.get(ROOM), chests = new Map(), flags = new Map(), CHESTS = 5388;
    for (let i = 0; i < CHESTS; i++) chests.set(i, 2);
    for (let k = 0; k < 16 * 65536; k += 97) flags.set(k, k % 255 + 1);
    r.chests.set(TEAM, chests); r.teams.set(TEAM, flags);
    const seen = () => ({ chests: new Map(), flags: new Map(), done: [] });
    const take = (s, frames) => {
      for (const f of frames) {
        if (f.type === CHEST) { const i = f.body.readUInt16LE(2); s.chests.set(i, (s.chests.get(i) || 0) + 1); }
        else if (f.type === FLAG) { const k = f.body[2] << 16 | f.body.readUInt16LE(3); s.flags.set(k, (s.flags.get(k) || 0) + 1); }
        else if (f.type === WORLD_DONE) { s.done.push(f.body.readUInt32LE(0)); s.flagsBeforeDone = s.flags.size; }
      }
    };
    const req = tag => { const b = Buffer.alloc(tag ? 4 : 0); if (tag) b.writeUInt32LE(tag); sock.emit('data', frame(WORLD_REQUEST, b)); };
    // Request 1 stalls part way, behind filler: in the chest pass, or past it in the flags.
    sock.writableLength = TX_MAX / 2 - (inFlags ? 11 * CHESTS + 4800 : 1100);
    req(1);
    let s = seen(); take(s, sock.read());
    if (inFlags) assert.ok(s.chests.size === CHESTS && s.flags.size > 0 && s.flags.size < flags.size && !s.done.length, 'request 1 did not stall in the flags');
    else assert.ok(s.chests.size > 1 && s.chests.size < CHESTS && !s.flags.size, 'request 1 did not stall in the chests');
    // The game discarded all of that and asks again while the pass is still running.
    s = seen();
    if (learned) {
      // Keys change under the pass: one learned below the cursor and one above, and a cached flag
      // cleared (a quest chest claim), so the next request sees a new key array.
      for (const k of [5, 16 * 65536 - 3]) flags.set(k, k % 255 + 1);
      for (const k of [97 * 50, 97 * 51, 97 * 52]) flags.delete(k);
      flags.sorted = null;
    }
    req(tagged ? 2 : 0);
    for (let rounds = 0; rounds < 100000; rounds++) {
      const frames = sock.read(4096);
      take(s, frames);
      if (!frames.length && !sock.chunks.length) break;
      sock.emit('drain');
    }
    take(s, sock.read());
    assert.strictEqual(s.chests.size, CHESTS, `${s.chests.size} of ${CHESTS} chests after the request`);
    assert.ok([...s.chests.values()].every(n => n === 1), 'a chest replayed twice');
    assert.strictEqual(s.flags.size, flags.size, `${s.flags.size} of ${flags.size} flags after the request`);
    assert.ok([...s.flags.values()].every(n => n === 1), 'a flag replayed twice');
    assert.deepStrictEqual(s.done, [tagged ? 2 : 1]);
    // The marker follows every flag of its own turn (all of them for a tagged request 2).
    if (tagged) assert.strictEqual(s.flagsBeforeDone, flags.size, 'WORLD_DONE before the end of its flag turn');
  } finally {
    sock.destroy();
    await new Promise(r => server.close(() => r()));
  }
}
// sst_host.c catchup() walks the live cache slot by slot, so a chest or flag learned after a pass
// began is replayed by it when it lies ahead of the cursor (within the turn) and not when it lies
// behind it. The relay pass is a sorted key array: without a new request it must still pick up
// keys learned ahead of its cursor, before the turn's WORLD_DONE.
async function relayPassLearns(inFlags) {
  const { server, rooms } = createRelay({ log: () => {} });
  const sock = new MemorySocket();
  try {
    server.emit('connection', sock);
    const hello = Buffer.alloc(2); hello.writeUInt16LE(PROTO);
    sock.emit('data', frame(HELLO, hello, strBuf('A'), strBuf(ROOM), strBuf(TEAM), Buffer.alloc(16, 1)));
    sock.read();
    const r = rooms.get(ROOM), chests = new Map(), flags = new Map(), CHESTS = 5388;
    for (let i = 0; i < CHESTS; i += 2) chests.set(i, 2);
    for (let k = 0; k < 16 * 65536; k += 97) flags.set(k, k % 255 + 1);
    r.chests.set(TEAM, chests); r.teams.set(TEAM, flags);
    const seen = { chests: new Map(), flags: new Map(), done: [] };
    const take = frames => {
      for (const f of frames) {
        if (f.type === CHEST) { const i = f.body.readUInt16LE(2); seen.chests.set(i, (seen.chests.get(i) || 0) + 1); }
        else if (f.type === FLAG) { const k = f.body[2] << 16 | f.body.readUInt16LE(3); seen.flags.set(k, (seen.flags.get(k) || 0) + 1); }
        else if (f.type === WORLD_DONE) { seen.done.push(f.body.readUInt32LE(0)); seen.flagsBeforeDone = new Set(seen.flags.keys()); }
      }
    };
    sock.writableLength = TX_MAX / 2 - (inFlags ? 11 * (CHESTS / 2) + 4800 : 1100);
    sock.emit('data', frame(WORLD_REQUEST, Buffer.from([1, 0, 0, 0])));
    take(sock.read());
    assert.ok(!seen.done.length && (inFlags ? seen.flags.size > 0 && seen.flags.size < flags.size : seen.chests.size > 1 && !seen.flags.size), 'request 1 did not stall');
    const last = inFlags ? Math.max(...seen.flags.keys()) : Math.max(...seen.chests.keys());
    // Learned with no new request: right after the last key sent, far ahead, and behind the cursor.
    const ahead = [last + 1, inFlags ? 16 * 65536 - 3 : CHESTS - 1], behind = inFlags ? 5 : 1;
    const cache = inFlags ? flags : chests;
    for (const k of [...ahead, behind]) cache.set(k, inFlags ? k % 255 + 1 : 3);
    if (!inFlags) flags.set(16 * 65536 - 3, 7); // the flag pass has not begun: all of it is ahead
    sock.emit('drain'); // the reader took everything: the pass resumes
    for (let rounds = 0; rounds < 100000; rounds++) {
      const frames = sock.read(4096);
      take(frames);
      if (!frames.length && !sock.chunks.length) break;
      sock.emit('drain');
    }
    take(sock.read());
    const got = inFlags ? seen.flags : seen.chests;
    for (const k of ahead) assert.strictEqual(got.get(k), 1, `${inFlags ? 'flag' : 'chest'} ${k} learned ahead of the cursor replayed ${got.get(k) || 0} times`);
    assert.ok(!got.has(behind), `${inFlags ? 'flag' : 'chest'} ${behind} behind the cursor was replayed (the host does not)`);
    assert.ok([...seen.chests.values(), ...seen.flags.values()].every(n => n === 1), 'a key replayed twice');
    assert.deepStrictEqual(seen.done, [1]);
    for (const k of inFlags ? ahead : [16 * 65536 - 3]) assert.ok(seen.flagsBeforeDone.has(k), `WORLD_DONE before learned flag ${k}`);
  } finally {
    sock.destroy();
    await new Promise(r => server.close(() => r()));
  }
}
// The same in an extended turn: request 1 stalls in the flags, tagged request 2 extends the pass
// to one full turn from that cursor (c0), and after it wraps the keys change ahead of the cursor
// (one learned, one cleared) and behind the turn's end (one learned at c0 + 1). Twin of
// host_catchup_test pass_learns_wrapped.
async function relayPassLearnsWrapped() {
  const { server, rooms } = createRelay({ log: () => {} });
  const sock = new MemorySocket();
  try {
    server.emit('connection', sock);
    const hello = Buffer.alloc(2); hello.writeUInt16LE(PROTO);
    sock.emit('data', frame(HELLO, hello, strBuf('A'), strBuf(ROOM), strBuf(TEAM), Buffer.alloc(16, 1)));
    sock.read();
    const r = rooms.get(ROOM), chests = new Map(), flags = new Map(), CHESTS = 5388;
    for (let i = 0; i < CHESTS; i++) chests.set(i, 2);
    for (let k = 0; k < 16 * 65536; k += 97) flags.set(k, k % 255 + 1);
    r.chests.set(TEAM, chests); r.teams.set(TEAM, flags);
    let seen = { flags: new Map(), done: [], last: -1 };
    const take = frames => {
      for (const f of frames) {
        if (f.type === FLAG) { const k = f.body[2] << 16 | f.body.readUInt16LE(3); seen.flags.set(k, (seen.flags.get(k) || 0) + 1); seen.last = k; }
        else if (f.type === WORLD_DONE) { seen.done.push(f.body.readUInt32LE(0)); seen.flagsBeforeDone = new Set(seen.flags.keys()); }
      }
    };
    sock.writableLength = TX_MAX / 2 - (11 * CHESTS + 4800);
    sock.emit('data', frame(WORLD_REQUEST, Buffer.from([1, 0, 0, 0])));
    // Each drain below adds only ~2 KB behind filler, so the cursor stays close to what was read.
    const slow = () => { take(sock.read()); sock.writableLength += TX_MAX / 2 - 2000; sock.emit('drain'); };
    for (let rounds = 0; rounds < 100000 && seen.last < 97 * 5000; rounds++) slow();
    take(sock.read());
    const c0 = seen.last + 1;
    assert.ok(c0 > 97 * 1000 && c0 < 15 * 65536 && !seen.done.length, `request 1 did not stall mid-flags (cursor ${c0})`);
    seen = { flags: new Map(), done: [], last: -1 };
    sock.emit('data', frame(WORLD_REQUEST, Buffer.from([2, 0, 0, 0])));
    // Drain until the turn has wrapped and passed a few thousand keys, then take all that is queued.
    for (let rounds = 0; rounds < 100000 && !(seen.last >= 0 && seen.last < 97 * 2000); rounds++) slow();
    take(sock.read());
    const cur = seen.last + 1;
    assert.ok(cur > 0 && cur + 2 * 97 < c0 && !seen.done.length, `the turn did not stall after wrapping (cursor ${cur}, end ${c0})`);
    const learned = cur, pastEnd = c0 + 1, cleared = Math.ceil((cur + 1) / 97) * 97;
    assert.ok(flags.has(cleared) && !flags.has(learned) && !flags.has(pastEnd), 'test keys');
    flags.set(learned, learned % 255 + 1); flags.set(pastEnd, pastEnd % 255 + 1); flags.delete(cleared); flags.sorted = null;
    sock.emit('drain');
    for (let rounds = 0; rounds < 100000; rounds++) {
      const frames = sock.read(4096);
      take(frames);
      if (!frames.length && !sock.chunks.length) break;
      sock.emit('drain');
    }
    take(sock.read());
    assert.strictEqual(seen.flags.get(learned), 1, `flag ${learned} learned ahead of the wrapped cursor replayed ${seen.flags.get(learned) || 0} times`);
    assert.ok(!seen.flags.has(pastEnd), `flag ${pastEnd} past the turn's end was replayed (the host does not)`);
    assert.ok(!seen.flags.has(cleared), `cleared flag ${cleared} was replayed`);
    assert.ok([...seen.flags.values()].every(n => n === 1), 'a flag replayed twice');
    assert.deepStrictEqual(seen.done, [2]);
    assert.ok(seen.flagsBeforeDone.has(learned) && seen.flagsBeforeDone.size === flags.size - 1, `WORLD_DONE 2 after ${seen.flagsBeforeDone.size} of ${flags.size - 1} flags of its turn`);
  } finally {
    sock.destroy();
    await new Promise(r => server.close(() => r()));
  }
}
async function s_burst(c, frames) { for (const f of frames) c.sock.write(f); await ping(c); }

function rejectedHello(port, body, type = HELLO) {
  return new Promise((resolve, reject) => {
    const sock = net.connect(port, '127.0.0.1', () => sock.write(frame(type, body)));
    let buf = Buffer.alloc(0); const types = [];
    sock.on('data', d => { buf = Buffer.concat([buf, d]); });
    sock.on('close', () => {
      while (buf.length >= 4 && buf.length >= 4 + buf.readUInt32LE(0)) {
        const len = buf.readUInt32LE(0); types.push({ type: buf[4], body: buf.subarray(5, 4 + len) }); buf = buf.subarray(4 + len);
      }
      if (types.length !== 1 || types[0].type !== ERROR) return reject(new Error(`expected one ERROR, got ${JSON.stringify(types.map(f => f.type))}`));
      resolve(types[0].body.subarray(1, 1 + types[0].body[0]).toString('utf8'));
    });
    sock.on('error', () => {});
    setTimeout(() => { sock.destroy(); }, 3000);
  });
}
// A current-protocol HELLO is parsed like sst_host.c hello(): strings under 64 bytes without NUL,
// then exactly 16 session bytes. Anything but HELLO first is refused too.
async function helloGate(backend) {
  const proto = Buffer.alloc(2); proto.writeUInt16LE(PROTO);
  const hello = (name, session = Buffer.alloc(16, 7)) => Buffer.concat([proto, name, strBuf(ROOM), strBuf(TEAM), session]);
  const cases = [[hello(strBuf('n'.repeat(64))), 'Invalid join request'], [hello(Buffer.from([2, 0x41, 0])), 'Invalid join request'],
    [hello(strBuf('n'), Buffer.alloc(15)), 'Invalid join request'], [hello(strBuf('n'), Buffer.alloc(17)), 'Invalid join request']];
  for (const [body, why] of cases) assert.strictEqual(await rejectedHello(backend.port, body), why);
  assert.strictEqual(await rejectedHello(backend.port, Buffer.alloc(4), PING), 'Expected join request');
}
// sst_host.c keeps a joiner's raw team bytes and re-sends them with str() (cut on a code-point
// boundary, never re-encoded). Teams that are not valid UTF-8 must reach teammates byte for byte.
const RAW_TEAMS = [Buffer.from([0x74, 0xff, 0x6d]), Buffer.from([0x74, 0x65, 0x61, 0x6d, 0xc3])];
async function rawTeam(backend, team) {
  const a = await connect(backend.port, 'A', 80, team);
  const b = await connect(backend.port, 'B', 81, team);
  const isJoin = f => f.type === JOIN && f.body.readUInt16LE(0) === a.id;
  const join = b.frames.find(isJoin) || await until(b, isJoin);
  const n = join.body[2], at = 3 + n;
  for (const c of [a, b]) { c.sock.destroy(); await c.done; }
  return join.body.subarray(at + 1, at + 1 + join.body[at]).toString('hex');
}
async function versionGate(backend) {
  const old = Buffer.alloc(2); old.writeUInt16LE(PROTO - 1);
  const full = Buffer.concat([old, strBuf('old'), strBuf(ROOM), strBuf(TEAM), Buffer.alloc(16, 9)]);
  for (const [body, sent] of [[full, `you ${PROTO - 1}`], [old, `you ${PROTO - 1}`], [Buffer.from([1]), 'no protocol sent']]) {
    const why = await rejectedHello(backend.port, body);
    assert.match(why, /^Update the mod: protocol mismatch \(/);
    assert.ok(why.includes(sent) && why.includes(String(PROTO)), why);
  }
}

(async () => {
  let failures = 0;
  for (const sc of scenarios) {
    if (process.env.SST_PARITY_ONLY && !sc.name.includes(process.env.SST_PARITY_ONLY)) continue;
    const traces = [];
    for (const start of [startHost, startRelay]) {
      const backend = await start(sc.room);
      const s = new Session(backend);
      try {
        await sc.run(s);
        traces.push({ name: backend.name, ids: s.ids(), trace: s.trace(sc.compare), udp: s.udpTrace() });
      } catch (e) { traces.push({ name: backend.name, error: e }); } finally { s.close(); await backend.stop(); }
    }
    const [host, relay] = traces;
    try {
      for (const b of traces) if (b.error) throw new Error(`${b.name} script failed: ${b.error.message}`);
      assert.deepStrictEqual(relay.ids, host.ids, 'player IDs differ');
      for (const peer of Object.keys(host.trace))
        assert.deepStrictEqual(relay.trace[peer], host.trace[peer], `receiver ${peer} differs`);
      assert.deepStrictEqual(Object.keys(relay.udp), Object.keys(host.udp), 'UDP receivers differ');
      for (const peer of Object.keys(host.udp))
        assert.deepStrictEqual(relay.udp[peer], host.udp[peer], `UDP receiver ${peer} differs`);
      if (process.env.SST_PARITY_TRACE) console.log(JSON.stringify({ tcp: host.trace, udp: host.udp }, null, 1));
      sc.check(host.trace, host.udp);
      const frames = Object.values(host.trace).reduce((n, l) => n + l.length - 1, 0) +
        Object.values(host.udp).reduce((n, l) => n + l.length - 1, 0);
      console.log(`parity ok: ${sc.name} (${frames} compared frames)`);
    } catch (e) {
      failures++;
      console.error(`PARITY FAIL: ${sc.name}\n${e.message}`);
    }
  }
  for (const start of [startHost, startRelay]) {
    const backend = await start();
    try {
      const n = await backpressure(backend);
      console.log(`backpressure ok: ${backend.name} delivered ${n} SKEL, kept ANIM and the reliable marker`);
    } catch (e) { failures++; console.error(`BACKPRESSURE FAIL: ${e.message}`); } finally { await backend.stop(); }
  }
  for (const [team, expected] of [[RAW_TEAMS[0], '74ff6d'], [RAW_TEAMS[1], '7465616d']]) {
    const sent = {};
    for (const start of [startHost, startRelay]) {
      const backend = await start();
      try { sent[backend.name] = await rawTeam(backend, team); }
      catch (e) { failures++; console.error(`RAW TEAM FAIL: ${backend.name}: ${e.message}`); } finally { await backend.stop(); }
    }
    if (Object.keys(sent).length !== 2) continue;
    try {
      assert.strictEqual(sent['C host'], expected, 'C host PLAYER_JOIN team');
      assert.strictEqual(sent['Node relay'], sent['C host'], 'relay PLAYER_JOIN team bytes differ from the host');
      console.log(`raw team ok: team ${team.toString('hex')} reaches teammates as ${expected} on both backends`);
    } catch (e) { failures++; console.error(`RAW TEAM FAIL: ${e.message}`); }
  }
  for (const start of [startHost, startRelay]) {
    const backend = await start();
    try {
      await versionGate(backend); console.log(`version gate ok: ${backend.name} rejects other/missing protocol with a reason`);
      await helloGate(backend); console.log(`hello gate ok: ${backend.name} rejects malformed joins and a non-HELLO first frame with the host reasons`);
    }
    catch (e) { failures++; console.error(`VERSION GATE FAIL: ${backend.name}: ${e.message}`); } finally { await backend.stop(); }
  }
  // A pass where the backend drained the burst so slowly that the refill kept up proves nothing
  // about starvation (its byte budget is still checked): retry, a bounded number of times.
  for (const start of [startHost, startRelay]) {
    for (let attempt = 1; ; attempt++) {
      const backend = await start();
      let r = null;
      try { r = await udpStarvation(backend); } catch (e) { failures++; console.error(`UDP STARVATION FAIL: ${e.message}`); }
      finally { await backend.stop(); }
      if (!r) break;
      const tally = `${r.udpPoses} UDP + ${r.spills} spilled POSE, ${r.udpMotions} UDP + ${r.motionSpills} spilled MOTION`;
      if (r.conclusive) { console.log(`UDP starvation ok: ${backend.name} ${tally}`); break; }
      if (attempt === 3) { failures++; console.error(`UDP STARVATION FAIL: ${backend.name}: never starved in ${attempt} bursts (last ${tally})`); break; }
      console.log(`UDP starvation inconclusive: ${backend.name} ${tally} (the refill kept up); retrying`);
    }
  }
  try { await relayUdpTeams(); console.log('relay UDP teams ok: datagrams stay within the team; other teams keep the TCP pose copy'); }
  catch (e) { failures++; console.error(`RELAY UDP TEAMS FAIL: ${e.message}`); }
  try { await relayOnly(); console.log('relay-only ok: malformed 0x32/0x34 ignored without disconnect, team scoping, per-team four-player cap'); }
  catch (e) { failures++; console.error(`RELAY-ONLY FAIL: ${e.message}`); }
  for (const learned of [false, true]) for (const [tagged, inFlags] of [[false, false], [true, false], [false, true], [true, true]]) {
    const what = `${tagged ? 'tagged' : 'untagged'} request in the ${inFlags ? 'flag' : 'chest'} pass${learned ? ' after flags changed' : ''}`;
    try { await relayMidPass(tagged, inFlags, learned); console.log(`relay mid-pass ok: ${what} replays every chest and flag once`); }
    catch (e) { failures++; console.error(`RELAY MID-PASS FAIL (${what}): ${e.message}`); }
  }
  for (const inFlags of [false, true]) {
    const what = `${inFlags ? 'flag' : 'chest'} pass`;
    try { await relayPassLearns(inFlags); console.log(`relay pass learns ok: keys learned ahead of the ${what} cursor are replayed once`); }
    catch (e) { failures++; console.error(`RELAY PASS LEARNS FAIL (${what}): ${e.message}`); }
  }
  try { await relayPassLearnsWrapped(); console.log('relay pass learns ok: an extended, wrapped turn replays keys learned ahead of its cursor, not past its end'); }
  catch (e) { failures++; console.error(`RELAY PASS LEARNS WRAPPED FAIL: ${e.message}`); }
  try { await relayMidPassClose(); console.log('relay mid-pass close ok: a requester leaving mid-pass gets nothing more'); }
  catch (e) { failures++; console.error(`RELAY MID-PASS CLOSE FAIL: ${e.message}`); }
  try { await relaySlowReader(); console.log('relay slow reader ok: released at 128 KiB, seat freed, large replay paced to WORLD_DONE'); }
  catch (e) { failures++; console.error(`RELAY SLOW READER FAIL: ${e.message}`); }
  if (failures) { console.error(`relay parity: ${failures} failure(s)`); process.exit(1); }
  console.log('relay parity PASS: C host and Node relay agree on 0x12/0x32/0x33/0x34/0x35/0x36, UDP movement, FLAG/CHEST/world replay, reconnect and ERROR delivery');
})().catch(e => { console.error(e); process.exit(1); });
