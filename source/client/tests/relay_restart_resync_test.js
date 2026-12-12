// SPDX-License-Identifier: MIT
// Relay restart mid-session, with and without --state-dir: story, item and scene flags converge
// for every player with nothing lost, 'local' and 'reserved-reward' story IDs never travel or
// persist, and no reward is granted twice. The relay is killed (SIGKILL) right after a flag it
// has not written yet, so the restarted relay holds an older file; guests and the host player
// progressed differently while it was down. Players are small models of the game bridge (see
// restart_resync_test.c): offline flags flush on WELCOME, then WORLD_REQUEST + RESYNC and an
// announce of every known flag and proven chest; a forwarded RESYNC announces again; received
// flags pass the client story policy (docs/story-sync-policy.tsv) before they are applied.
// Usage: node tests/relay_restart_resync_test.js
'use strict';
const assert = require('assert');
const net = require('net');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');
const RELAY = path.join(__dirname, '../../server/relay.js');
const { createRelay, PROTO, T, frame, strBuf, stateFileName } = require(RELAY);

const wait = ms => new Promise(r => setTimeout(r, ms));
const scratch = fs.mkdtempSync(path.join(os.tmpdir(), 'sst-relay-restart-'));

// The client story policy: only 'shared' rows travel.
const policy = new Map(fs.readFileSync(path.join(__dirname, '../../docs/story-sync-policy.tsv'), 'utf8')
  .split('\n').slice(1).filter(Boolean).map(l => l.split('\t')).map(([id, , p]) => [Number(id), p]));
const STORY = [3, 8, 16, 17, 18, 19, 20, 21, 23, 25];
const LOCAL = [292, 294, 296];
const RESERVED = [35, 326, 553];
for (const id of STORY) assert.strictEqual(policy.get(id), 'shared', `story ${id}`);
for (const id of LOCAL) assert.strictEqual(policy.get(id), 'local', `story ${id}`);
for (const id of RESERVED) assert.strictEqual(policy.get(id), 'reserved-reward', `story ${id}`);
const ITEM = [9, 10, 56], SCENE = [1, 5, 130]; // reviewed shared ownership bits and plain scene switches
const allowed = (kind, index) => kind === 0 ? policy.get(index) === 'shared' : kind === 1 ? ITEM.includes(index) : SCENE.includes(index);
const CHESTS = new Map([[2, 10], [15, 94]]); // catalogued pairs (server/reward-catalogue.json)
const key = (kind, index) => kind * 65536 + index;

let sessions = 1, pings = 1;
class Player {
  constructor(name) {
    this.name = name;
    this.session = Buffer.alloc(16); this.session.writeUInt32LE(sessions++);
    this.native = new Set(); this.known = new Set(); this.offline = new Set();
    this.chests = new Map(); this.receipts = new Set(); this.granted = new Map();
    this.c = null; this.liveChests = 0; this.live = new Map(); this.flagsIn = [];
  }
  send(type, body = Buffer.alloc(0)) { this.c.sock.write(frame(type, body)); }
  sendFlag(k) {
    if (!this.c || this.c.closed) { this.offline.add(k); return; }
    this.send(T.FLAG, Buffer.from([k >>> 16, k & 0xff, (k >>> 8) & 0xff, 1]));
  }
  sendChest(index, item) {
    if (!this.c || this.c.closed) return; // claims wait for the announce on connect
    const b = Buffer.alloc(4); b.writeUInt16LE(index, 0); b.writeUInt16LE(item, 2); this.send(T.CHEST, b);
  }
  announce() {
    for (const k of [...this.known].sort((a, b) => a - b)) this.sendFlag(k);
    for (const [index, item] of this.chests) this.sendChest(index, item);
  }
  progress(kind, index) {
    const k = key(kind, index);
    this.native.add(k);
    if (allowed(kind, index) && !this.known.has(k)) { this.known.add(k); this.sendFlag(k); }
  }
  open(index) {
    const item = CHESTS.get(index);
    this.receipts.add(index); this.granted.set(index, (this.granted.get(index) || 0) + 1);
    this.chests.set(index, item); this.sendChest(index, item);
  }
  onFrame(type, body) {
    if (type === T.FLAG && body.length === 6) {
      const kind = body[2], index = body.readUInt16LE(3), k = key(kind, index);
      this.flagsIn.push(k);
      if (body[5] === 1 && allowed(kind, index)) { this.known.add(k); this.native.add(k); } // applied on the next tick
    } else if (type === T.CHEST && body.length === 6) {
      const from = body.readUInt16LE(0), index = body.readUInt16LE(2), item = body.readUInt16LE(4);
      if (CHESTS.get(index) !== item) return;
      if (from) { this.liveChests++; this.live.set(index, (this.live.get(index) || 0) + 1); }
      this.chests.set(index, item);
      if (!this.receipts.has(index)) { this.receipts.add(index); this.granted.set(index, (this.granted.get(index) || 0) + 1); }
    } else if (type === T.RESYNC) this.announce();
  }
  connect(port) {
    return new Promise((resolve, reject) => {
      const c = this.c = { buf: Buffer.alloc(0), closed: false, waiters: [] };
      const sock = c.sock = net.connect(port, '127.0.0.1', () => {
        const hello = Buffer.alloc(2); hello.writeUInt16LE(PROTO);
        sock.write(frame(T.HELLO, hello, strBuf(this.name), strBuf('room'), strBuf('team'), this.session));
      });
      sock.on('data', d => {
        c.buf = Buffer.concat([c.buf, d]);
        while (c.buf.length >= 4 && c.buf.length >= 4 + c.buf.readUInt32LE(0)) {
          const len = c.buf.readUInt32LE(0), type = c.buf[4], body = Buffer.from(c.buf.subarray(5, 4 + len));
          c.buf = c.buf.subarray(4 + len);
          if (type === T.WELCOME) {
            // sst_net WELCOME: queued flags, then a tagged WORLD_REQUEST and RESYNC; the bridge announces.
            for (const k of this.offline) this.send(T.FLAG, Buffer.from([k >>> 16, k & 0xff, (k >>> 8) & 0xff, 1]));
            this.offline.clear();
            const cookie = Buffer.alloc(4); cookie.writeUInt32LE(pings++);
            this.send(T.WORLD_REQUEST, cookie); this.send(T.RESYNC);
            this.announce();
            resolve(this);
            continue;
          }
          if (type === T.ERROR) reject(new Error(`${this.name}: ${body.subarray(1)}`));
          c.waiters = c.waiters.filter(w => !w(type, body));
          this.onFrame(type, body);
        }
      });
      sock.on('close', () => { c.closed = true; });
      sock.on('error', () => {});
      setTimeout(() => reject(new Error(`no WELCOME for ${this.name}`)), 3000);
    });
  }
  sync() {
    const b = Buffer.alloc(4); b.writeUInt32LE(pings++);
    const done = new Promise((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error(`${this.name}: no PONG`)), 3000);
      this.c.waiters.push((type, body) => (type === T.PONG && body.equals(b) ? (clearTimeout(timer), resolve(), true) : false));
    });
    this.send(T.PING, b);
    return done;
  }
  drop() { if (this.c) this.c.sock.destroy(); }
}
// Round trips until a whole round moves no FLAG/CHEST (a RESYNC answer can trigger more traffic).
async function settle(players) {
  const online = players.filter(p => p.c && !p.c.closed);
  for (let round = 0; round < 20; round++) {
    const before = online.map(p => p.flagsIn.length + p.liveChests).join();
    for (const p of online) await p.sync();
    for (const p of online) await p.sync();
    if (online.map(p => p.flagsIn.length + p.liveChests).join() === before) return;
  }
  throw new Error('traffic never settled');
}
function expectConverged(players, what) {
  const union = new Set();
  for (const p of players) for (const k of p.native) if (allowed(k >>> 16, k & 0xffff)) union.add(k);
  for (const p of players) for (const k of union) assert.ok(p.native.has(k), `${what}: ${p.name} lacks ${k >>> 16}:${k & 0xffff}`);
  return union;
}
function expectPolicy(players) {
  for (const id of [...LOCAL, ...RESERVED]) {
    const owners = players.filter(p => p.native.has(key(0, id)));
    assert.ok(owners.length <= 1, `story ${id} spread to ${owners.map(p => p.name)}`);
    for (const p of players) assert.ok(!p.flagsIn.includes(key(0, id)) || LOCAL.includes(id), `${p.name} received reserved ${id}`);
  }
}
function expectRewards(players) {
  for (const p of players) for (const index of CHESTS.keys())
    assert.strictEqual(p.granted.get(index), 1, `${p.name} granted chest ${index} ${p.granted.get(index) || 0} times`);
}

function startChild(dir, intervalSec) {
  return new Promise((resolve, reject) => {
    const child = spawn(process.execPath, [RELAY, '--state-dir', dir, '--state-interval', String(intervalSec), '0'],
      { env: { ...process.env, HOST: '127.0.0.1' }, stdio: ['ignore', 'pipe', 'pipe'] });
    let out = '';
    child.stdout.on('data', d => {
      out += d;
      const m = /relay on tcp:\/\/127\.0\.0\.1:(\d+)/.exec(out);
      if (m) resolve({ child, port: Number(m[1]) });
    });
    child.stderr.on('data', d => { out += d; });
    child.on('exit', code => reject(new Error(`relay exited ${code}: ${out}`)));
  });
}
async function kill(r) {
  r.child.removeAllListeners('exit');
  const gone = new Promise(done => r.child.once('exit', done));
  r.child.kill('SIGKILL');
  await gone;
}
async function startRelay(stateDir) {
  const relay = createRelay({ udp: false, stateDir, stateIntervalMs: 50 });
  await new Promise(r => relay.server.listen(0, '127.0.0.1', r));
  return { relay, port: relay.server.address().port };
}
function savedFlags(dir) {
  const file = path.join(dir, stateFileName('room', 'team'));
  return fs.existsSync(file) ? new Map(JSON.parse(fs.readFileSync(file, 'utf8')).flags) : new Map();
}

async function scenario(persist) {
  const label = persist ? 'with --state-dir' : 'memory only';
  const dir = path.join(scratch, persist ? 'state' : 'none');
  const [host, g1, g2, g3] = ['host', 'guest1', 'guest2', 'guest3'].map(n => new Player(n));
  const team = [host, g1, g2];
  // The session before the restart: shared progress, a chest, and local/reserved progress.
  const first = await startChild(dir, persist ? 0.2 : 3600);
  for (const p of team) await p.connect(first.port);
  host.progress(0, STORY[0]); g1.progress(1, ITEM[0]); g2.progress(2, SCENE[0]);
  g1.progress(0, LOCAL[0]); host.progress(0, RESERVED[0]);
  g1.open(2);
  // A misbehaving client's raw reserved flag: never cached, forwarded or saved.
  g2.send(T.FLAG, Buffer.from([0, RESERVED[1] & 0xff, RESERVED[1] >> 8, 1]));
  await settle(team);
  expectConverged(team, `${label}, before restart`);
  if (persist) {
    for (let i = 0; i < 100 && savedFlags(dir).size < 3; i++) await wait(20);
    assert.strictEqual(savedFlags(dir).size, 3, 'the debounced write holds the early flags');
  }
  // Guest 2 drops; guest 1 makes progress the relay forwards to the host but never writes.
  g2.drop();
  g1.progress(0, STORY[1]);
  await settle([host, g1]);
  assert.ok(host.native.has(key(0, STORY[1])));
  await kill(first);
  for (let i = 0; i < 100 && team.some(p => !p.c.closed); i++) await wait(10); // offline from here: flags queue
  assert.ok(team.every(p => p.c.closed), 'every link closed with the relay');
  // Everyone plays on while the relay is down: diverging guests, and the host player.
  g1.progress(0, STORY[2]); g1.progress(2, SCENE[1]);
  g2.progress(0, STORY[3]); g2.progress(1, ITEM[1]); g2.progress(0, LOCAL[1]); g2.open(15);
  host.progress(0, STORY[4]); host.progress(1, ITEM[2]); host.progress(0, RESERVED[2]);

  const second = await startRelay(persist ? dir : null);
  for (const p of team) { p.flagsIn = []; p.live.clear(); }
  await host.connect(second.port); await settle([host]);
  // The restored file replays to the first player back; a memory-only relay starts empty.
  assert.strictEqual(host.flagsIn.includes(key(1, ITEM[0])), persist, 'first player back gets the saved cache');
  await g1.connect(second.port); await settle([host, g1]);
  await g2.connect(second.port); await g3.connect(second.port);
  const all = [host, g1, g2, g3];
  await settle(all);
  const union = expectConverged(all, `${label}, after restart`);
  expectPolicy(all);
  expectRewards(all);
  // A claim the relay holds again (from the file, or from the first player back's announce) is
  // never forwarded live a second time. Guest 2's offline claim is new to the relay: it is
  // forwarded live once to each teammate already back.
  assert.strictEqual(host.live.get(2) || 0, 0, 'known claim not forwarded again');
  assert.strictEqual(host.live.get(15), 1, 'offline claim forwarded once');
  assert.strictEqual(g1.live.get(15), 1, 'offline claim forwarded once');
  // The relay cache (as saved) is exactly the union: nothing lost, nothing local or reserved.
  for (const p of all) p.drop();
  await wait(100);
  await new Promise(r => second.relay.server.close(r));
  if (persist) {
    const saved = savedFlags(dir);
    assert.deepStrictEqual([...saved.keys()].sort((a, b) => a - b), [...union].sort((a, b) => a - b), 'saved cache is the union');
  }
  console.log(`ok  ${label}: ${union.size} flags converge for 4 players after a SIGKILL mid-session; ` +
    'local/reserved IDs stay personal; each reward granted once');
}

(async () => {
  await scenario(true);
  await scenario(false);
  fs.rmSync(scratch, { recursive: true, force: true });
  console.log('relay restart resync PASS');
})().catch(e => { console.error(e); fs.rmSync(scratch, { recursive: true, force: true }); process.exit(1); });
