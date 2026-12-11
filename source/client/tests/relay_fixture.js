// server/relay.js as a drop-in for build/host_fixture in the Python network tests
// (SST_TEST_HOST_COMMAND='["node", "tests/relay_fixture.js"]'): `relay_fixture.js [PORT] [ROOM]`
// binds TCP+UDP on 127.0.0.1 (PORT 0: a port whose UDP twin is free too), prints the port once
// both are settled and stops cleanly when stdin closes. ROOM is accepted for parity and ignored
// (any room name opens a relay room). Loopback only.
'use strict';
const path = require('path');
const { createRelay } = require(process.env.SST_RELAY_JS ? path.resolve(process.env.SST_RELAY_JS) : path.join(__dirname, '../../server/relay.js'));

(async () => {
  const wanted = Number(process.argv[2] || 0);
  let relay, bound;
  for (let attempt = 0; attempt < 32; attempt++) {
    relay = createRelay();
    bound = await relay.listen(wanted, '127.0.0.1');
    // An explicit port keeps whatever UDP it got (a busy UDP port must leave TCP hosting working).
    if (bound.udp || wanted) break;
    await new Promise(r => relay.server.close(r));
  }
  const sockets = new Set();
  relay.server.on('connection', s => { sockets.add(s); s.on('close', () => sockets.delete(s)); });
  console.log(bound.port);
  process.stdin.resume();
  process.stdin.on('end', () => {
    for (const s of sockets) s.destroy();
    relay.server.close(() => process.exit(0));
  });
})().catch(e => { console.error(e); process.exit(1); });
