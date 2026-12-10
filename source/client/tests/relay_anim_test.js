// SPDX-License-Identifier: MIT
// Node relay forwarding of optional ENEMY_ANIM 0x35 over loopback TCP.
'use strict';
const assert = require('assert');
const net = require('net');
const path = require('path');
const { createRelay, PROTO, frame, strBuf } = require(path.join(__dirname, '../../server/relay.js'));
const ANIM = 0x35, HELLO = 0x01, SCENE = 0x10, POSE = 0x11;

function anim({ stage = 'D100', room = 2, layer = 0, profile = 0x16d, frameAt = 3, length = 60, speed = 30, rate = 0, mode = 0 } = {}) {
  const d = Buffer.alloc(41);
  d.writeUInt16LE(42, 0); d.writeUInt16LE(profile, 2); d.writeUInt32LE(123, 4);
  d.writeUInt32LE(1, 8); d.writeUInt16LE(profile, 12);
  d.writeUInt32LE(0x51, 14); d[18] = 1; d.writeUInt32LE(0x1000, 19); d[23] = 2; d[24] = mode;
  d.writeFloatLE(frameAt, 25); d.writeFloatLE(length, 29); d.writeFloatLE(speed, 33); d.writeFloatLE(rate, 37);
  return Buffer.concat([strBuf(stage), Buffer.from([room, layer]), d]);
}
function pose() { const b = Buffer.alloc(36); b.writeUInt16LE(24, 30); b[34] = 0x20; return b; }

function client(port, name, team) {
  return new Promise(resolve => {
    const sock = net.connect(port, '127.0.0.1', () => {
      const session = Buffer.alloc(16, name.charCodeAt(0));
      const hello = Buffer.alloc(2); hello.writeUInt16LE(PROTO);
      sock.write(frame(HELLO, hello, strBuf(name), strBuf('room'), strBuf(team), session));
      sock.write(frame(SCENE, strBuf('D100'), Buffer.from([2, 0, 1])));
      sock.write(frame(POSE, pose()));
      resolve(c);
    });
    const c = { sock, frames: [], buf: Buffer.alloc(0), closed: false };
    sock.on('data', chunk => {
      c.buf = Buffer.concat([c.buf, chunk]);
      while (c.buf.length >= 4 && c.buf.length >= 4 + c.buf.readUInt32LE(0)) {
        const len = c.buf.readUInt32LE(0);
        c.frames.push({ type: c.buf[4], body: c.buf.subarray(5, 4 + len) });
        c.buf = c.buf.subarray(4 + len);
      }
    });
    sock.on('close', () => { c.closed = true; });
    sock.on('error', () => {});
  });
}
const wait = ms => new Promise(r => setTimeout(r, ms));

(async () => {
  const { server } = createRelay();
  await new Promise(r => server.listen(0, '127.0.0.1', r));
  const port = server.address().port;
  const a = await client(port, 'A', 'team');
  await wait(50);
  const b = await client(port, 'B', 'team');
  const c = await client(port, 'C', 'other');
  await wait(100);
  const anims = x => x.frames.filter(f => f.type === ANIM);
  // Owner (lowest eligible id in the team/area) streams to teammates only.
  a.sock.write(frame(ANIM, anim()));
  await wait(100);
  assert.strictEqual(anims(b).length, 1);
  assert.strictEqual(anims(b)[0].body.length, 2 + anim().length);
  assert.ok(anims(b)[0].body.subarray(2).equals(anim()));
  assert.strictEqual(anims(c).length, 0);
  // Non-owner, wrong area, non-enemy profile, bad numbers and malformed bodies: dropped, never fatal.
  b.sock.write(frame(ANIM, anim()));
  a.sock.write(frame(ANIM, anim({ room: 3 })));
  a.sock.write(frame(ANIM, anim({ profile: 0x1f0 })));
  a.sock.write(frame(ANIM, anim({ frameAt: 70 })));
  a.sock.write(frame(ANIM, anim({ speed: NaN })));
  a.sock.write(frame(ANIM, anim({ mode: 5 })));
  a.sock.write(frame(ANIM, anim({ rate: 0.2 })));
  a.sock.write(frame(ANIM, anim({ rate: 4.5 })));
  a.sock.write(frame(ANIM, anim({ rate: NaN })));
  a.sock.write(frame(ANIM, anim().subarray(0, anim().length - 4))); // pre-rate 37-byte suffix
  a.sock.write(frame(ANIM, Buffer.from([4, 0x44])));
  a.sock.write(frame(ANIM, Buffer.alloc(0)));
  await wait(100);
  assert.strictEqual(anims(b).length, 1);
  assert.strictEqual(anims(a).length, 0);
  assert.ok(!a.closed && !b.closed);
  a.sock.write(frame(ANIM, anim({ frameAt: 4 })));
  a.sock.write(frame(ANIM, anim({ frameAt: 5, rate: 1.07 })));
  await wait(100);
  assert.strictEqual(anims(b).length, 3);
  assert.ok(Math.abs(anims(b)[2].body.readFloatLE(2 + anim().length - 4) - 1.07) < 1e-6);
  // A wall-clock step back on the relay machine must not keep A's old pose "fresh": once A stops
  // posing for 1.5 s, B (fresh pose) owns. The relay times freshness on a monotonic clock.
  const realNow = Date.now;
  Date.now = () => realNow() - 3600 * 1000;
  try {
    await wait(1600);
    b.sock.write(frame(POSE, pose()));
    await wait(50);
    b.sock.write(frame(ANIM, anim({ frameAt: 6 })));
    await wait(100);
  } finally { Date.now = realNow; }
  assert.strictEqual(anims(a).length, 1);
  for (const x of [a, b, c]) x.sock.destroy();
  server.close();
  console.log('relay anim PASS: owner-only team/area forwarding, invalid bodies ignored without disconnect');
})().catch(e => { console.error(e); process.exit(1); });
