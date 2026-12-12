// SPDX-License-Identifier: MIT
// Connection limits of the internet-facing Node relay: the total cap, the per-address cap (counting
// connections that never sent a HELLO; loopback aliases 127.0.0.2/3 stand in for other hosts), the
// pre-HELLO deadline against slow senders, the stats() counters, and the CLI/env options.
// Loopback only.
'use strict';
const assert = require('assert');
const net = require('net');
const path = require('path');
const { spawnSync } = require('child_process');
const RELAY = path.join(__dirname, '../../server/relay.js');
const { createRelay, parseArgs, ipKey, LIMITS, PROTO, T, frame, strBuf } = require(RELAY);

const wait = ms => new Promise(r => setTimeout(r, ms));
// A raw client from `local` (a loopback alias); collects frames and resolves `closed` on close.
function open(port, local = '127.0.0.1', onConnect = () => {}) {
  return new Promise((resolve, reject) => {
    const c = { frames: [], buf: Buffer.alloc(0) };
    c.closed = new Promise(r => { c.onClose = r; });
    c.sock = net.connect({ port, host: '127.0.0.1', localAddress: local }, () => { onConnect(c); resolve(c); });
    c.sock.on('data', d => {
      c.buf = Buffer.concat([c.buf, d]);
      while (c.buf.length >= 5 && c.buf.length >= 4 + c.buf.readUInt32LE(0)) {
        const len = c.buf.readUInt32LE(0);
        c.frames.push({ type: c.buf[4], body: Buffer.from(c.buf.subarray(5, 4 + len)) });
        c.buf = c.buf.subarray(4 + len);
      }
    });
    c.sock.on('error', () => {});
    c.sock.on('close', () => c.onClose());
    c.sock.once('error', reject);
  });
}
function hello(c, name, session) {
  const v = Buffer.alloc(2); v.writeUInt16LE(PROTO);
  c.sock.write(frame(T.HELLO, v, strBuf(name), strBuf('limits'), strBuf('team'), Buffer.alloc(16, session)));
}
async function until(fn, ms = 2000, what = 'condition') {
  const end = Date.now() + ms;
  while (Date.now() < end) { if (fn()) return; await wait(5); }
  throw new Error('timed out waiting for ' + what);
}
const errorText = c => {
  const f = c.frames.find(x => x.type === T.ERROR);
  return f ? f.body.subarray(1, 1 + f.body[0]).toString() : null;
};
async function refused(c, ms = 2000) {
  await Promise.race([c.closed, wait(ms).then(() => { throw new Error('refused connection stayed open'); })]);
  return errorText(c);
}
async function welcomed(c, name, session) {
  hello(c, name, session);
  await until(() => c.frames.some(f => f.type === T.WELCOME), 2000, `WELCOME for ${name}`);
}
async function start(opts) {
  const relay = createRelay({ udp: false, ...opts });
  const { port } = await relay.listen(0, '127.0.0.1');
  return { relay, port };
}
async function stop(relay, clients) {
  for (const c of clients) c.sock.destroy();
  await until(() => relay.stats().connections === 0, 2000, 'connections to drain');
  await new Promise(r => relay.server.close(r));
}

async function totalCap() {
  const { relay, port } = await start({ maxConnections: 4, maxPerIp: 0, helloTimeoutMs: 0 });
  const held = [];
  for (let i = 0; i < 4; i++) held.push(await open(port, `127.0.0.${2 + (i & 1)}`));
  await welcomed(held[0], 'A', 1);                              // one joined, three never send a HELLO
  await until(() => relay.stats().connections === 4, 2000, 'four counted');
  // Like the game, the refused client writes its HELLO at once: the refusal must still arrive intact
  // (read and discarded, not reset), and start "Session full" so the game keeps retrying.
  const over = await open(port, '127.0.0.3', c => hello(c, 'X', 9));
  assert.strictEqual(await refused(over), 'Session full (relay at its 4-connection limit)');
  let s = relay.stats();
  assert.deepStrictEqual([s.connections, s.preHello, s.players, s.refusedTotal, s.refusedPerIp, s.peakConnections],
    [4, 3, 1, 1, 0, 4], JSON.stringify(s));
  assert.ok(!held.some(c => c.sock.destroyed), 'a refusal closed a held connection');
  // A freed slot admits the next one, and the joined player never noticed.
  held[1].sock.destroy();
  await until(() => relay.stats().connections === 3, 2000, 'slot freed');
  const next = await open(port, '127.0.0.3');
  await welcomed(next, 'B', 2);
  await until(() => held[0].frames.some(f => f.type === T.PLAYER_JOIN), 2000, 'A hears B');
  s = relay.stats();
  assert.deepStrictEqual([s.connections, s.preHello, s.players, s.refusedTotal], [4, 2, 2, 1], JSON.stringify(s));
  await stop(relay, [...held, next]);
  console.log('ok  total connection cap: "Session full" ERROR survives an unread HELLO, joined players unaffected, freed slot reusable');
}

async function perIpCap() {
  const { relay, port } = await start({ maxConnections: 0, maxPerIp: 2, helloTimeoutMs: 0 });
  const two = [await open(port, '127.0.0.2'), await open(port, '127.0.0.2')];
  await welcomed(two[0], 'A', 1);                               // one joined, one silent: both count
  const third = await open(port, '127.0.0.2', c => hello(c, 'X', 9));
  assert.strictEqual(await refused(third), 'Session full (2 connections from your address)');
  // Other addresses are counted on their own.
  const other = [await open(port, '127.0.0.3'), await open(port, '127.0.0.3'), await open(port, '127.0.0.1')];
  await welcomed(other[0], 'B', 2);
  await welcomed(other[2], 'C', 3);
  const fourth = await open(port, '127.0.0.3');
  assert.strictEqual(await refused(fourth), 'Session full (2 connections from your address)');
  let s = relay.stats();
  assert.deepStrictEqual([s.connections, s.addresses, s.preHello, s.players, s.refusedPerIp, s.refusedTotal],
    [5, 3, 2, 3, 2, 0], JSON.stringify(s));
  // Closing the silent one frees its address's slot.
  two[1].sock.destroy();
  await until(() => relay.stats().connections === 4, 2000, 'slot freed');
  const again = await open(port, '127.0.0.2');
  await welcomed(again, 'D', 4);
  s = relay.stats();
  assert.deepStrictEqual([s.connections, s.preHello, s.players, s.refusedPerIp], [5, 1, 4, 2], JSON.stringify(s));
  await stop(relay, [...two, ...other, again]);
  const end = relay.stats();
  assert.deepStrictEqual([end.connections, end.addresses, end.preHello], [0, 0, 0], JSON.stringify(end));
  console.log('ok  per-address cap: un-HELLOed connections count, 127.0.0.2/3 and .1 separate, freed slot reusable');
}

async function helloDeadline() {
  const { relay, port } = await start({ maxConnections: 0, maxPerIp: 0, helloTimeoutMs: 300 });
  const t0 = Date.now();
  const silent = await open(port, '127.0.0.2');
  // A slowloris: a HELLO header announcing 200 bytes, then one byte every 50 ms (each resets the
  // 30 s idle timer, never the join deadline).
  const slow = await open(port, '127.0.0.3');
  const head = Buffer.alloc(5); head.writeUInt32LE(201, 0); head[4] = T.HELLO;
  slow.sock.write(head);
  const drip = setInterval(() => { if (!slow.sock.destroyed) slow.sock.write(Buffer.from([0x41])); }, 50);
  const joined = await open(port, '127.0.0.2');
  await welcomed(joined, 'A', 1);
  try {
    // Closed without an ERROR, like sst_host.c's pre-join drop (a real client just reconnects).
    for (const c of [silent, slow]) assert.strictEqual(await refused(c, 3000), null);
  } finally { clearInterval(drip); }
  const took = Date.now() - t0;
  assert.ok(took >= 250 && took < 2000, `deadline closed after ${took} ms (deadline 300 ms)`);
  // The joined player is past its deadline and stays.
  await wait(200);
  joined.sock.write(frame(T.PING, Buffer.from([1, 2, 3, 4])));
  await until(() => joined.frames.some(f => f.type === T.PONG), 2000, 'PONG');
  assert.ok(!joined.sock.destroyed);
  const s = relay.stats();
  assert.deepStrictEqual([s.helloTimeouts, s.connections, s.preHello, s.players], [2, 1, 0, 1], JSON.stringify(s));
  await stop(relay, [joined]);
  console.log(`ok  pre-HELLO deadline: silent and trickling connections closed after ${took} ms, joined player stays`);
}

async function defaultsAndCli() {
  const relay = createRelay({ udp: false });
  const s = relay.stats();
  assert.deepStrictEqual(s.limits, { maxConnections: 256, maxPerIp: 16, helloTimeoutMs: 10000 });
  assert.deepStrictEqual(LIMITS, s.limits);
  for (const k of ['connections', 'preHello', 'addresses', 'peakConnections', 'refusedTotal', 'refusedPerIp', 'helloTimeouts', 'dropped'])
    assert.strictEqual(s[k], 0, k);
  assert.strictEqual(relay.server.maxConnections, 256 * 2 + 64, 'hard backstop above the refusing cap');
  // Flags beat the environment; both forms of a flag; seconds become milliseconds; 0 turns a limit off.
  let a = parseArgs(['--max-per-ip', '4', '--hello-timeout=2.5', '9000'], { SST_RELAY_MAX_CONNECTIONS: '50', SST_RELAY_MAX_PER_IP: '9' });
  assert.deepStrictEqual([a.error, a.positional, a.limits], [null, ['9000'], { maxConnections: 50, maxPerIp: 4, helloTimeoutMs: 2500 }]);
  a = parseArgs([], { SST_RELAY_HELLO_TIMEOUT: '0', SST_RELAY_MAX_CONNECTIONS: '0' });
  assert.deepStrictEqual(a.limits, { maxConnections: 0, helloTimeoutMs: 0 });
  for (const [args, env] of [[['--max-per-ip', '1.5'], {}], [['--max-connections=-1'], {}], [['--hello-timeout'], {}],
    [['--max-per-ip', 'x'], {}], [[], { SST_RELAY_MAX_PER_IP: 'many' }], [['--nope'], {}]])
    assert.ok(parseArgs(args, env).error, JSON.stringify(args) + JSON.stringify(env));
  assert.deepStrictEqual(['10.0.0.1', '::ffff:10.0.0.1', '2001:db8::1', '2001:db8:0:0:ffff::2', 'fe80::1%eth0'].map(ipKey),
    ['10.0.0.1', '10.0.0.1', '2001:db8:0:0::/64', '2001:db8:0:0::/64', 'fe80:0:0:0::/64']);
  const help = spawnSync(process.execPath, [RELAY, '--help'], { encoding: 'utf8' });
  assert.strictEqual(help.status, 0);
  for (const word of ['--max-connections', '--max-per-ip', '--hello-timeout', 'SST_RELAY_MAX_CONNECTIONS', 'SST_RELAY_MAX_PER_IP', 'SST_RELAY_HELLO_TIMEOUT'])
    assert.ok(help.stdout.includes(word), `--help lacks ${word}`);
  const bad = spawnSync(process.execPath, [RELAY, '--max-per-ip', 'x'], { encoding: 'utf8' });
  assert.strictEqual(bad.status, 2);
  assert.ok(bad.stderr.includes('Invalid --max-per-ip'), bad.stderr);
  console.log('ok  defaults (256 / 16 / 10 s), stats counters start at zero, CLI flags, env vars and --help');
}

(async () => {
  await defaultsAndCli();
  await totalCap();
  await perIpCap();
  await helloDeadline();
  console.log('relay_limits_test: ok');
  process.exit(0);
})().catch(e => { console.error(e); process.exit(1); });
