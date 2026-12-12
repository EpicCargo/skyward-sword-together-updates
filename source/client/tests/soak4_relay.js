// server/relay.js for tests/soak4_test.py: prints its port (TCP and UDP bound on it), then answers
// "stats" on stdin with the largest send queue (socket writableLength) any player had since the
// previous answer and the heap; "state" answers the players it holds (id, name, room, connected),
// sessions and open connections (tests/blackout_test.py).
// SST_SOAK_RELAY_PORT: listen on this port (a restarted relay keeps the port the proxy forwards to);
// SST_SOAK_RELAY_STATE_DIR: the relay's --state-dir (soak4_test.py --relay-restart state).
'use strict';
const path = require('path');
const { createRelay } = require(process.env.SST_RELAY_JS ? path.resolve(process.env.SST_RELAY_JS) : path.join(__dirname, '../../server/relay.js'));
(async () => {
  // Port 0 picks the TCP port; retry until its UDP twin is free too, so UDP faults reach the relay.
  let relay;
  const fixed = Number(process.env.SST_SOAK_RELAY_PORT || 0);
  const stateDir = process.env.SST_SOAK_RELAY_STATE_DIR || null;
  for (let attempt = 0; attempt < 32; attempt++) {
    relay = createRelay({ stateDir });
    let bound = null;
    try { bound = await relay.listen(fixed, '127.0.0.1'); } catch (e) { if (!fixed || e.code !== 'EADDRINUSE') throw e; }
    if (bound && (bound.udp || (fixed && attempt === 31))) break;
    if (bound) await new Promise(r => relay.server.close(r));
    if (fixed) await new Promise(r => setTimeout(r, 250)); // the killed relay's port is not free yet
  }
  const { server, rooms } = relay;
  let queueMax = 0;
  setInterval(() => {
    for (const r of rooms.values()) for (const p of r.players.values())
      if (p.sock && p.sock.writableLength > queueMax) queueMax = p.sock.writableLength;
  }, 2).unref();
  console.log(server.address().port);
  let buf = '';
  process.stdin.on('data', d => {
    buf += d;
    for (let i; (i = buf.indexOf('\n')) >= 0; buf = buf.slice(i + 1))
      if (buf.slice(0, i).trim() === 'state') { // tests/blackout_test.py: who the relay holds
        const players = [];
        for (const [name, r] of rooms) for (const p of r.players.values()) players.push([p.id, p.name, name, !!p.sock]);
        const { sessions, connections } = relay.stats();
        console.log(JSON.stringify({ players, sessions, connections }));
      } else if (buf.slice(0, i).trim() === 'stats') {
        console.log(JSON.stringify({ queue_max: queueMax, heap: process.memoryUsage().heapUsed }));
        queueMax = 0;
      }
  });
  process.stdin.on('end', () => server.close(() => process.exit(0)));
})().catch(e => { console.error(e); process.exit(1); });
