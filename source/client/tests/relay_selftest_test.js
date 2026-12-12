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
const { createRelay, selftest, PROTO, T, UDP, frame, strBuf, udpPack, addressScope, natVerdict, lanAddresses, addressAdvice } = require(RELAY);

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
  assert.ok(o.lines.some(l => l.includes('cannot test the port forward itself')));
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

  // 7. Address scope: home router cases (LAN, CGNAT/VPN, public, IPv6) are told apart without lookups.
  const scopes = { '8.8.8.8': 'public', '203.0.113.5': 'public', '192.168.1.50': 'private', '10.0.0.2': 'private',
    '172.16.0.1': 'private', '172.32.0.1': 'public', '100.64.0.1': 'shared', '100.127.255.254': 'shared',
    '100.128.0.1': 'public', '169.254.10.1': 'link-local', '127.0.0.1': 'loopback', '0.0.0.0': 'reserved',
    '224.0.0.1': 'reserved', '2001:db8::1': 'ipv6-global', '[2a00:1450::1]': 'ipv6-global', 'fd12::1': 'ipv6-ula',
    'fe80::1%eth0': 'ipv6-link-local', '::1': 'ipv6-loopback', '::ffff:192.168.0.9': 'private',
    'example.com': 'invalid', '': 'invalid', '300.1.1.1': 'invalid' };
  for (const [ip, want] of Object.entries(scopes)) assert.strictEqual(addressScope(ip), want, ip);

  // 8. Router verdicts from the WAN address (router status page) and the public address (any IP site).
  const verdict = (w, p) => natVerdict(w, p, 7623);
  assert.strictEqual(verdict('100.72.3.4').verdict, 'cgnat');
  assert.ok(verdict('100.72.3.4').text.includes('room code'));
  assert.strictEqual(verdict('192.168.0.2').verdict, 'double-nat');
  assert.strictEqual(verdict('203.0.113.5', '198.51.100.7').verdict, 'cgnat');
  assert.strictEqual(verdict('203.0.113.5', ' 203.0.113.5 ').verdict, 'public');
  assert.ok(verdict('203.0.113.5', '203.0.113.5').text.includes('Guests join 203.0.113.5:7623'));
  assert.ok(verdict('203.0.113.5').text.includes('what is my IP'));
  assert.strictEqual(verdict('2001:db8::1').verdict, 'ipv6');
  assert.ok(verdict('2001:db8::1').text.includes('IPv4 only'));
  assert.strictEqual(verdict('0.0.0.0').verdict, 'ipv6');
  assert.strictEqual(verdict('192.0.0.2').verdict, 'ipv6');
  assert.ok(verdict('192.0.0.2').text.includes('DS-Lite'));
  assert.strictEqual(verdict('nope').verdict, 'invalid');
  assert.strictEqual(verdict('127.0.0.1').verdict, 'invalid');
  assert.strictEqual(verdict('203.0.113.5', '10.1.1.1').verdict, 'invalid');

  // 9. This PC's own addresses: VPN range, several LANs, a directly public PC, IPv6-only public.
  const ifs = (...list) => lanAddresses({ nic: list.map(([address, family]) => ({ address, family, internal: false })),
    lo: [{ address: '127.0.0.1', family: 'IPv4', internal: true }] });
  let adv = addressAdvice(ifs(['192.168.1.50', 'IPv4']), 7623);
  assert.strictEqual(adv.length, 1, adv.join('\n'));
  assert.ok(adv[0].includes('192.168.1.50 (nic, home network (LAN) address)'), adv[0]);
  adv = addressAdvice(ifs(['192.168.1.50', 'IPv4'], ['172.20.0.1', 'IPv4'], ['100.101.2.3', 'IPv4']), 7623).join('\n');
  assert.ok(adv.includes('several home network addresses') && adv.includes('Tailscale'), adv);
  adv = addressAdvice(ifs(['203.0.113.9', 'IPv4']), 7623).join('\n');
  assert.ok(adv.includes('no router to forward') && adv.includes('203.0.113.9:7623'), adv);
  adv = addressAdvice(ifs(['192.168.1.50', 'IPv4'], ['2001:db8::5', 'IPv6'], ['fe80::5', 'IPv6']), 7623).join('\n');
  assert.ok(adv.includes('listens on IPv4 only'), adv);
  adv = addressAdvice(ifs(['169.254.1.1', 'IPv4']), 7623).join('\n');
  assert.ok(adv.includes('DHCP failed') && adv.includes('no home network IPv4 address'), adv);

  // 10. Selftest with --wan/--public prints a ROUTER verdict; nothing is fetched. CLI validates the IPs.
  o = quiet();
  r = await selftest({ port: 0, host: '127.0.0.1', out: o.out, wan: '100.80.0.1', interfaces: {} });
  assert.strictEqual(r.nat, 'cgnat');
  assert.ok(o.lines.some(l => l.startsWith('FAIL ROUTER: ') && l.includes('carrier-grade NAT')), o.lines.join('\n'));
  assert.ok(o.lines.some(l => l === "This PC's IPv4 addresses: none found"), o.lines.join('\n'));
  assert.ok(!r.ok && r.tcp, o.lines.join('\n'));
  assert.strictEqual(o.lines.at(-1), 'RESULT: FAIL (this PC is ready, but carrier-grade NAT blocks direct hosting; use a room code or VPN)');
  o = quiet();
  r = await selftest({ port: 0, host: '127.0.0.1', out: o.out, wan: '203.0.113.5', publicIp: '203.0.113.5' });
  assert.ok(r.ok && o.lines.at(-1).startsWith('RESULT: PASS'), o.lines.join('\n'));
  assert.ok(o.lines.some(l => l === `PASS ROUTER: The router's WAN address 203.0.113.5 is public and matches your public ` +
    `address, so port forwarding can work. Guests join 203.0.113.5:${r.port}.`), o.lines.join('\n'));
  const cliWan = spawnSync(process.execPath, [RELAY, '--selftest', '--wan', '192.168.0.2', '--public=203.0.113.5', '0'],
    { env: { ...process.env, HOST: '127.0.0.1' }, encoding: 'utf8', timeout: 15000 });
  assert.strictEqual(cliWan.status, 1, cliWan.stdout + cliWan.stderr);
  assert.ok(cliWan.stdout.includes('FAIL ROUTER: ') && cliWan.stdout.includes('double NAT'), cliWan.stdout);
  o = quiet();
  await selftest({ port: 0, host: '127.0.0.1', out: o.out, publicIp: '203.0.113.5' });
  assert.ok(o.lines.some(l => l.includes('--public alone is not enough')), o.lines.join('\n'));
  const badWan = spawnSync(process.execPath, [RELAY, '--selftest', '--wan', 'router.local'], { encoding: 'utf8', timeout: 5000 });
  assert.strictEqual(badWan.status, 2);
  assert.ok(badWan.stderr.includes('--wan needs an IP address'), badWan.stderr);

  // 11. MTU safety: the largest movement datagram plus IPv6 (40) and UDP (8) headers stays far below any
  // real link MTU (IPv6 guarantees 1280; 576 is what every IPv4 host must accept), even inside a VPN
  // tunnel, so it does not fragment. Pack refuses anything larger.
  assert.ok(UDP.MAX + 40 + 8 <= 576, `UDP.MAX ${UDP.MAX}`);
  assert.strictEqual(udpPack(Buffer.alloc(16), 1, 0, Buffer.alloc(UDP.MAX - UDP.HEADER)).length, UDP.MAX);
  assert.strictEqual(udpPack(Buffer.alloc(16), 1, 0, Buffer.alloc(UDP.MAX - UDP.HEADER + 1)), null);

  console.log('relay_selftest_test: ok');
  process.exit(0);
})().catch(e => { console.error(e); process.exit(1); });
