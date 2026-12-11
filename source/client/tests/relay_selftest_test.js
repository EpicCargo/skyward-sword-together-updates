// SPDX-License-Identifier: MIT
// First-session diagnostics on the Node relay: --selftest (TCP+UDP binding, loopback handshake,
// forwarding advice, busy-port messages), CLI argument handling, "Session full" when no player
// slot is free, and operator notes for a guest alone in a misspelled Room or a different Team.
// Loopback only.
'use strict';
const assert = require('assert');
const net = require('net');
const dgram = require('dgram');
const path = require('path');
const { execFileSync, spawnSync } = require('child_process');
const RELAY = path.join(__dirname, '../../server/relay.js');
const { createRelay, selftest, PROTO, T, frame, strBuf } = require(RELAY);

function join(port, name, room, team, session) {
  return new Promise((resolve, reject) => {
    let buf = Buffer.alloc(0);
    const sock = net.connect(port, '127.0.0.1', () => {
      const hello = Buffer.alloc(2); hello.writeUInt16LE(PROTO);
      sock.write(frame(T.HELLO, hello, strBuf(name), strBuf(room), strBuf(team), Buffer.alloc(16, session)));
    });
    sock.on('data', d => {
      buf = Buffer.concat([buf, d]);
      if (buf.length < 5 || buf.length < 4 + buf.readUInt32LE(0)) return;
      const type = buf[4], body = buf.subarray(5, 4 + buf.readUInt32LE(0));
      resolve({ sock, type, text: type === T.ERROR ? body.subarray(1, 1 + body[0]).toString() : '' });
    });
    sock.on('error', reject);
    setTimeout(() => reject(new Error('no reply for ' + name)), 2000);
  });
}
const listen = server => new Promise(r => server.listen(0, '127.0.0.1', () => r(server.address().port)));
const quiet = () => { const lines = []; return { lines, out: l => lines.push(l) }; };

(async () => {
  // 1. Free port: TCP handshake and UDP loopback pass, and the advice names the bound port.
  let o = quiet();
  let r = await selftest({ port: 0, host: '127.0.0.1', out: o.out });
  assert.ok(r.tcp && r.udp, o.lines.join('\n'));
  assert.ok(o.lines.some(l => l === `  TCP ${r.port} (required: join, progress, rewards, and movement fallback)`), o.lines.join('\n'));
  assert.ok(o.lines.some(l => l.startsWith(`  UDP ${r.port} (optional`)));
  assert.ok(o.lines.some(l => l.includes('cannot test your router')));
  assert.strictEqual(o.lines.at(-1), 'RESULT: PASS (TCP ready, UDP ready)');

  // 2. TCP port busy (the game already hosting): FAIL with a reason, not a stack trace.
  const busy = net.createServer();
  const busyPort = await listen(busy);
  o = quiet();
  r = await selftest({ port: busyPort, host: '127.0.0.1', out: o.out });
  assert.ok(!r.tcp, o.lines.join('\n'));
  assert.ok(o.lines.some(l => l.startsWith(`FAIL TCP: TCP port ${busyPort} is already in use`)), o.lines.join('\n'));
  busy.close();

  // 3. UDP port busy, TCP free: TCP still passes, UDP is a warning and the result says TCP movement.
  let udpBusy, udpPort;
  for (let attempt = 0; attempt < 50; attempt++) {
    udpBusy = dgram.createSocket('udp4');
    await new Promise(res => udpBusy.bind(0, '127.0.0.1', res));
    udpPort = udpBusy.address().port;
    const probe = net.createServer();
    const free = await new Promise(res => { probe.once('error', () => res(false)); probe.listen(udpPort, '127.0.0.1', () => probe.close(() => res(true))); });
    if (free) break;
    udpBusy.close();
  }
  o = quiet();
  r = await selftest({ port: udpPort, host: '127.0.0.1', out: o.out });
  assert.ok(r.tcp && !r.udp, o.lines.join('\n'));
  assert.ok(o.lines.some(l => l.startsWith(`WARN UDP: UDP port ${udpPort} is already in use`)), o.lines.join('\n'));
  assert.ok(o.lines.at(-1).includes('UDP unavailable, movement would use TCP'));
  udpBusy.close();

  // 4. CLI: --selftest exits 0 on a free port; a bad port is a clear usage error, not NaN.
  const cli = spawnSync(process.execPath, [RELAY, '--selftest', '0'], { env: { ...process.env, HOST: '127.0.0.1' }, encoding: 'utf8', timeout: 15000 });
  assert.strictEqual(cli.status, 0, cli.stdout + cli.stderr);
  assert.ok(cli.stdout.includes('RESULT: PASS'), cli.stdout);
  const bad = spawnSync(process.execPath, [RELAY, 'abc'], { encoding: 'utf8', timeout: 5000 });
  assert.strictEqual(bad.status, 2);
  assert.ok(bad.stderr.includes('Invalid port "abc"'), bad.stderr);
  assert.ok(execFileSync(process.execPath, [RELAY, '--help'], { encoding: 'utf8' }).includes('--selftest'));

  // 5. No free player slot: "Session full", which clients treat as retryable (like the built-in host).
  const small = createRelay({ maxId: 2 });
  const smallPort = await listen(small.server);
  const a = await join(smallPort, 'A', 'room', '', 1), b = await join(smallPort, 'B', 'room', '', 2);
  assert.strictEqual(a.type, T.WELCOME); assert.strictEqual(b.type, T.WELCOME);
  const c = await join(smallPort, 'C', 'room', '', 3);
  assert.strictEqual(c.type, T.ERROR);
  assert.ok(c.text.startsWith('Session full'), c.text);
  for (const x of [a, b, c]) x.sock.destroy();
  small.server.close();

  // 6. The relay cannot reject a wrong Room/Team, so it logs a note for the operator.
  const log = [];
  const relay = createRelay({ log: m => log.push(m) });
  const port = await listen(relay.server);
  const h = await join(port, 'Host', 'coop', 'red', 4);
  const g = await join(port, 'Guest', 'Coop', 'red', 5);
  assert.strictEqual(g.type, T.WELCOME); // a new, empty room: legal, so only the log can hint
  assert.ok(log.some(l => l.includes('alone in room "Coop"') && l.includes('"coop"')), log.join('\n'));
  const t = await join(port, 'Teammate', 'coop', 'blue', 6);
  assert.ok(log.some(l => l.includes('team "blue" differs from "red"')), log.join('\n'));
  for (const x of [h, g, t]) x.sock.destroy();
  relay.server.close();

  console.log('relay_selftest_test: ok');
  process.exit(0);
})().catch(e => { console.error(e); process.exit(1); });
