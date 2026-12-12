// SPDX-License-Identifier: MIT
// The relay's idle drop counts only what it receives (like sst_host.c's 30 s last_rx). A player whose
// path blacked out, or whose PC vanished, while a teammate kept playing must leave the room after
// the idle window, even though the relay keeps writing that teammate's poses to it and the kernel
// keeps accepting them. Node's socket.setTimeout restarts on those writes, which left a ghost for
// minutes (tests/blackout_test.py runs the full-length version with real clients). Loopback only.
'use strict';
const assert = require('assert');
const net = require('net');
const path = require('path');
const { createRelay, PROTO, T, frame, strBuf } = require(path.join(__dirname, '../../server/relay.js'));

const IDLE = 600;
const wait = ms => new Promise(r => setTimeout(r, ms));
function open(port) {
  return new Promise((resolve, reject) => {
    const c = { frames: [], buf: Buffer.alloc(0), closed: false };
    c.sock = net.connect({ port, host: '127.0.0.1' }, () => resolve(c));
    c.sock.on('data', d => {
      c.buf = Buffer.concat([c.buf, d]);
      while (c.buf.length >= 5 && c.buf.length >= 4 + c.buf.readUInt32LE(0)) {
        const len = c.buf.readUInt32LE(0);
        c.frames.push({ type: c.buf[4], body: Buffer.from(c.buf.subarray(5, 4 + len)), at: Date.now() });
        c.buf = c.buf.subarray(4 + len);
      }
    });
    c.sock.on('error', () => {});
    c.sock.on('close', () => { c.closed = Date.now(); });
    c.sock.once('error', reject);
  });
}
async function until(fn, ms, what) {
  const end = Date.now() + ms;
  while (Date.now() < end) { if (fn()) return; await wait(5); }
  throw new Error('timed out waiting for ' + what);
}
function join(c, name, session) {
  const v = Buffer.alloc(2); v.writeUInt16LE(PROTO);
  c.sock.write(frame(T.HELLO, v, strBuf(name), strBuf('idle'), strBuf('team'), Buffer.alloc(16, session)));
  return until(() => c.frames.some(f => f.type === T.WELCOME), 2000, `WELCOME for ${name}`);
}
function pose(tick) {
  const b = Buffer.alloc(36); b.writeUInt32LE(tick, 0); b.writeUInt16LE(24, 30); b[32] = 24; b[34] = 0x20;
  return b;
}
const scene = Buffer.concat([strBuf('F001r'), Buffer.from([1, 1, 5])]);

(async () => {
  const relay = createRelay({ udp: false, idleTimeoutMs: IDLE });
  const { port } = await relay.listen(0, '127.0.0.1');
  const dark = await open(port), keep = await open(port);
  await join(dark, 'Dark', 1);
  await join(keep, 'Keep', 2);
  for (const c of [dark, keep]) { c.sock.write(frame(T.SCENE, scene)); c.sock.write(frame(T.POSE, pose(1))); }
  const darkId = dark.frames.find(f => f.type === T.WELCOME).body.readUInt16LE(0);
  // Dark goes silent (its path is gone) but keeps its socket open; Keep plays on at 30 Hz, so the
  // relay writes a pose to Dark every 33 ms.
  const silentAt = Date.now();
  let tick = 2;
  const play = setInterval(() => keep.sock.write(frame(T.POSE, pose(tick++))), 33);
  try {
    await until(() => keep.frames.some(f => f.type === T.PLAYER_LEAVE && f.body.readUInt16LE(0) === darkId),
      IDLE + 1500, 'Keep to hear Dark leave (ghost kept alive by the relay\'s own writes)');
    const left = keep.frames.find(f => f.type === T.PLAYER_LEAVE).at - silentAt;
    assert.ok(left >= IDLE - 50, `Dark dropped after ${left} ms, before the ${IDLE} ms idle window`);
    assert.ok(dark.frames.filter(f => f.type === T.POSE).length > 5, 'the relay never wrote to the silent player');
    await until(() => dark.closed, 1000, 'the silent connection to close');
    // Keep, which kept sending, stays in.
    await wait(IDLE * 2);
    assert.ok(!keep.closed, 'the playing teammate was dropped too');
    assert.deepStrictEqual([relay.stats().players, relay.stats().sessions], [1, 1]);
    // Dark comes back on the same session: one entry, its old id.
    const back = await open(port);
    await join(back, 'Dark', 1);
    assert.strictEqual(back.frames.find(f => f.type === T.WELCOME).body.readUInt16LE(0), darkId, 'Dark lost its id');
    assert.deepStrictEqual([relay.stats().players, relay.stats().sessions], [2, 2]);
    console.log(`ok  a silent player is dropped ${left} ms after its last frame while the relay keeps writing to it; ` +
      'the sender stays, the rejoin keeps its id');
    back.sock.destroy();
  } finally {
    clearInterval(play);
    dark.sock.destroy(); keep.sock.destroy();
    await new Promise(r => relay.server.close(r));
  }
})().catch(e => { console.error('FAIL', e.message); process.exit(1); });
