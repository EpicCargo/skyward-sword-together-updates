// SPDX-License-Identifier: MIT
// Relay parity: the same scripted frame sequences run against the built-in C host (a
// host_fixture binary built from the client sources) and the standalone Node relay
// (server/relay.js). For the optional SKEL 0x12, ENEMY_ANIM 0x35 and object messages
// 0x32/0x34/0x36, every receiver must get the same frames in the same order, byte for byte
// (sender IDs are mapped to player names). Backpressure is compared by property, since both
// thresholds sit behind kernel socket buffers.
// Usage: node tests/relay_parity_test.js build/host_fixture
'use strict';
const assert = require('assert');
const net = require('net');
const path = require('path');
const { spawn } = require('child_process');
// SST_RELAY_JS lets a reviewer point the same script at another relay build.
const { createRelay, PROTO, frame, strBuf } = require(process.env.SST_RELAY_JS ? path.resolve(process.env.SST_RELAY_JS) : path.join(__dirname, '../../server/relay.js'));

const HELLO = 0x01, WELCOME = 0x02, LEAVE = 0x04, ERROR = 0x05, PING = 0x06, PONG = 0x07, SCENE = 0x10, POSE = 0x11,
  SKEL = 0x12, RESYNC = 0x22, ENEMY = 0x30, MOTION = 0x31, PROP = 0x32, PROPS_ALL = 0x34, ANIM = 0x35, PROP_EVENT = 0x36;
const COMPARED = new Set([ERROR, SKEL, PROP, PROPS_ALL, ANIM, PROP_EVENT]);
const FORWARDED = new Set([POSE, SKEL, ENEMY, MOTION, PROP, PROPS_ALL, ANIM, PROP_EVENT]);
const ROOM = 'room', TEAM = 'team';
const fixture = process.argv[2] ? path.resolve(process.argv[2]) : path.join(__dirname, '../build/host_fixture');
const wait = ms => new Promise(r => setTimeout(r, ms));

// ---- backends
function startHost() {
  return new Promise((resolve, reject) => {
    const child = spawn(fixture, ['0', ROOM], { stdio: ['pipe', 'pipe', 'pipe'] });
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
  const { server } = createRelay();
  await new Promise(r => server.listen(0, '127.0.0.1', r));
  return { name: 'Node relay', port: server.address().port, async stop() { await new Promise(r => server.close(r)); } };
}

// ---- raw protocol peers
function connect(port, name, session, team = TEAM) {
  return new Promise((resolve, reject) => {
    const c = { name, sock: null, frames: [], buf: Buffer.alloc(0), closed: false, waiters: [], id: 0 };
    c.sock = net.connect(port, '127.0.0.1', () => {
      c.sock.setNoDelay(true);
      const hello = Buffer.alloc(2); hello.writeUInt16LE(PROTO);
      c.sock.write(frame(HELLO, hello, strBuf(name), strBuf(ROOM), strBuf(team), Buffer.alloc(16, session)));
    });
    c.sock.on('data', chunk => {
      c.buf = Buffer.concat([c.buf, chunk]);
      while (c.buf.length >= 4 && c.buf.length >= 4 + c.buf.readUInt32LE(0)) {
        const len = c.buf.readUInt32LE(0);
        const f = { type: c.buf[4], body: Buffer.from(c.buf.subarray(5, 4 + len)) };
        c.buf = c.buf.subarray(4 + len);
        c.frames.push(f);
        if (f.type === WELCOME && !c.id) { c.id = f.body.readUInt16LE(0); resolve(c); }
        c.waiters = c.waiters.filter(w => !w(f));
      }
    });
    c.sock.on('close', () => { c.closed = true; if (!c.id) reject(new Error(`${name} refused`)); });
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
  constructor(backend) { this.backend = backend; this.peers = new Map(); this.byId = new Map([[0, 'host']]); this.session = 1; }
  async join(...names) { // sequential, so both backends hand out identical IDs
    for (const name of names) {
      const c = await connect(this.backend.port, name, this.session++);
      this.peers.set(name, c); this.byId.set(c.id, name);
    }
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
  close() { for (const c of this.peers.values()) c.sock.destroy(); }
}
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
    await s.send('B', PROP_EVENT, prop(PH.BREAK, 1, { placed: 7 }));   // event state: not eligible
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
}

// A HELLO from another build (or one too short to carry a version) gets one readable ERROR, then close.
function rejectedHello(port, body) {
  return new Promise((resolve, reject) => {
    const sock = net.connect(port, '127.0.0.1', () => sock.write(frame(HELLO, body)));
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
    const traces = [];
    for (const start of [startHost, startRelay]) {
      const backend = await start();
      const s = new Session(backend);
      try {
        await sc.run(s);
        traces.push({ name: backend.name, ids: s.ids(), trace: s.trace(sc.compare) });
      } finally { s.close(); await backend.stop(); }
    }
    const [host, relay] = traces;
    try {
      assert.deepStrictEqual(relay.ids, host.ids, 'player IDs differ');
      for (const peer of Object.keys(host.trace))
        assert.deepStrictEqual(relay.trace[peer], host.trace[peer], `receiver ${peer} differs`);
      sc.check(host.trace);
      const frames = Object.values(host.trace).reduce((n, l) => n + l.length - 1, 0);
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
  for (const start of [startHost, startRelay]) {
    const backend = await start();
    try { await versionGate(backend); console.log(`version gate ok: ${backend.name} rejects other/missing protocol with a reason`); }
    catch (e) { failures++; console.error(`VERSION GATE FAIL: ${backend.name}: ${e.message}`); } finally { await backend.stop(); }
  }
  try { await relayOnly(); console.log('relay-only ok: malformed 0x32/0x34 ignored without disconnect, team scoping'); }
  catch (e) { failures++; console.error(`RELAY-ONLY FAIL: ${e.message}`); }
  if (failures) { console.error(`relay parity: ${failures} failure(s)`); process.exit(1); }
  console.log('relay parity PASS: C host and Node relay agree on 0x12/0x32/0x34/0x35/0x36 delivery');
})().catch(e => { console.error(e); process.exit(1); });
