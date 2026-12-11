// SPDX-License-Identifier: MIT
// An authenticated UDP probe arriving from source port 0 (a raw-socket sender can forge one) must
// not crash the relay (dgram send throws ERR_SOCKET_BAD_PORT for port 0) and must not become the
// player's endpoint, or a teammate's later movement would throw inside that teammate's handler.
'use strict';
const assert = require('assert');
const dgram = require('dgram');
const net = require('net');
const path = require('path');
const { createRelay, PROTO, frame, strBuf, udpPack, UDP } = require(path.join(__dirname, '../../server/relay.js'));
const HELLO = 0x01, WELCOME = 0x02;

// Capture the relay's UDP socket so a datagram with a forged rinfo can be delivered to its handler.
let relaySock = null;
const createSocket = dgram.createSocket;
dgram.createSocket = (...args) => (relaySock = createSocket(...args));

function join(port) {
  return new Promise((resolve, reject) => {
    let buf = Buffer.alloc(0);
    const got = { welcome: false, token: null };
    const sock = net.connect(port, '127.0.0.1', () => {
      const hello = Buffer.alloc(2); hello.writeUInt16LE(PROTO);
      sock.write(frame(HELLO, hello, strBuf('A'), strBuf('room'), strBuf('team'), Buffer.alloc(16, 0x41)));
    });
    sock.on('data', d => {
      buf = Buffer.concat([buf, d]);
      while (buf.length >= 5 && buf.length >= 4 + buf.readUInt32LE(0)) {
        const len = buf.readUInt32LE(0), type = buf[4], body = buf.subarray(5, 4 + len);
        buf = buf.subarray(4 + len);
        if (type === WELCOME) got.welcome = true;
        if (type === UDP.OFFER) got.token = Buffer.from(body);
        if (got.welcome && got.token) resolve({ sock, token: got.token });
      }
    });
    sock.on('error', reject);
    setTimeout(() => reject(new Error('no WELCOME/UDP_OFFER')), 2000);
  });
}

(async () => {
  const relay = createRelay();
  const { port, udp } = await relay.listen(0, '127.0.0.1');
  assert.ok(udp && relaySock, 'relay UDP socket bound');
  const a = await join(port);
  const probe = udpPack(a.token, 1, 0, Buffer.from([1, 0, 0, 0]));
  assert.doesNotThrow(() => relaySock.emit('message', probe, { address: '127.0.0.1', family: 'IPv4', port: 0, size: probe.length }));
  const p = [...relay.rooms.get('room').players.values()][0];
  assert.strictEqual(p.udpAddress, null, 'a port-0 probe must not set the endpoint');
  assert.strictEqual(p.udpProbe, 0, 'a port-0 probe must not be remembered');
  a.sock.destroy();
  await new Promise(r => relay.server.close(r));
  console.log('relay_udp_port0_test: ok');
  process.exit(0);
})().catch(e => { console.error(e); process.exit(1); });
