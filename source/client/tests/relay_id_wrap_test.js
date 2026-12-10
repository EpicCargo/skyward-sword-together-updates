// SPDX-License-Identifier: MIT
// Relay ids wrap after 0xfff0 and must skip ids still held by a live session.
'use strict';
const assert = require('assert');
const net = require('net');
const path = require('path');
const { createRelay, PROTO, frame, strBuf } = require(path.join(__dirname, '../../server/relay.js'));
const HELLO = 0x01, WELCOME = 0x02;

function join(port, name) {
  return new Promise((resolve, reject) => {
    let buf = Buffer.alloc(0);
    const sock = net.connect(port, '127.0.0.1', () => {
      const hello = Buffer.alloc(2); hello.writeUInt16LE(PROTO);
      sock.write(frame(HELLO, hello, strBuf(name), strBuf('room'), strBuf('team'), Buffer.alloc(16, name.charCodeAt(0))));
    });
    sock.on('data', d => {
      buf = Buffer.concat([buf, d]);
      if (buf.length >= 7 && buf[4] === WELCOME) resolve({ sock, id: buf.readUInt16LE(5) });
    });
    sock.on('error', reject);
    setTimeout(() => reject(new Error('no WELCOME for ' + name)), 2000);
  });
}

(async () => {
  const { server } = createRelay({ maxId: 3 });
  await new Promise(r => server.listen(0, '127.0.0.1', r));
  const port = server.address().port;
  const a = await join(port, 'A'), b = await join(port, 'B'), c = await join(port, 'C');
  assert.deepStrictEqual([a.id, b.id, c.id], [1, 2, 3]);
  // Counter wraps to 1 while A (1) and B (2) still hold their sessions: the newcomer must not reuse them.
  c.sock.destroy();                            // C disconnects, freeing 3
  await new Promise(r => setTimeout(r, 100));
  const d = await join(port, 'D');
  assert.strictEqual(d.id, 3, `expected the free id 3, got ${d.id}`);
  for (const x of [a, b, d]) x.sock.destroy();
  server.close();
  console.log('relay_id_wrap_test: ok');
  process.exit(0);
})().catch(e => { console.error(e); process.exit(1); });
