// SPDX-License-Identifier: MIT
// Seeded wire fuzz for the internet-facing Node relay (server/relay.js), in process over real
// loopback TCP and UDP sockets. One uncaught exception in the relay process ends every room, so
// hostile peers must never throw, stall the event loop or grow memory without bound.
//
// Inputs: mutated valid frames of every message type (truncation, zero/oversized/garbage length
// prefixes, bad counts, hostile UTF-8, NaN/inf floats, out-of-range ids, wrong type for the session
// phase, random chunking), rapid connect/disconnect and session takeover storms, and mutated UDP
// datagrams with and without a valid token (real sockets, plus forged source endpoints).
// Invariants: no uncaught exception or rejection; every connection the relay drops is dropped for
// an expected reason (the relay's catch-all would hide a TypeError/RangeError); event-loop lag stays
// bounded; after a disconnect storm heapUsed and the rooms/players/sessions/tokens/history/caches
// return to bounds; two good clients connected throughout keep receiving each other's frames.
// Directed regression cases run first, then the seeded random cases.
//
// Usage: node tests/relay_fuzz_test.js [--seed N] [--cases N] [--seconds S] [--long] [--case N]
//   default: fixed seed, a fixed number of cases (a few seconds).
//   --long: keep generating cases for 600 s (or --seconds S), checking memory every round.
//   --case N: rerun one case (its inputs come from (seed, N) only).
'use strict';
const assert = require('assert');
const net = require('net');
const dgram = require('dgram');
const path = require('path');
const v8 = require('v8');
const vm = require('vm');

v8.setFlagsFromString('--expose-gc');
const gc = vm.runInNewContext('gc');

// Capture the relay's UDP socket so datagrams with forged source endpoints reach its handler too.
let relayUdp = null;
const createSocket = dgram.createSocket;
dgram.createSocket = (...args) => { const s = createSocket(...args); if (!relayUdp) relayUdp = s; return s; };
const { createRelay, PROTO, T, UDP, frame, strBuf, udpPack } = require(path.join(__dirname, '../../server/relay.js'));
dgram.createSocket = createSocket;

// ---- arguments
const argv = process.argv.slice(2);
const arg = (name, fallback) => { const i = argv.indexOf(name); return i >= 0 && argv[i + 1] !== undefined ? Number(argv[i + 1]) : fallback; };
const LONG = argv.includes('--long');
const SEED = arg('--seed', 0x53535431) >>> 0;
const ONLY = arg('--case', -1);
const CASES = arg('--cases', LONG ? Infinity : 300);
const SECONDS = arg('--seconds', LONG ? 600 : Infinity);
const LAG_MAX_MS = arg('--lag-ms', 1000);
const HEAP_SLACK = 64 * 1024 * 1024;
const IDLE_ROOM_TEAMS = 64; // relay.js IDLE_TEAMS

// ---- deterministic PRNG (mulberry32); every case derives its own stream from (seed, case)
function rng(seed) {
  let a = seed >>> 0;
  const next = () => {
    a = (a + 0x6d2b79f5) >>> 0;
    let t = a;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
  const r = {
    next,
    int: n => Math.floor(next() * n),
    range: (lo, hi) => lo + Math.floor(next() * (hi - lo + 1)),
    chance: p => next() < p,
    pick: list => list[Math.floor(next() * list.length)],
    bytes: n => { const b = Buffer.alloc(n); for (let i = 0; i < n; i++) b[i] = Math.floor(next() * 256); return b; },
  };
  return r;
}
const caseSeed = (seed, n) => (Math.imul(seed ^ 0x9e3779b9, 0x85ebca6b) ^ Math.imul(n + 1, 0xc2b2ae35)) >>> 0;

// ---- failure bookkeeping
const failures = [];
let currentCase = -1;
function fail(what) {
  failures.push(`${what}${currentCase >= 0 ? ` (seed ${SEED}, last case ${currentCase})` : ''}`);
  console.error(`FAIL: ${failures.at(-1)}`);
}
process.on('uncaughtException', e => { fail(`uncaught exception: ${e && e.stack || e}`); finish(); });
process.on('unhandledRejection', e => { fail(`unhandled rejection: ${e && e.stack || e}`); finish(); });

// The relay logs `drop connection: <reason> (<exception message>)`. A message outside the parser's
// own errors means an unintended exception was caught by the frame loop's catch-all.
const EXPECTED_DROP = /^drop connection: [^(]+ \((short frame|long string|NUL in string|Invalid [a-z ]+|Expected join request|Unsupported chest reward)\)$/;
const relayLog = m => {
  if (m.startsWith('drop connection:') && !EXPECTED_DROP.test(m)) fail(`unexpected relay exception: ${m}`);
};

// ---- valid bodies (the parity test's encoders)
const u16 = v => { const b = Buffer.alloc(2); b.writeUInt16LE(v & 0xffff); return b; };
const u32 = v => { const b = Buffer.alloc(4); b.writeUInt32LE(v >>> 0); return b; };
function hello(name, room, team, session) {
  return Buffer.concat([u16(PROTO), strBuf(name), strBuf(room), strBuf(team), session]);
}
function pose({ tick = 100, flags = 0x20, health = 24 } = {}) {
  const b = Buffer.alloc(36); b.writeUInt32LE(tick >>> 0, 0); b.writeUInt16LE(health, 30); b[32] = 24; b[34] = flags;
  [4, 8, 12].forEach((o, i) => b.writeFloatLE(10 * i, o));
  return b;
}
const AREA = { stage: 'F001r', room: 1, layer: 1 };
const scene = (stage = AREA.stage, room = AREA.room, layer = AREA.layer, entrance = 0) =>
  Buffer.concat([strBuf(stage), Buffer.from([room, layer, entrance])]);
function enemy(seq = 1) {
  const d = Buffer.alloc(19); d.writeUInt16LE(42, 0); d.writeUInt16LE(0x16d, 2); d.writeUInt32LE(seq, 8);
  return Buffer.concat([strBuf(AREA.stage), Buffer.from([AREA.room, AREA.layer]), d]);
}
function motionData(profile = 0x16d, seq = 1, len = 44) {
  const d = Buffer.alloc(len);
  d.writeUInt16LE(42, 0); d.writeUInt16LE(profile, 2); d.writeUInt32LE(123, 4); d.writeUInt32LE(seq, 8);
  d.writeUInt16LE(profile, 12); [100, 200, 300].forEach((v, i) => d.writeFloatLE(v, 14 + 4 * i));
  [1, 2, 3].forEach((v, i) => d.writeFloatLE(v, 32 + 4 * i));
  return d;
}
const motion = (seq = 1) => Buffer.concat([strBuf('D100'), Buffer.from([AREA.room, AREA.layer]), motionData(0x16d, seq)]);
const motionHere = (seq = 1) => Buffer.concat([strBuf('F001r'), Buffer.from([AREA.room, AREA.layer]), motionData(0x16d, seq)]);
function anim({ clip = 0x1000, frameAt = 3, length = 60, speed = 30, rate = 0, seq = 1, stage = 'D100' } = {}) {
  const d = Buffer.alloc(41);
  d.writeUInt16LE(42, 0); d.writeUInt16LE(0x16d, 2); d.writeUInt32LE(123, 4); d.writeUInt32LE(seq, 8); d.writeUInt16LE(0x16d, 12);
  d.writeUInt32LE(0x51, 14); d[18] = 1; d.writeUInt32LE(clip, 19); d[23] = 2; d[24] = 0;
  d.writeFloatLE(frameAt, 25); d.writeFloatLE(length, 29); d.writeFloatLE(speed, 33); d.writeFloatLE(rate, 37);
  return Buffer.concat([strBuf(stage), Buffer.from([AREA.room, AREA.layer]), d]);
}
function pickup({ placed = 5, params = (255 << 10) | 2, item = 2, seq = 1, token = 0n } = {}) {
  const t = Buffer.alloc(23);
  t.writeUInt16LE(placed, 0); t.writeUInt32LE(params >>> 0, 2); t.writeUInt16LE(item, 6); t.writeUInt32LE(seq >>> 0, 8);
  t.writeBigUInt64LE(BigInt(token), 12);
  return Buffer.concat([Buffer.from([0]), strBuf(AREA.stage), Buffer.from([AREA.room, AREA.layer, 0]), t.subarray(0, 20)]);
}
const flag = (kind, index, value) => Buffer.from([kind, index & 0xff, (index >> 8) & 0xff, value]);
const chest = (index, item) => Buffer.concat([u16(index), u16(item)]);
const PH = { CARRY: 1, PLACE: 2, THROW: 3, BREAK: 4, DROP: 5, REVOKE: 6 };
function prop(phase, seq, { placed = 9, profile = 0x1f1, params = 0, tick = 100, pos = [0, 0, 0],
  velocity = phase === PH.THROW ? [400, 0, 0] : null, holder = phase === PH.REVOKE ? 3 : null } = {}) {
  const stage = AREA.stage, n = stage.length, b = Buffer.alloc(103 + n);
  let o = 0;
  b[o++] = n; b.write(stage, o, 'latin1'); o += n;
  b[o++] = AREA.room; b[o++] = AREA.layer; b[o++] = 0;
  b.writeUInt16LE(placed, o); o += 2; b.writeUInt16LE(profile, o); o += 2; b.writeUInt32LE(params >>> 0, o); o += 4;
  b[o++] = AREA.room; b[o++] = AREA.layer;
  b.writeUInt32LE(seq >>> 0, o); o += 4; b[o++] = phase; b.writeUInt32LE(tick >>> 0, o); o += 4;
  for (let i = 0; i < 3; i++) { b.writeFloatLE(0, o); o += 4; }
  o += 2;
  for (const v of [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0]) { b.writeFloatLE(v, o); o += 4; }
  for (const v of pos) { b.writeFloatLE(v, o); o += 4; }
  const tail = [];
  if (velocity) { const t = Buffer.alloc(12); velocity.forEach((v, i) => t.writeFloatLE(v, 4 * i)); tail.push(t); }
  if (holder !== null) tail.push(u16(holder));
  return Buffer.concat([b, ...tail]);
}
// One valid body per client-sent message type, plus server-only and unknown types (wrong direction).
const CORPUS = [
  [T.PING, () => u32(7)], [T.SCENE, () => scene()], [T.SCENE, () => scene('D100', 2, 0, 4)], [T.POSE, () => pose()],
  [T.SKEL, r => r.bytes(r.range(7, 510))], [T.FLAG, r => flag(r.int(16), r.int(65536), r.range(1, 255))],
  [T.WORLD_REQUEST, () => Buffer.alloc(0)], [T.WORLD_REQUEST, r => u32(r.range(1, 0xffffffff))],
  [T.RESYNC, () => Buffer.alloc(0)], [T.CHEST, () => chest(64, 2)], [T.CHEST, () => chest(4160 + 813, 94)],
  [T.ENEMY, r => enemy(r.int(100))], [T.MOTION, r => motion(r.int(100))], [T.MOTION, r => motionHere(r.int(100))],
  [T.ANIM, () => anim()], [T.ANIM, r => anim({ stage: AREA.stage, seq: r.int(99), rate: r.pick([0, 1, 0.3]) })], [T.PICKUP, r => pickup({ seq: r.range(1, 50) })],
  [T.PICKUP, r => pickup({ placed: 0xffff, params: 0x001bfc00 | 2, token: BigInt(r.range(1, 1e9)) })],
  [T.PROP, r => prop(PH.CARRY, r.int(50), { profile: 0x1f0 })], [T.PROPS_ALL, r => prop(PH.CARRY, r.int(50))],
  [T.PROPS_ALL, r => prop(PH.PLACE, r.int(50))], [T.PROP_EVENT, r => prop(PH.THROW, r.int(50))],
  [T.PROP_EVENT, r => prop(PH.BREAK, r.int(50))], [T.PROP_EVENT, r => prop(PH.DROP, r.int(50))],
  [T.PROP_EVENT, r => prop(PH.REVOKE, r.int(50))], [UDP.READY, r => u32(r.int(4))], [UDP.SCENE, r => u32(r.range(1, 99))],
  [T.HELLO, r => hello('again', 'x', 'y', r.bytes(16))], [T.WELCOME, r => r.bytes(r.int(40))],
  [T.PLAYER_JOIN, r => r.bytes(r.int(20))], [T.ERROR, () => strBuf('nope')], [T.PONG, () => u32(1)],
  [T.WORLD_DONE, () => u32(1)], [UDP.OFFER, r => r.bytes(16)], [0x00, r => r.bytes(r.int(8))], [0xff, r => r.bytes(r.int(64))],
];

// ---- mutators
const HOSTILE_UTF8 = [[0xc0, 0xaf], [0xed, 0xa0, 0x80], [0xff, 0xfe], [0xf4, 0x90, 0x80, 0x80], [0xe2, 0x82], [0x80],
  [0xf0, 0x9f, 0x98], [0x00], [0xef, 0xbb, 0xbf], [0x5f, 0x5f, 0x70, 0x72, 0x6f, 0x74, 0x6f, 0x5f, 0x5f]].map(a => Buffer.from(a));
function hostileString(r) {
  const parts = [];
  for (let i = r.range(0, 6); i > 0; i--) parts.push(r.chance(0.5) ? r.pick(HOSTILE_UTF8) : Buffer.from(r.pick(['x', 'é', '😀', 'constructor', '__proto__', 'public', ''])));
  let b = Buffer.concat(parts);
  if (r.chance(0.2)) b = Buffer.concat([b, Buffer.alloc(r.pick([62, 63, 64, 200, 255]), 0x41)]);
  return b.subarray(0, 255);
}
const SPECIAL_FLOATS = [NaN, Infinity, -Infinity, -0, 3.4e38, -3.4e38, 1e-45, 1e6 + 1, 1e30, 65537, -1];
const SPECIAL_INTS = [0, 1, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0xfffe, 0xffff, 0x7fffffff, 0x80000000, 0xffffffff];
function mutate(r, body) {
  let b = Buffer.from(body);
  for (let n = r.range(1, 4); n > 0; n--) {
    const at = b.length ? r.int(b.length) : 0;
    switch (r.int(12)) {
      case 0: if (b.length) b[at] ^= 1 << r.int(8); break;
      case 1: if (b.length) b[at] = r.pick([0, 1, 7, 8, 63, 64, 0x7f, 0x80, 0xff]); break;
      case 2: if (b.length >= 2) { const o = r.int(b.length - 1); b.writeUInt16LE(r.pick(SPECIAL_INTS) & 0xffff, o); } break;
      case 3: if (b.length >= 4) { const o = r.int(b.length - 3); b.writeUInt32LE(r.pick(SPECIAL_INTS) >>> 0, o); } break;
      case 4: if (b.length >= 4) { const o = r.chance(0.5) ? r.int(b.length - 3) & ~3 : r.int(b.length - 3); b.writeFloatLE(r.pick(SPECIAL_FLOATS), o); } break;
      case 5: b = b.subarray(0, r.int(b.length + 1)); break;                                  // truncate
      case 6: b = Buffer.concat([b, r.bytes(r.pick([1, 2, 4, 12, r.range(1, 300)]))]); break; // extend
      case 7: if (b.length) b[0] = r.pick([0, 1, 6, 7, 8, 63, 64, 200, 255, b.length]); break; // count / string length
      case 8: { // replace a leading string with hostile UTF-8, keeping the rest
        const n0 = b.length ? b[0] : 0, s = hostileString(r);
        b = Buffer.concat([Buffer.from([s.length]), s, b.subarray(Math.min(b.length, 1 + n0))]); break;
      }
      case 9: b = Buffer.concat([b.subarray(0, at), b.subarray(Math.min(b.length, at + r.range(1, 8)))]); break; // delete
      case 10: b = Buffer.concat([b.subarray(0, at), r.bytes(r.range(1, 8)), b.subarray(at)]); break;           // insert
      case 11: b = r.chance(0.5) ? Buffer.alloc(0) : r.bytes(r.int(128)); break;
    }
  }
  return b;
}
// Raw frame bytes with a possibly hostile header: length 0, huge, short (glues into the next frame).
function rawFrame(r, type, body) {
  const f = frame(type, body);
  if (r.chance(0.9)) return f;
  const len = r.pick([0, 1, f.length - 4 + r.range(1, 9), Math.max(1, f.length - 4 - r.range(1, 4)), 65536, 65537, 0x7fffffff, 0xffffffff]);
  f.writeUInt32LE(len >>> 0, 0);
  return f;
}

// sst_net.c T_WELCOME: at most SST_MAX_PLAYERS (16) listed, distinct non-zero ids, exact length;
// anything else is "Invalid co-op welcome", a final rejection for the joining game.
function welcomeOk(b) {
  let o = 0;
  const str = () => { if (o >= b.length) return false; o += 1 + b[o]; return o <= b.length; };
  if (b.length < 3) return false;
  const assigned = b.readUInt16LE(0), listed = b[2], seen = new Set();
  o = 3;
  if (!assigned || listed > 16) return false;
  for (let i = 0; i < listed; i++) {
    if (o + 2 > b.length) return false;
    const id = b.readUInt16LE(o); o += 2;
    if (!id || id === assigned || seen.has(id)) return false;
    seen.add(id);
    if (!str() || !str() || !str() || o + 1 > b.length) return false;
    o += 1;
  }
  return o === b.length;
}

// ---- loopback peers
let PORT = 0;
const wait = ms => new Promise(res => setTimeout(res, ms));
let openSockets = 0;
// A client: frames parsed as they arrive; nothing is retained beyond the last few (bounded memory).
function connectRaw() {
  return new Promise(resolve => {
    const c = { frames: 0, buf: Buffer.alloc(0), closed: false, welcome: null, offer: null, waiters: [], onFrame: null };
    c.done = new Promise(res => { c.onClose = res; });
    openSockets++;
    c.sock = net.connect(PORT, '127.0.0.1', () => { c.sock.setNoDelay(true); resolve(c); });
    c.sock.on('data', chunk => {
      c.buf = c.buf.length ? Buffer.concat([c.buf, chunk]) : chunk;
      while (c.buf.length >= 5 && c.buf.length >= 4 + c.buf.readUInt32LE(0)) {
        const len = c.buf.readUInt32LE(0), f = { type: c.buf[4], body: Buffer.from(c.buf.subarray(5, 4 + len)) };
        c.buf = c.buf.subarray(4 + len);
        c.frames++;
        if (f.type === T.WELCOME && !c.welcome) { c.welcome = f; if (!welcomeOk(f.body)) fail(`a WELCOME the C client rejects: ${f.body.toString('hex').slice(0, 64)}`); }
        if (f.type === UDP.OFFER && f.body.length === 16) c.offer = f.body;
        if (c.onFrame) c.onFrame(f);
        if (c.waiters.length) c.waiters = c.waiters.filter(w => !w(f));
      }
    });
    c.sock.on('close', () => { if (!c.closed) openSockets--; c.closed = true; c.onClose(); resolve(c); });
    c.sock.on('error', () => {}); // client-side resets are harness noise, not relay failures
  });
}
function until(c, match, ms) {
  return new Promise(res => {
    if (c.closed) return res(null);
    const t = setTimeout(() => { c.waiters = c.waiters.filter(w => w !== fn); res(null); }, ms);
    const fn = f => { if (!match(f)) return false; clearTimeout(t); res(f); return true; };
    c.waiters.push(fn);
    c.done.then(() => { clearTimeout(t); res(null); });
  });
}
const write = (c, bytes) => { if (!c.closed && !c.sock.destroyed) c.sock.write(bytes); };
// Writes `bytes` in random pieces, so frames straddle reads.
async function chunked(r, c, bytes) {
  if (r.chance(0.7)) return write(c, bytes);
  for (let at = 0; at < bytes.length;) {
    const n = Math.min(bytes.length - at, r.pick([1, 2, 3, 5, 64, 1000]));
    write(c, bytes.subarray(at, at + n)); at += n;
    if (r.chance(0.1)) await new Promise(res => setImmediate(res));
  }
}
let pingTag = 1;
async function ping(c, ms = 400) {
  const tag = u32(pingTag++), got = until(c, f => f.type === T.PONG && f.body.equals(tag), ms);
  write(c, frame(T.PING, tag));
  return got;
}
const udpSockets = [];
const udpWrite = (u, bytes) => new Promise(res => { try { u.send(bytes, PORT, '127.0.0.1', () => res()); } catch { res(); } });
const stats = { cases: 0, frames: 0, datagrams: 0, forged: 0, connections: 0, drops: 0, udpAnswers: 0 };

// ---- UDP movement setup, driven like sst_net.c: offer, an answered probe, UDP_READY, UDP_SCENE.
function udpClient(address) {
  return new Promise((res, rej) => {
    const u = dgram.createSocket('udp4');
    u.waiters = []; u.heard = 0;
    u.on('message', m => {
      u.heard++; stats.udpAnswers++;
      if (u.waiters.length) u.waiters = u.waiters.filter(w => !w(m));
    });
    u.once('error', rej);
    u.bind(0, address, () => { u.removeListener('error', rej); u.on('error', () => {}); res(u); });
  });
}
function udpUntil(u, match, ms) {
  return new Promise(res => {
    const t = setTimeout(() => { u.waiters = u.waiters.filter(w => w !== fn); res(null); }, ms);
    const fn = m => { if (!match(m)) return false; clearTimeout(t); res(m); return true; };
    u.waiters.push(fn);
  });
}
async function udpProbe(c, ms = 300) {
  const nonce = c.nonce = ((c.nonce || 0) + 1) >>> 0 || 1;
  const answer = udpUntil(c.udp, m => m.length === UDP.HEADER + 4 && m[24] === 0 && m.readUInt32LE(UDP.HEADER) === nonce, ms);
  stats.datagrams++;
  await udpWrite(c.udp, udpPack(c.offer, c.useq = (c.useq || 0) + 1, 0, u32(nonce)));
  return (await answer) ? nonce : 0;
}
async function udpUp(c, address = '127.0.0.1') {
  if (!c.offer || c.closed) return false;
  c.udp = await udpClient(address);
  const nonce = await udpProbe(c);
  write(c, frame(UDP.READY, u32(nonce)));
  const cookie = c.cookie = ((c.cookie || 0) + 1) >>> 0;
  const reply = until(c, f => f.type === UDP.SCENE && f.body.length === 10 && f.body.readUInt16LE(0) === c.id && f.body.readUInt32LE(2) === cookie, 400);
  write(c, frame(UDP.SCENE, u32(cookie)));
  const got = await reply;
  c.epoch = got ? got.body.readUInt32LE(6) : 0;
  return !!nonce && !!got;
}
// A movement datagram (valid unless mutated): u32 sender epoch + POSE/MOTION body.
function udpMove(r, c, type, body, mutateP = 0.3) {
  const token = r.chance(0.9) ? c.offer : r.chance(0.5) ? r.bytes(16) : Buffer.alloc(16);
  const seq = r.chance(0.92) ? (c.useq = (c.useq || 0) + 1) : r.pick([0, (c.useq || 0) - 1, (c.useq || 0) + 0x80000000]);
  let d = udpPack(token, seq, type, Buffer.concat([u32(r.chance(0.9) ? c.epoch : r.int(0xffffffff)), body])) || r.bytes(r.range(0, 400));
  if (r.chance(mutateP)) d = mutate(r, d); // CRC, magic, token or size damage
  return d;
}
async function sendDatagram(r, c, d) {
  if (r.chance(0.25) && relayUdp) { // forged source endpoint, delivered in process
    stats.forged++;
    relayUdp.emit('message', d, { address: r.pick(['127.0.0.1', '::ffff:127.0.0.1', '127.0.0.2', '', '::1']),
      port: r.pick([0, 1, 65535, c.udp ? c.udp.address().port : 9, r.range(1, 65535)]), family: 'IPv4', size: d.length });
  } else { stats.datagrams++; await udpWrite(c.udp || r.pick(udpSockets), d); }
}

// ---- good clients: two teammates in one area exchanging POSE over TCP for the whole run; goodA is
// also UDP-live, so fuzzed teammates' movement is forwarded to it by datagram. A stall longer than
// GOOD_GAP_MS, a disconnect or a missing PONG fails the run.
const GOOD_GAP_MS = 2500;
async function goodClient(name, sessionByte) {
  const c = await connectRaw();
  write(c, frame(T.HELLO, hello(name, 'good', 'g', Buffer.alloc(16, sessionByte))));
  const w = await until(c, f => f.type === T.WELCOME, 2000);
  assert.ok(w, `${name}: no WELCOME`);
  c.id = w.body.readUInt16LE(0); c.name = name; c.heard = Date.now(); c.maxGap = 0; c.tick = 1; c.poses = 0;
  c.onFrame = f => {
    if (f.type === T.POSE && f.body.length === 38 && f.body.readUInt16LE(0) === c.peerId) {
      const now = Date.now(); c.maxGap = Math.max(c.maxGap, now - c.heard); c.heard = now; c.poses++;
    }
  };
  write(c, frame(T.SCENE, scene()));
  await ping(c, 2000);
  return c;
}
async function goodLoop(a, b, stop) {
  let n = 0;
  while (!stop.done) {
    for (const c of [a, b]) write(c, frame(T.POSE, pose({ tick: c.tick++ })));
    if (a.udp && !(n++ % 5)) { if (await udpProbe(a, 200)) a.probes = (a.probes || 0) + 1; } // keeps goodA UDP-live
    await wait(50);
  }
  if (a.udp) a.udp.close();
}

// ---- case kinds
const ROOMS = ['good', 'f1', 'f2', 'public', ''];
const TEAMS = ['g', 't1', '', 'g2'];
const sessionPool = r => { const s = Buffer.alloc(16, 0xa0); s[0] = r.int(24); return s; }; // never the good sessions
function pickRoom(r) { return r.chance(0.75) ? Buffer.from(r.pick(ROOMS)) : (r.chance(0.5) ? hostileString(r) : Buffer.from(`u${r.int(1e9)}`)); }
function pickTeam(r) { return r.chance(0.8) ? Buffer.from(r.pick(TEAMS)) : hostileString(r); }
const rawStr = b => Buffer.concat([Buffer.from([b.length]), b]);
function corpusFrame(r, mutateP = 0.7) {
  const [type, make] = r.pick(CORPUS);
  let body = make(r), t = type;
  if (r.chance(mutateP)) body = mutate(r, body);
  if (r.chance(0.05)) t = r.int(256);           // a body under the wrong type
  return rawFrame(r, t, body);
}
// A group of 1..3 clients in one room and team (a shared pool name or a fresh one), mostly in one
// area with fresh poses so ownership, arbitration, receipts and UDP forwarding are all reachable;
// then interleaved mutated frames, replays of a teammate's frame and movement datagrams.
async function caseGroup(r) {
  const size = r.pick([1, 1, 2, 2, 3]);
  const shared = r.chance(0.35);
  const room = shared ? pickRoom(r) : Buffer.from(`grp${r.int(1e9)}`), team = shared ? pickTeam(r) : Buffer.from(r.pick(['a', 'b', '']));
  const group = [];
  for (let i = 0; i < size; i++) {
    const c = await connectRaw(); stats.connections++;
    if (c.closed) continue;
    if (r.chance(0.08)) await chunked(r, c, corpusFrame(r));          // wrong type before HELLO
    let h = Buffer.concat([u16(PROTO), rawStr(r.chance(0.15) ? hostileString(r) : Buffer.from(`fz${i}`)), rawStr(room), rawStr(team),
      r.chance(0.6) ? sessionPool(r) : r.bytes(16)]);
    if (r.chance(0.1)) h = mutate(r, h);
    await chunked(r, c, rawFrame(r, T.HELLO, h));
    const w = await until(c, f => f.type === T.WELCOME, 400);
    c.id = w ? w.body.readUInt16LE(0) : 0; c.tick = 100;
    if (r.chance(0.8)) { write(c, frame(T.SCENE, scene())); write(c, frame(T.POSE, pose({ tick: c.tick }))); }
    group.push(c);
  }
  for (const c of group) if (r.chance(0.5)) await udpUp(c, r.chance(0.9) ? '127.0.0.1' : '127.0.0.2');
  let last = null;
  const claim = r.range(1, 300);
  for (let step = r.range(2, 30); step > 0; step--) {
    const c = r.pick(group);
    if (!c || c.closed) continue;
    const op = r.int(10);
    if (op < 4) { // a chunk of corpus frames
      const parts = [];
      for (let i = r.range(1, 6); i > 0; i--) parts.push(last = corpusFrame(r, 0.5));
      stats.frames += parts.length;
      await chunked(r, c, Buffer.concat(parts));
    } else if (op === 4 && last) { write(c, last); stats.frames++; } // a teammate's exact frame: contention/duplicates
    else if (op === 5) { c.tick += r.range(1, 3); write(c, frame(T.POSE, pose({ tick: c.tick, flags: r.chance(0.9) ? 0x20 : r.int(256) }))); }
    else if (op <= 7 && c.udp) {
      for (let i = r.range(1, 6); i > 0; i--) {
        const type = r.pick([T.POSE, T.POSE, T.MOTION, 0, r.int(256)]);
        const body = type === T.POSE ? pose({ tick: ++c.tick }) : type === T.MOTION ? motionHere(r.int(99)) : u32(r.range(0, 9));
        await sendDatagram(r, c, udpMove(r, c, type, r.chance(0.3) ? mutate(r, body) : body));
      }
    } else if (op === 8) await ping(c, 200);
    else if (r.chance(0.5)) { // the same placed pickup from every member: receipts, duplicates and refusals
      c.pseq = (c.pseq || 0) + r.range(0, 2);
      write(c, frame(T.PICKUP, pickup({ placed: claim, item: 2, seq: c.pseq || 1 })));
    } else await new Promise(res => setImmediate(res));
  }
  if (r.chance(0.5)) await Promise.all(group.map(c => ping(c, 300)));
  await Promise.all(group.map(c => end(r, c)));
}
async function end(r, c) {
  switch (r.int(4)) {
    case 0: c.sock.end(); break;
    case 1: c.sock.destroy(); break;
    case 2: write(c, Buffer.from([0x40, 0, 0])); c.sock.destroy(); break; // mid-header
    default: write(c, frame(T.POSE, pose()).subarray(0, r.range(5, 30))); c.sock.end(); break; // mid-frame
  }
  await Promise.race([c.done, wait(500)]);
  if (!c.closed) c.sock.destroy();
  if (c.udp) { try { c.udp.close(); } catch { /* closed */ } c.udp = null; }
}
async function caseRaw(r) { // bytes on the wire without any framing discipline
  const c = await connectRaw(); stats.connections++;
  const opt = r.int(4);
  if (opt === 0) write(c, r.bytes(r.range(1, 2000)));
  else if (opt === 1) { const b = Buffer.alloc(5); b.writeUInt32LE(r.pick([0, 65537, 0xffffffff, 0x80000000]) >>> 0); write(c, b); }
  else if (opt === 2) { const len = r.pick([65536, 65535]); const f = Buffer.alloc(4 + len); f.writeUInt32LE(len); f[4] = r.pick([T.HELLO, T.SKEL, 0xee]); write(c, f); }
  else for (let i = r.range(1, 20); i > 0; i--) write(c, corpusFrame(r, 0.9));
  await end(r, c);
}
async function caseFlap(r) { // rapid connect/disconnect and session takeover across rooms and teams
  const session = sessionPool(r), conns = [];
  for (let i = r.range(2, 8); i > 0; i--) {
    const c = await connectRaw(); stats.connections++; conns.push(c);
    write(c, frame(T.HELLO, Buffer.concat([u16(PROTO), strBuf('flap'), rawStr(pickRoom(r)), rawStr(pickTeam(r)),
      r.chance(0.7) ? session : sessionPool(r)])));
    if (r.chance(0.5)) write(c, corpusFrame(r, 0.3));
    if (r.chance(0.3)) c.sock.destroy();
    if (r.chance(0.3)) await wait(r.int(5));
  }
  await Promise.all(conns.map(c => end(r, c)));
}
// A teammate that stops reading while the other floods it: TX_MAX release, then 'drain' resumes a
// paced WORLD_REQUEST replay (or the connection is released and LEAVE follows).
async function caseSlowReader(r) {
  const room = Buffer.from(`slow${r.int(1e9)}`), conns = [];
  for (const name of ['slow', 'fast']) {
    const c = await connectRaw(); stats.connections++; conns.push(c);
    write(c, frame(T.HELLO, Buffer.concat([u16(PROTO), strBuf(name), rawStr(room), strBuf('t'), r.bytes(16)])));
    await until(c, f => f.type === T.WELCOME, 400);
    write(c, frame(T.SCENE, scene())); write(c, frame(T.POSE, pose()));
  }
  const [slow, fast] = conns;
  const flags = [];
  for (let i = r.range(100, 3000); i > 0; i--) flags.push(frame(T.FLAG, flag(3 + r.int(13), r.int(65536), r.range(1, 255))));
  write(fast, Buffer.concat(flags));
  await ping(fast, 1000);
  slow.sock.pause();
  write(slow, Buffer.concat(Array.from({ length: r.range(1, 50) }, (_, i) => frame(T.WORLD_REQUEST, r.chance(0.5) ? Buffer.alloc(0) : u32(i + 1)))));
  const flood = [];
  for (let i = r.range(500, 4000); i > 0; i--) flood.push(frame(r.chance(0.8) ? T.POSE : T.SKEL, r.chance(0.8) ? pose({ tick: 200 + i }) : r.bytes(500)));
  write(fast, Buffer.concat(flood));
  await ping(fast, 1000);
  if (r.chance(0.6)) { await wait(r.int(30)); slow.sock.resume(); await ping(slow, 500); }
  await Promise.all(conns.map(c => end(r, c)));
}
async function caseUdpNoise(r) { // datagrams with no valid token at all
  for (let i = r.range(1, 20); i > 0; i--) {
    const d = r.chance(0.5) ? udpPack(r.bytes(16), r.int(0xffffffff), r.int(256), r.bytes(r.int(150))) || r.bytes(30) : r.bytes(r.int(400));
    await sendDatagram(r, {}, d);
  }
}
const KINDS = [[caseGroup, 7], [caseRaw, 2], [caseFlap, 2], [caseSlowReader, 1], [caseUdpNoise, 1]];
function runCase(n) {
  const r = rng(caseSeed(SEED, n));
  let w = r.int(KINDS.reduce((s, k) => s + k[1], 0));
  for (const [kind, weight] of KINDS) { if (w < weight) return kind(r); w -= weight; }
}

// ---- event-loop lag: a 10 ms ticker; the largest late wakeup is the longest block
const lag = { max: 0, at: '' };
let lagTimer = null, lagLabel = 'startup';
function startLag() {
  let last = performance.now();
  lagTimer = setInterval(() => {
    const now = performance.now(), late = now - last - 10;
    if (late > lag.max) { lag.max = late; lag.at = lagLabel; }
    last = now;
  }, 10);
}
async function measured(label, fn) { // a directed case's own block, measured around it
  const prev = lagLabel; lagLabel = label;
  try { return await fn(); } finally { lagLabel = prev; }
}

// ---- relay internals bounds
async function settle(relay, live, ms = 5000) {
  const until = Date.now() + ms;
  while (Date.now() < until) {
    const s = relay.stats();
    if (s.players === live && s.sessions === live && openSockets <= live) return s;
    await wait(20);
  }
  return relay.stats();
}
function heap() { gc(); gc(); return process.memoryUsage().heapUsed; }
function checkBounds(relay, s, live, label) {
  if (s.players !== live || s.sessions !== live) fail(`${label}: ${s.players} players / ${s.sessions} sessions after the storm, expected ${live}`);
  if (s.udpTokens > live) fail(`${label}: ${s.udpTokens} UDP tokens retained for ${live} live players`);
  if (s.history > 32) fail(`${label}: history ${s.history} > 32`);
  if (s.rooms > 1 + IDLE_ROOM_TEAMS) fail(`${label}: ${s.rooms} rooms retained (live 1, idle bound ${IDLE_ROOM_TEAMS})`);
  if (s.teams > 1 + IDLE_ROOM_TEAMS) fail(`${label}: ${s.teams} team states retained`);
}

// ---- directed regressions (each a bug the fuzzer found; deterministic, independent of the seed)
async function joined(name, room, team, session) {
  const c = await connectRaw();
  write(c, frame(T.HELLO, hello(name, room, team, session)));
  const w = await until(c, f => f.type === T.WELCOME, 2000);
  assert.ok(w, `${name}: no WELCOME`);
  c.id = w.body.readUInt16LE(0);
  return c;
}
const regressions = [
  { name: 'session takeover into another room closes the old connection', async run(relay) {
    // relay.js onHello: the same session in a different room/team left the old player but kept its
    // socket open: a ghost that kept relaying frames into its old room under a released id.
    const session = Buffer.alloc(16, 0x5a);
    const watcher = await joined('W', 'ghost-a', 't', Buffer.alloc(16, 0x5b));
    const old = await joined('G', 'ghost-a', 't', session);
    write(watcher, frame(T.SCENE, scene())); write(old, frame(T.SCENE, scene()));
    await ping(watcher); await ping(old);
    const fresh = await joined('G', 'ghost-b', 't', session);
    await Promise.race([old.done, wait(1000)]);
    assert.ok(old.closed, 'the replaced connection is still open');
    let leaked = 0;
    watcher.onFrame = f => { if (f.type === T.POSE) leaked++; };
    write(old, frame(T.POSE, pose()));
    await ping(watcher);
    assert.strictEqual(leaked, 0, 'a replaced connection still relays into its old room');
    for (const c of [watcher, fresh]) c.sock.destroy();
  } },
  { name: 'server error after listen (accept EMFILE) is not uncaught', async run(relay) {
    // relay.js listen(): the one-shot 'error' listener is removed once listening; a later accept
    // failure (fd exhaustion from a connection flood) emitted 'error' with no listener and threw.
    relay.server.emit('error', Object.assign(new Error('accept EMFILE'), { code: 'EMFILE', syscall: 'accept' }));
    const c = await joined('E', 'emfile', 't', Buffer.alloc(16, 0x5c));
    assert.ok(await ping(c), 'relay stopped answering after a server error');
    c.sock.destroy();
  } },
  { name: 'unique room and team names do not accumulate after their players leave', async run(relay) {
    // relay.js room(): rooms (and per-team flag/chest/pickup state) were never deleted.
    for (let i = 0; i < 3 * IDLE_ROOM_TEAMS; i++) {
      const c = await joined('R', `storm-${i}`, `team-${i}`, Buffer.alloc(16, 0x5d));
      write(c, frame(T.SCENE, scene())); write(c, frame(T.FLAG, flag(3, i, 1))); write(c, frame(T.CHEST, chest(64, 2)));
      await ping(c);
      c.sock.destroy(); await c.done;
    }
    const s = await settle(relay, 2);
    assert.ok(s.rooms <= 1 + IDLE_ROOM_TEAMS && s.teams <= 1 + IDLE_ROOM_TEAMS, `rooms ${s.rooms}, team states ${s.teams}`);
  } },
  { name: 'a recent idle team keeps its progress for a rejoin', async run(relay) {
    // The bound must not lose state a returning team needs: the C host keeps its caches all session.
    const a = await joined('K', 'keep', 'kt', Buffer.alloc(16, 0x5e));
    write(a, frame(T.FLAG, flag(3, 77, 4))); await ping(a);
    a.sock.destroy(); await a.done;
    const b = await joined('K', 'keep', 'kt', Buffer.alloc(16, 0x5e));
    let got = false;
    b.onFrame = f => { if (f.type === T.FLAG && f.body.subarray(2).equals(flag(3, 77, 4))) got = true; };
    const done = until(b, f => f.type === T.WORLD_DONE, 1000);
    write(b, frame(T.WORLD_REQUEST, u32(9))); await done;
    assert.ok(got, 'the idle team lost its flag cache');
    b.sock.destroy();
  } },
  { name: 'a WORLD_REQUEST flood costs the same on a large flag cache as on a small one', async run(relay) {
    // relay.js requestWorld(): every tagged request re-sorted the whole team flag cache, so one
    // 64 KiB chunk of requests (about 7000) blocked the relay for seconds once the cache was large.
    // What remains is the replay itself, bounded by the socket buffers (the C host replays the same).
    const flood = async (team, flags) => {
      const c = await joined('F', 'flood', team, Buffer.alloc(16, flags > 1000 ? 0x5f : 0x60));
      const fill = [];
      for (let i = 0; i < flags; i++) fill.push(frame(T.FLAG, flag(3 + (i >> 15), (i * 2) & 0xffff, 1)));
      write(c, Buffer.concat(fill));
      await ping(c, 5000);
      c.sock.pause(); // a reader that never reads: the replay must pace on the send queue
      const requests = [];
      for (let i = 0; i < 7000; i++) requests.push(frame(T.WORLD_REQUEST, u32(i + 1)));
      const before = lag.max; lag.max = 0;
      await measured(`WORLD_REQUEST flood (${flags} flags)`, async () => { write(c, Buffer.concat(requests)); await wait(600); });
      const block = lag.max; lag.max = Math.max(before, block);
      c.sock.destroy(); await c.done;
      return block;
    };
    const small = await flood('small', 1000), large = await flood('large', 60000);
    assert.ok(large < 3 * small + 150, `WORLD_REQUEST flood blocked ${large.toFixed(0)} ms on 60000 flags vs ${small.toFixed(0)} ms on 1000`);
  } },
  { name: 'a crowded room (17 players across teams) still admits a joiner', async run(relay) {
    // relay.js onHello: WELCOME listed every player in the room, all teams; the client rejects a list
    // over 16 (and the u8 count wraps at 256), so 17 connections in a public room locked out every
    // later joiner with a final "Invalid co-op welcome". The C host sends an empty list plus JOINs.
    const crowd = [];
    for (let i = 0; i < 17; i++) crowd.push(await joined(`c${i}`, 'crowd', `team${i}`, Buffer.alloc(16, 0x70 + i)));
    const c = await connectRaw();
    let joins = 0;
    c.onFrame = f => { if (f.type === T.PLAYER_JOIN) joins++; };
    write(c, frame(T.HELLO, hello('late', 'crowd', 'team0', Buffer.alloc(16, 0x6f))));
    const w = await until(c, f => f.type === T.WELCOME, 2000);
    assert.ok(w && welcomeOk(w.body), 'the joiner got a WELCOME its client rejects');
    await ping(c);
    assert.strictEqual(joins, 17, 'the joiner learns every player already in the room');
    for (const o of [...crowd, c]) o.sock.destroy();
  } },
  { name: 'a teammate that stops reading is released and the others keep playing', async run(relay) {
    // Not a bug: the TX_MAX release and the drain-resumed replay, which random cases rarely reach
    // because loopback socket buffers hold several MiB. A released socket closes once its queue
    // reaches the kernel (or after the 30 s idle timeout), so the reader resumes to get the LEAVE.
    // Under load the kernel can take the whole queue before the resume, closing it at once: the
    // LEAVE watch starts before the flood so that early LEAVE is not missed (a CI flake).
    const slow = await joined('S', 'slow', 't', Buffer.alloc(16, 0x61)), fast = await joined('Q', 'slow', 't', Buffer.alloc(16, 0x62));
    try {
      for (const c of [slow, fast]) { write(c, frame(T.SCENE, scene())); write(c, frame(T.POSE, pose())); }
      const flags = [];
      for (let i = 0; i < 5000; i++) flags.push(frame(T.FLAG, flag(5, i, 1)));
      write(fast, Buffer.concat(flags)); await ping(fast, 2000);
      write(slow, frame(T.WORLD_REQUEST, u32(1)));
      assert.ok(await until(slow, f => f.type === T.WORLD_DONE, 5000), 'the replay never completed'); // paced through drains
      slow.sock.pause();
      const left = until(fast, f => f.type === T.PLAYER_LEAVE && f.body.readUInt16LE(0) === slow.id, 60000);
      const relaySide = () => relay.rooms.get('slow')?.players.get(slow.id)?.sock;
      const one = frame(T.POSE, pose({ tick: 300 })), flood = Buffer.concat(Array.from({ length: 20000 }, () => one));
      for (let i = 0; i < 200 && relaySide() && !relaySide().writableEnded; i++) { write(fast, flood); await ping(fast, 5000); }
      assert.ok(!relaySide() || relaySide().writableEnded, 'the stalled reader was never released');
      assert.ok(await ping(fast, 5000), 'the flooding teammate stopped being served');
      slow.sock.resume();
      assert.ok(await left, 'no LEAVE once the released reader drained');
    } finally { for (const c of [slow, fast]) c.sock.destroy(); }
  } },
];

// ---- main
let finished = false;
function finish() {
  if (finished) return;
  finished = true;
  if (lagTimer) clearInterval(lagTimer);
  if (failures.length) { console.error(`relay_fuzz_test: ${failures.length} failure(s); seed ${SEED}`); process.exit(1); }
}

async function main() {
  const t0 = Date.now();
  let relay;
  for (let attempt = 0; ; attempt++) { // the UDP twin of a free TCP port can be taken; retry
    relayUdp = null;
    dgram.createSocket = (...args) => { const s = createSocket(...args); relayUdp = s; return s; };
    // Every fuzz client comes from loopback, 16 cases at a time plus crowded-room cases: lift the
    // per-address cap (relay_limits_test.js covers it). The total cap and join deadline stay default.
    relay = createRelay({ log: relayLog, maxPerIp: 0 });
    const { port, udp } = await relay.listen(0, '127.0.0.1');
    dgram.createSocket = createSocket;
    if (udp || attempt >= 16) { PORT = port; break; }
    await new Promise(res => relay.server.close(res));
  }
  for (const address of ['127.0.0.1', '127.0.0.1', '127.0.0.1', '127.0.0.1', '127.0.0.2'])
    try { udpSockets.push(await udpClient(address)); } catch { if (!udpSockets.length) throw new Error('no UDP socket'); }
  startLag();

  const a = await goodClient('goodA', 0xe1), b = await goodClient('goodB', 0xe2);
  a.peerId = b.id; b.peerId = a.id;
  if (!(await udpUp(a))) fail('goodA could not set up UDP movement');
  const stop = { done: false };
  const loop = goodLoop(a, b, stop);
  await wait(200);

  if (ONLY < 0) {
    for (const reg of regressions) {
      const t = Date.now();
      try { await measured(reg.name, () => reg.run(relay)); console.log(`ok  ${reg.name} (${Date.now() - t} ms)`); }
      catch (e) { fail(`${reg.name}: ${e.message}`); }
    }
    await settle(relay, 2);
    // Directed cases assert their own blocks; the bound below is for the random cases.
    console.log(`directed cases: max lag ${lag.max.toFixed(0)} ms (${lag.at})`);
    lag.max = 0; lag.at = '';
  }
  const baseline = heap();
  const deadline = Date.now() + SECONDS * 1000;
  const CONCURRENCY = 16;
  let next = ONLY >= 0 ? ONLY : 0, round = 0, peakHeap = baseline;
  const last = ONLY >= 0 ? ONLY + 1 : CASES;
  while (next < last && Date.now() < deadline && !finished) {
    // A round of cases at bounded concurrency, then a settle and the bounds check.
    const roundEnd = Math.min(last, next + (LONG ? 2000 : 120));
    const workers = [];
    for (let w = 0; w < CONCURRENCY; w++) workers.push((async () => {
      while (next < roundEnd && Date.now() < deadline && !finished) {
        const n = next++; currentCase = n; lagLabel = `case ${n}`;
        await runCase(n); stats.cases++;
      }
    })());
    await Promise.all(workers);
    lagLabel = 'settle';
    const s = await settle(relay, 2);
    checkBounds(relay, s, 2, `round ${round}`);
    const h = heap(); peakHeap = Math.max(peakHeap, h);
    if (h - baseline > HEAP_SLACK) fail(`round ${round}: heapUsed grew ${((h - baseline) / 1048576).toFixed(1)} MiB after the storm`);
    if (LONG) console.log(`round ${round}: ${stats.cases} cases, ${((Date.now() - t0) / 1000).toFixed(0)} s, heap ${(h / 1048576).toFixed(1)} MiB, ` +
      `rooms ${s.rooms}, max lag ${lag.max.toFixed(0)} ms (${lag.at})`);
    round++;
  }
  currentCase = -1;
  stop.done = true; await loop;
  // The good pair kept hearing each other through the whole storm.
  for (const c of [a, b]) {
    const gap = Math.max(c.maxGap, Date.now() - c.heard);
    if (!(c.poses > 0) || gap > GOOD_GAP_MS) fail(`${c.name} starved: ${c.poses || 0} poses, longest gap ${gap} ms`);
    if (c.closed) fail(`${c.name} was disconnected`);
  }
  if (!(await ping(a, 2000)) || !(await ping(b, 2000))) fail('a good client got no PONG at the end');
  if (lag.max > LAG_MAX_MS) fail(`event loop blocked ${lag.max.toFixed(0)} ms (${lag.at})`);
  const end = relay.stats();
  console.log(`relay_fuzz_test: seed ${SEED}, ${stats.cases} cases, ${stats.connections} connections, ${stats.frames} frames, ` +
    `${stats.datagrams} datagrams + ${stats.forged} forged, ${((Date.now() - t0) / 1000).toFixed(1)} s; max lag ${lag.max.toFixed(0)} ms (${lag.at}); ` +
    `heap ${(baseline / 1048576).toFixed(1)} -> peak ${(peakHeap / 1048576).toFixed(1)} MiB; rooms ${end.rooms}, team states ${end.teams}; ` +
    `good poses ${a.poses}/${b.poses}`);
  for (const c of [a, b]) c.sock.destroy();
  for (const u of udpSockets) u.close();
  await new Promise(res => relay.server.close(res));
  finish();
  if (!failures.length) console.log('relay_fuzz_test: OK');
}
main().catch(e => { fail(e.stack || String(e)); finish(); });
