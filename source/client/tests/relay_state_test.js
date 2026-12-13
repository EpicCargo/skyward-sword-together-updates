// SPDX-License-Identifier: MIT
// Optional relay persistence (--state-dir, docs/hosting.md): a restart mid-campaign (clean exit or
// SIGKILL after a debounced write) gives a late joiner exactly the replay and follow-up frames a
// relay that never restarted gives; corrupt, truncated, oversized and foreign files are ignored
// with a log line; hostile room names never leave the directory; writes are debounced, flushed
// when a team empties and on exit; old files expire and the file cap removes the oldest.
// Usage: node tests/relay_state_test.js
'use strict';
const assert = require('assert');
const net = require('net');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');
const RELAY = path.join(__dirname, '../../server/relay.js');
const { createRelay, PROTO, frame, strBuf, stateFileName } = require(RELAY);

const HELLO = 0x01, WELCOME = 0x02, JOIN = 0x03, LEAVE = 0x04, ERROR = 0x05, PING = 0x06, PONG = 0x07, SCENE = 0x10,
  POSE = 0x11, FLAG = 0x20, WORLD_REQUEST = 0x21, CHEST = 0x23, WORLD_DONE = 0x24, PICKUP = 0x33;
const FORWARDED = new Set([SCENE, POSE, FLAG, CHEST]);
const wait = ms => new Promise(r => setTimeout(r, ms));
const scratch = fs.mkdtempSync(path.join(os.tmpdir(), 'sst-relay-state-'));
let dirs = 0;
const freshDir = () => path.join(scratch, `state${++dirs}`);

// ---- a minimal game client: frames in arrival order, sender IDs mapped to player names
let sessions = 1, pings = 1;
function client(port, name, { room = 'room', team = 'team' } = {}) {
  return new Promise((resolve, reject) => {
    const c = { name, frames: [], names: new Map([[0, 'sys']]), waiters: [], closed: false, buf: Buffer.alloc(0) };
    const session = Buffer.alloc(16); session.writeUInt32LE(sessions++);
    const sock = c.sock = net.connect(port, '127.0.0.1', () => {
      const hello = Buffer.alloc(2); hello.writeUInt16LE(PROTO);
      sock.write(frame(HELLO, hello, strBuf(name), strBuf(room), strBuf(team), session));
    });
    sock.on('data', d => {
      c.buf = Buffer.concat([c.buf, d]);
      while (c.buf.length >= 4 && c.buf.length >= 4 + c.buf.readUInt32LE(0)) {
        const len = c.buf.readUInt32LE(0), f = { type: c.buf[4], body: Buffer.from(c.buf.subarray(5, 4 + len)) };
        c.buf = c.buf.subarray(4 + len);
        if (f.type === WELCOME) { c.id = f.body.readUInt16LE(0); c.names.set(c.id, name); resolve(c); continue; }
        if (f.type === JOIN) c.names.set(f.body.readUInt16LE(0), f.body.subarray(3, 3 + f.body[2]).toString());
        if (f.type === ERROR) { c.error = f.body.subarray(1).toString(); reject(new Error(`${name}: ${c.error}`)); }
        c.frames.push(f);
        c.waiters = c.waiters.filter(w => !w(f));
      }
    });
    sock.on('close', () => { c.closed = true; });
    sock.on('error', () => {});
    setTimeout(() => reject(new Error(`no WELCOME for ${name}`)), 3000);
  });
}
const send = (c, type, body = Buffer.alloc(0)) => c.sock.write(frame(type, body));
function sync(c) {
  const b = Buffer.alloc(4); b.writeUInt32LE(pings++);
  const done = new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error(`${c.name}: no PONG`)), 3000);
    c.waiters.push(f => (f.type === PONG && f.body.equals(b) ? (clearTimeout(timer), resolve(), true) : false));
  });
  send(c, PING, b);
  return done;
}
const syncAll = async (...cs) => { for (const c of cs) await sync(c); };
function quit(c) {
  if (c.closed) return Promise.resolve();
  return new Promise(r => { c.sock.once('close', r); c.sock.end(); });
}
// Normalized frames: sender IDs (and a pickup commit's collector) become player names, PONGs drop out.
function transcript(c) {
  return c.frames.filter(f => f.type !== PONG && f.type !== JOIN && f.type !== LEAVE).map(f => {
    if (FORWARDED.has(f.type)) return `${f.type.toString(16)} ${c.names.get(f.body.readUInt16LE(0))} ${f.body.subarray(2).toString('hex')}`;
    if (f.type === PICKUP && f.body[0] !== 3)
      return `33 ${f.body.subarray(0, -2).toString('hex')} from ${c.names.get(f.body.readUInt16LE(f.body.length - 2))}`;
    return `${f.type.toString(16)} ${f.body.toString('hex')}`;
  });
}

// ---- bodies (as in relay_parity_test.js)
function pose({ tick = 100, flags = 0x20, health = 24 } = {}) {
  const b = Buffer.alloc(36); b.writeUInt32LE(tick, 0); b.writeUInt16LE(health, 30); b[32] = 24; b[34] = flags;
  return b;
}
const scene = (stage, room, layer, entrance = 0) => Buffer.concat([strBuf(stage), Buffer.from([room, layer, entrance])]);
function pickup({ stage = 'F001r', room = 1, layer = 1, entrance = 5, placed = 5, params = (255 << 10) | 2, item = 2, seq = 1, token = 0n } = {}) {
  const t = Buffer.alloc(23);
  t.writeUInt16LE(placed, 0); t.writeUInt32LE(params >>> 0, 2); t.writeUInt16LE(item, 6); t.writeUInt32LE(seq >>> 0, 8);
  t.writeBigUInt64LE(BigInt(token), 12);
  return Buffer.concat([Buffer.from([0]), strBuf(stage), Buffer.from([room, layer, entrance]), t.subarray(0, 20)]);
}
const flag = (kind, index, value) => Buffer.from([kind, index & 0xff, index >> 8, value]);
const chest = (index, item) => { const b = Buffer.alloc(4); b.writeUInt16LE(index, 0); b.writeUInt16LE(item, 2); return b; };
const cookie = n => { const b = Buffer.alloc(4); b.writeUInt32LE(n); return b; };

async function startRelay(opts = {}) {
  const lines = [];
  const relay = createRelay({ udp: false, log: m => lines.push(m), ...opts });
  await new Promise(r => relay.server.listen(0, '127.0.0.1', r));
  return { relay, port: relay.server.address().port, lines };
}
async function stopRelay(r, clients = []) {
  for (const c of clients) c.sock.destroy();
  if (clients.length) await wait(50); // the relay sees the leaves (and flushes the emptied team) first
  await new Promise(done => r.relay.server.close(done));
}
// The same relay as a child process (the CLI path), so it can be killed without an exit flush.
function startChild(dir, intervalSec) {
  return new Promise((resolve, reject) => {
    const child = spawn(process.execPath, [RELAY, '--state-dir', dir, '--state-interval', String(intervalSec), '0'],
      { env: { ...process.env, HOST: '127.0.0.1' }, stdio: ['ignore', 'pipe', 'pipe'] });
    let out = '';
    child.stdout.on('data', d => {
      out += d;
      const m = /relay on tcp:\/\/127\.0\.0\.1:(\d+)/.exec(out);
      if (m) resolve({ child, port: Number(m[1]), out: () => out });
    });
    child.stderr.on('data', d => { out += d; });
    child.on('exit', code => reject(new Error(`relay exited ${code}: ${out}`)));
  });
}

// ---- the campaign: two players set flags (OR-merged), claim chests and pickups in two areas
async function campaign(port) {
  const a = await client(port, 'A'), b = await client(port, 'B');
  send(a, SCENE, scene('F001r', 1, 1, 5)); send(b, SCENE, scene('F001r', 1, 1, 2));
  send(a, POSE, pose()); send(b, POSE, pose());
  await syncAll(a, b);
  send(a, FLAG, flag(0, 100, 1)); send(b, FLAG, flag(0, 100, 2)); send(a, FLAG, flag(0, 100, 1)); // OR-merge: 3
  send(a, FLAG, flag(2, 5, 0x80)); send(b, FLAG, flag(1, 50, 3)); send(a, FLAG, flag(0, 35, 1));  // 35: never cached
  send(a, FLAG, flag(3, 0x1234, 0x41)); send(b, FLAG, flag(3, 0x1234, 0x10));
  send(a, CHEST, chest(2, 10)); send(b, CHEST, chest(9, 2)); send(b, CHEST, chest(2, 10)); send(a, CHEST, chest(4160 + 813, 94));
  send(a, PICKUP, pickup());
  await syncAll(a, b);
  send(a, SCENE, scene('F001r', 2, 1)); send(a, POSE, pose({ tick: 200 }));
  await sync(a);
  send(a, PICKUP, pickup({ room: 2, placed: 7, seq: 2 }));
  send(b, FLAG, flag(0, 101, 0xff));
  await syncAll(a, b);
  return [a, b];
}
// The late joiner C and its teammate D: WORLD_REQUEST, then a subset flag (no rebroadcast), new
// bits (the merged byte), and a pickup claim (its area epoch). Returns both transcripts.
async function lateJoiner(port) {
  const c = await client(port, 'C');
  send(c, SCENE, scene('F001r', 1, 1, 5)); send(c, POSE, pose());
  send(c, WORLD_REQUEST, cookie(9));
  await sync(c);
  send(c, POSE, pose()); // fresh (under 1 s) whatever the machine's speed, so D's join and replay show it
  await sync(c);
  const d = await client(port, 'D');
  send(d, SCENE, scene('F001r', 1, 1)); send(d, POSE, pose());
  await syncAll(c, d);
  send(c, FLAG, flag(0, 100, 1)); send(c, FLAG, flag(0, 100, 4)); send(c, FLAG, flag(2, 5, 0x80)); send(c, FLAG, flag(2, 5, 1));
  send(c, CHEST, chest(9, 2)); send(c, CHEST, chest(3, 4));
  send(c, PICKUP, pickup({ placed: 6, seq: 1 }));
  send(c, POSE, pose());
  await sync(c);
  send(d, WORLD_REQUEST, cookie(10));
  await syncAll(c, d);
  const t = { C: transcript(c), D: transcript(d) };
  assert.ok(t.C.includes('24 09000000') && t.D.includes('24 0a000000'), 'both replays finished');
  return { t, clients: [c, d] };
}

async function restartReplay() {
  // Baseline: one relay, never restarted, no state directory. Everyone leaves, then C and D come.
  const base = await startRelay();
  for (const x of await campaign(base.port)) await quit(x);
  await wait(50);
  const want = await lateJoiner(base.port);
  await stopRelay(base, want.clients);
  assert.ok(want.t.C.some(l => l.startsWith('20 sys 00640003')), 'baseline replays the merged flag');
  assert.ok(want.t.C.some(l => l.startsWith('23 sys 0200')), 'baseline replays chests');
  assert.ok(want.t.D.some(l => l.startsWith('20 C 00640007')), 'new bits rebroadcast as the merged byte');
  const epoch = want.t.C.find(l => l.startsWith('33 01'));
  assert.ok(epoch, 'C claim committed');

  // Clean restart: the team empties (flushed at once), the relay closes, a new one loads the file.
  const dir = freshDir();
  const one = await startRelay({ stateDir: dir });
  for (const x of await campaign(one.port)) await quit(x);
  await wait(50);
  await stopRelay(one);
  const two = await startRelay({ stateDir: dir });
  assert.strictEqual(two.relay.stats().teams, 0, 'nothing loaded before the team reappears');
  const got = await lateJoiner(two.port);
  await stopRelay(two, got.clients);
  assert.deepStrictEqual(got.t, want.t, 'clean restart: identical late-joiner frames');
  assert.ok(two.lines.some(l => l.startsWith('state: restored room "room" team "team"')), two.lines.join('\n'));
  console.log('ok  clean restart: late joiner replay, OR-merge and pickup epoch match a relay that never restarted');

  // Crash: the players are still connected when the relay is SIGKILLed after a debounced write.
  const crashDir = freshDir();
  const child = await startChild(crashDir, 0.2);
  const players = await campaign(child.port);
  const saved = path.join(crashDir, stateFileName('room', 'team'));
  // The debounced write (0.2 s) has the campaign's last flag: wait for it rather than for a fixed time.
  for (let i = 0; i < 100 && !(fs.existsSync(saved) && fs.readFileSync(saved, 'utf8').includes('[101,255]')); i++) await wait(50);
  child.child.removeAllListeners('exit');
  const killed = new Promise(r => child.child.once('exit', r));
  child.child.kill('SIGKILL');
  await killed;
  for (const x of players) x.sock.destroy();
  assert.deepStrictEqual(fs.readdirSync(crashDir), [stateFileName('room', 'team')], 'one file, no temp left behind');
  const three = await startRelay({ stateDir: crashDir });
  const crashed = await lateJoiner(three.port);
  await stopRelay(three, crashed.clients);
  assert.deepStrictEqual(crashed.t, want.t, 'crash restart: identical late-joiner frames');
  console.log('ok  SIGKILL mid-campaign after the debounced write: identical late-joiner frames');

  // SIGTERM (an update or reboot) mid-campaign, long before the 60 s interval: the exit flush saves it.
  const termDir = freshDir();
  const term = await startChild(termDir, 60);
  const playing = await campaign(term.port);
  assert.deepStrictEqual(fs.readdirSync(termDir), [], 'nothing written before the interval');
  term.child.removeAllListeners('exit');
  const exited = new Promise(r => term.child.once('exit', code => r(code)));
  term.child.kill('SIGTERM');
  assert.strictEqual(await exited, 0, term.out());
  for (const x of playing) x.sock.destroy();
  const four = await startRelay({ stateDir: termDir });
  const termed = await lateJoiner(four.port);
  await stopRelay(four, termed.clients);
  assert.deepStrictEqual(termed.t, want.t, 'SIGTERM restart: identical late-joiner frames');
  console.log('ok  SIGTERM mid-campaign: the exit flush saves it, identical late-joiner frames');
}

// A real file to tamper with: one flag, one chest, one pickup area with a receipt.
async function validFile(dir) {
  const r = await startRelay({ stateDir: dir });
  const a = await client(r.port, 'A');
  send(a, SCENE, scene('F001r', 1, 1)); send(a, POSE, pose());
  await sync(a);
  send(a, FLAG, flag(0, 100, 3)); send(a, CHEST, chest(2, 10)); send(a, PICKUP, pickup());
  await sync(a);
  r.relay.flushState();
  const file = path.join(dir, stateFileName('room', 'team'));
  const text = fs.readFileSync(file, 'utf8');
  await stopRelay(r, [a]);
  const saved = JSON.parse(text);
  assert.deepStrictEqual(Object.keys(saved), ['v', 'room', 'team', 'flags', 'chests', 'pickups']);
  assert.ok(!/pose|token|address|session/i.test(JSON.stringify(Object.keys(saved))), 'no poses, tokens or addresses');
  assert.strictEqual(saved.pickups.receipts.length, 1);
  return { file, text, saved };
}
async function replayOf(dir, opts = {}) {
  const r = await startRelay({ stateDir: dir, ...opts });
  const c = await client(r.port, 'C');
  send(c, SCENE, scene('F001r', 1, 1)); send(c, WORLD_REQUEST, cookie(5));
  await sync(c);
  const t = transcript(c), stats = r.relay.stats().state;
  await stopRelay(r, [c]);
  return { t, stats, lines: r.lines };
}

async function rejectsBadFiles() {
  const dir = freshDir();
  const { file, text, saved } = await validFile(dir);
  const good = await replayOf(dir);
  assert.ok(good.t.includes('20 sys 00640003') && good.t.includes('23 sys 02000a00'), good.t.join('\n'));
  assert.strictEqual(good.stats.loads, 1);
  const mutate = f => { const d = JSON.parse(text); f(d); return JSON.stringify(d); };
  const bad = file + '.bad', name = path.basename(file);
  // Whole-file problems: nothing loads, the file is moved to .bad (never overwritten), logged.
  const rejected = {
    'not JSON': '{"v":1,',
    truncated: text.slice(0, Math.floor(text.length / 2)),
    'empty file': '',
    'binary junk': '\u0000ÿ garbage',
    oversized: text + ' '.repeat(5000),
    'other room': mutate(d => { d.room = 'elsewhere'; }),
    'extra field': mutate(d => { d.poses = []; }),
    'version 2': mutate(d => { d.v = 2; }),
    'flags not a list': mutate(d => { d.flags = {}; }),
    'pickup serial negative': mutate(d => { d.pickups.serial = -1; }),
  };
  for (const [what, body] of Object.entries(rejected)) {
    fs.writeFileSync(file, body);
    const got = await replayOf(dir, { stateFileMax: text.length + 1000 });
    assert.deepStrictEqual(got.t, ['24 05000000'], `${what}: nothing replayed\n${got.t.join('\n')}`);
    assert.strictEqual(got.stats.rejected, 1, `${what}: counted as rejected`);
    assert.ok(got.lines.some(l => l.startsWith(`state: ignored ${name} for room "room" team "team"`) && l.endsWith(`moved to ${name}.bad`)),
      `${what}: logged\n${got.lines.join('\n')}`);
    assert.strictEqual(fs.readFileSync(bad, 'utf8'), body, `${what}: kept as .bad`);
    assert.ok(!fs.existsSync(file), `${what}: moved aside`);
    fs.unlinkSync(bad);
  }
  // Entry problems: only that entry is dropped (logged), the rest loads; the original is kept as .bad.
  const both = ['23 sys 02000a00', '20 sys 00640003', '24 05000000'], chestOnly = ['23 sys 02000a00', '24 05000000'];
  const flagOnly = ['20 sys 00640003', '24 05000000'];
  const dropped = {
    'flag never cached': [mutate(d => { d.flags.unshift([35, 1]); }), both],
    'flag value 0': [mutate(d => { d.flags[0][1] = 0; }), chestOnly],
    'flag value 256': [mutate(d => { d.flags[0][1] = 256; }), chestOnly],
    'flag fraction': [mutate(d => { d.flags[0][0] = 100.5; }), chestOnly],
    'flags out of order': [mutate(d => { d.flags = [[200, 1], [100, 1]]; }), ['23 sys 02000a00', '20 sys 00c80001', '24 05000000']],
    'duplicate flag': [mutate(d => { d.flags = [[100, 1], [100, 2]]; }), ['23 sys 02000a00', '20 sys 00640001', '24 05000000']],
    'flag kind 16': [mutate(d => { d.flags = [[16 << 16, 1]]; }), chestOnly],
    'flag as string': [mutate(d => { d.flags[0][0] = '100'; }), chestOnly],
    'flag not a pair': [mutate(d => { d.flags.unshift([1]); }), both],
    'chest wrong item': [mutate(d => { d.chests[0][1] = 11; }), flagOnly],
    'chest index 5388': [mutate(d => { d.chests = [[5388, 2]]; }), flagOnly],
    'pickup epoch past serial': [mutate(d => { d.pickups.areas[0][4] = d.pickups.serial + 1; }), both],
    'pickup bad stage': [mutate(d => { d.pickups.areas[0][1] = '../x'; }), both],
    'pickup bad token': [mutate(d => { d.pickups.receipts[0][9] = 'zz'; }), both],
    'pickup unknown area': [mutate(d => { d.pickups.receipts[0][1] = 9; }), both],
    'pickup invalid item': [mutate(d => { d.pickups.receipts[0][7] = 999; }), both],
  };
  for (const [what, [body, want]] of Object.entries(dropped)) {
    fs.writeFileSync(file, body);
    const got = await replayOf(dir);
    assert.deepStrictEqual(got.t, want, `${what}: the valid entries load\n${got.lines.join('\n')}`);
    assert.deepStrictEqual([got.stats.rejected, got.stats.loads], [0, 1], `${what}: loaded`);
    assert.ok(got.stats.dropped >= 1 && got.lines.some(l => l.startsWith('state: dropped ')), `${what}: logged\n${got.lines.join('\n')}`);
    assert.strictEqual(fs.readFileSync(bad, 'utf8'), body, `${what}: the original kept as .bad`);
    fs.unlinkSync(bad);
  }
  // The original saved form loads again, unchanged.
  fs.writeFileSync(file, text);
  const again = await replayOf(dir);
  assert.ok(again.t.includes('20 sys 00640003'));
  assert.strictEqual(again.stats.dropped, 0);
  assert.deepStrictEqual(JSON.parse(fs.readFileSync(file, 'utf8')).flags, saved.flags);
  assert.deepStrictEqual(fs.readdirSync(dir), [name], 'no .bad copy for a clean load');
  console.log(`ok  ${Object.keys(rejected).length} corrupt, truncated, oversized or foreign files moved to .bad with a log line; ` +
    `${Object.keys(dropped).length} invalid entries dropped alone`);
}

async function hostileNames() {
  const parent = path.join(scratch, 'hostile'), dir = path.join(parent, 'state');
  fs.mkdirSync(parent);
  const names = ['../../escape', '..', '.', '/etc/passwd', '..\\..\\x', 'C:\\Windows\\win.ini', 'a/b/c', 'CON', 'nul.txt',
    '%2e%2e%2f', 'x'.repeat(63), 'caf\u00e9 \u{1F600}', '   ', 'room'];
  const r = await startRelay({ stateDir: dir });
  let i = 0;
  for (const room of names) {
    const c = await client(r.port, `P${i}`, { room, team: names[names.length - 1 - i] });
    send(c, FLAG, flag(0, 100 + i, 1));
    await sync(c);
    await quit(c);
    i++;
  }
  await wait(50);
  await stopRelay(r);
  assert.deepStrictEqual(fs.readdirSync(parent), ['state'], 'nothing written beside the state directory');
  const files = fs.readdirSync(dir);
  assert.strictEqual(files.length, names.length);
  for (const f of files) assert.match(f, /^[0-9a-f]{64}\.json$/);
  // Each name maps back to its own progress after a restart.
  const again = await startRelay({ stateDir: dir });
  i = 0;
  for (const room of names) {
    const c = await client(again.port, `Q${i}`, { room, team: names[names.length - 1 - i] });
    send(c, WORLD_REQUEST, cookie(1));
    await sync(c);
    const flagLine = transcript(c).filter(l => l.startsWith('20 '));
    assert.deepStrictEqual(flagLine, [`20 sys 00${(100 + i).toString(16).padStart(2, '0')}0001`], JSON.stringify(room));
    c.sock.destroy();
    i++;
  }
  await stopRelay(again);
  console.log(`ok  ${names.length} hostile room/team names: hashed file names only, nothing outside the directory`);
}

async function debounce() {
  const dir = freshDir();
  const r = await startRelay({ stateDir: dir, stateIntervalMs: 300 });
  const writes = () => r.relay.stats().state.writes;
  const file = path.join(dir, stateFileName('room', 'team'));
  const a = await client(r.port, 'A');
  for (let i = 0; i < 20; i++) send(a, FLAG, flag(0, 100 + i, 1));
  await sync(a);
  assert.strictEqual(writes(), 0, 'nothing written before the interval');
  assert.ok(!fs.existsSync(file));
  await wait(450);
  assert.strictEqual(writes(), 1, 'twenty changes, one write');
  assert.strictEqual(JSON.parse(fs.readFileSync(file, 'utf8')).flags.length, 20);
  send(a, FLAG, flag(0, 150, 1));
  await sync(a);
  await wait(100);
  assert.strictEqual(writes(), 1, 'the next change waits for its interval');
  await wait(350);
  assert.strictEqual(writes(), 2);
  send(a, FLAG, flag(0, 150, 1)); // no new bits: not dirty
  await sync(a);
  await wait(400);
  assert.strictEqual(writes(), 2, 'an unchanged flag writes nothing');
  send(a, FLAG, flag(0, 151, 1));
  await sync(a);
  await quit(a);
  await wait(30);
  assert.strictEqual(writes(), 3, 'written at once when the team empties');
  assert.strictEqual(JSON.parse(fs.readFileSync(file, 'utf8')).flags.length, 22);
  // flushState (the CLI's exit path) writes pending teams now.
  const b = await client(r.port, 'B');
  send(b, FLAG, flag(0, 152, 1));
  await sync(b);
  r.relay.flushState();
  assert.strictEqual(writes(), 4, 'exit flush');
  await wait(400);
  assert.strictEqual(writes(), 4, 'the flushed timer does not fire again');
  // A failed write (here a directory in the way of the rename) is retried after the interval with no new change.
  fs.mkdirSync(path.join(dir, stateFileName('room', 'retry')));
  const t = await client(r.port, 'R', { team: 'retry' });
  send(t, FLAG, flag(0, 100, 1));
  await sync(t);
  await quit(t);
  await wait(30);
  assert.strictEqual(r.relay.stats().state.failures, 1, 'the flush on empty failed');
  assert.ok(r.lines.some(l => l.startsWith('state: could not save room "room" team "retry"')), r.lines.join('\n'));
  fs.rmdirSync(path.join(dir, stateFileName('room', 'retry')));
  await wait(450);
  assert.strictEqual(writes(), 5, 'retried after the interval');
  assert.ok(fs.statSync(path.join(dir, stateFileName('room', 'retry'))).isFile());
  fs.unlinkSync(path.join(dir, stateFileName('room', 'retry')));
  // A team that only looked (WORLD_REQUEST, scenes) never gets a file.
  const probe = await client(r.port, 'P', { room: 'probe' });
  send(probe, SCENE, scene('D100', 1, 0)); send(probe, WORLD_REQUEST, cookie(3));
  await sync(probe);
  await quit(probe);
  await wait(30);
  await stopRelay(r, [b]);
  assert.deepStrictEqual(fs.readdirSync(dir), [stateFileName('room', 'team')], 'a look-only team leaves no file');
  console.log('ok  debounce: one write per interval, none for unchanged flags, immediate on empty, exit flush, failed write retried');
}

async function expiryAndCaps() {
  const dir = freshDir();
  fs.mkdirSync(dir);
  const { text } = await validFile(dir);
  const file = path.join(dir, stateFileName('room', 'team'));
  const old = new Date(Date.now() - 40 * 86400000);
  fs.utimesSync(file, old, old);
  fs.writeFileSync(path.join(dir, 'notes.txt'), 'operator notes');
  fs.writeFileSync(path.join(dir, `${stateFileName('x', 'y')}.tmp-1-abcd`), 'half');
  const kept = await replayOf(dir, { stateDays: 0 }); // 0: never expire
  assert.ok(kept.t.includes('20 sys 00640003'));
  fs.writeFileSync(file, text); fs.utimesSync(file, old, old);
  const gone = await replayOf(dir, { stateDays: 30 });
  assert.deepStrictEqual(gone.t, ['24 05000000'], 'a file unused for 40 days is expired');
  assert.strictEqual(gone.stats.expired, 1);
  assert.deepStrictEqual(fs.readdirSync(dir).sort(), ['notes.txt'], 'expired at startup; stale temp removed; foreign file kept');

  // File cap 3: five teams save in turn; the two oldest go, a team in memory never does.
  const capDir = freshDir();
  const r = await startRelay({ stateDir: capDir, stateMaxFiles: 3 });
  for (let i = 0; i < 5; i++) {
    const c = await client(r.port, `T${i}`, { team: `t${i}` });
    send(c, FLAG, flag(0, 100, 1));
    await sync(c);
    await quit(c);
    await wait(20);
  }
  assert.deepStrictEqual(fs.readdirSync(capDir).sort(), ['t2', 't3', 't4'].map(t => stateFileName('room', t)).sort());
  assert.strictEqual(r.relay.stats().state.evicted, 2);
  await stopRelay(r);
  // The same with the wall clock stepped back a minute after two saves (a WSL2 host did ~1 s):
  // the cap still drops the two oldest saves, not the ones written after the step.
  const stepDir = freshDir();
  const s = await startRelay({ stateDir: stepDir, stateMaxFiles: 3 });
  const realNow = Date.now;
  try {
    for (let i = 0; i < 5; i++) {
      if (i === 2) { const base = realNow(); Date.now = () => realNow() - base + base - 60000; }
      const c = await client(s.port, `S${i}`, { team: `t${i}` });
      send(c, FLAG, flag(0, 100, 1));
      await sync(c);
      await quit(c);
      await wait(20);
    }
  } finally { Date.now = realNow; }
  assert.deepStrictEqual(fs.readdirSync(stepDir).sort(), ['t2', 't3', 't4'].map(t => stateFileName('room', t)).sort(),
    'a wall-clock step back does not reorder the cap');
  await stopRelay(s);
  // Byte cap: a cap smaller than two files keeps only the newest.
  const byteDir = freshDir();
  const b = await startRelay({ stateDir: byteDir, stateMaxBytes: 150 });
  for (let i = 0; i < 3; i++) {
    const c = await client(b.port, `B${i}`, { team: `b${i}` });
    send(c, FLAG, flag(0, 100, 1));
    await sync(c);
    await quit(c);
    await wait(20);
  }
  assert.deepStrictEqual(fs.readdirSync(byteDir), [stateFileName('room', 'b2')]);
  await stopRelay(b);
  console.log('ok  expiry after N days (0 keeps), stale temp files removed, file and byte caps drop the oldest');
}

// A team evicted from the idle set while its failed write waits for a retry must not be written
// again from its (now deleted) memory: that replaced the good file with an empty state.
async function evictedRetry() {
  const dir = freshDir();
  const r = await startRelay({ stateDir: dir, stateIntervalMs: 1500, maxPerIp: 0, maxConnections: 0 });
  const file = path.join(dir, stateFileName('room', 'victim'));
  const a = await client(r.port, 'A', { team: 'victim' });
  send(a, FLAG, flag(0, 100, 1));
  await sync(a);
  await quit(a);
  await wait(30);
  const good = fs.readFileSync(file, 'utf8');
  assert.strictEqual(JSON.parse(good).flags.length, 1);
  const stay = await client(r.port, 'S', { team: 'stay' }); // the room outlives the victim team
  const v = await client(r.port, 'V', { team: 'victim' });
  send(v, FLAG, flag(0, 101, 1));
  await sync(v);
  fs.unlinkSync(file); fs.mkdirSync(file); // every write fails from here (a directory in the way)
  await quit(v);
  await wait(30);
  assert.ok(r.relay.stats().state.failures >= 1, 'the flush on empty failed');
  const others = await Promise.all(Array.from({ length: 64 }, (_, i) => client(r.port, `O${i}`, { team: `other${i}` })));
  for (const o of others) send(o, FLAG, flag(0, 100, 1));
  await syncAll(...others);
  await Promise.all(others.map(quit));
  // 65 idle teams: the victim is evicted from memory
  for (let i = 0; i < 100 && !r.lines.some(l => l.includes('team "victim" left memory')); i++) await wait(20);
  assert.ok(r.lines.some(l => l.includes('team "victim" left memory')), 'the victim team was evicted with its retry pending');
  fs.rmdirSync(file); fs.writeFileSync(file, good); // the disk recovers with the last good state
  await wait(1700); // past the retry interval
  assert.strictEqual(fs.readFileSync(file, 'utf8'), good, 'an evicted team must not overwrite its saved progress');
  await stopRelay(r, [stay]);
  console.log('ok  an evicted team with a pending retry keeps its saved file');
}

// A catalogue update can make one saved entry invalid (a flag id now reserved, a chest index whose
// reward changed). Only that entry is dropped, with a log line; the rest of the team's progress
// loads, and the original file is kept as a .bad copy before anything overwrites it.
async function catalogueDrift() {
  const dir = freshDir();
  const { file, text } = await validFile(dir);
  const d = JSON.parse(text);
  d.flags = [[35, 1], [100, 3]];          // 35: a story flag the relay no longer caches
  d.chests = [[2, 11], [9, 2]];           // chest 2's reward is now item 10, not 11
  const drifted = JSON.stringify(d);
  fs.writeFileSync(file, drifted);
  const r = await startRelay({ stateDir: dir });
  const c = await client(r.port, 'C');
  send(c, WORLD_REQUEST, cookie(5)); // look only: the cleaned state is saved all the same
  await sync(c);
  const t = transcript(c);
  await stopRelay(r, [c]);
  assert.ok(t.includes('20 sys 00640003'), `the valid flag survives\n${t.join('\n')}`);
  assert.ok(t.includes('23 sys 09000200'), `the valid chest survives\n${t.join('\n')}`);
  assert.ok(!t.some(l => l.startsWith('20 sys 002300') || l.startsWith('23 sys 0200')), 'invalid entries dropped');
  assert.ok(r.lines.some(l => l.startsWith('state: dropped flag [35,1]')), r.lines.join('\n'));
  assert.ok(r.lines.some(l => l.startsWith('state: dropped chest [2,11]')), r.lines.join('\n'));
  assert.strictEqual(fs.readFileSync(file + '.bad', 'utf8'), drifted, 'the original is kept as .bad');
  const now = JSON.parse(fs.readFileSync(file, 'utf8'));
  assert.deepStrictEqual([now.flags, now.chests], [[[100, 3]], [[9, 2]]], 'the next save keeps the valid entries');
  const next = await replayOf(dir);
  assert.ok(next.t.includes('20 sys 00640003') && next.stats.dropped === 0, 'the cleaned file loads without drops');
  assert.ok(!fs.existsSync(file + '.bad.2'), 'no second .bad copy');
  console.log('ok  catalogue drift: one invalid flag or chest is dropped with a log line, the rest loads, a .bad copy is kept');
}

// A file the relay cannot decode at all is moved aside (never overwritten by the team's next save);
// a second failure keeps the first .bad and adds .bad.2.
async function badFileKept() {
  const dir = freshDir();
  const { file, text } = await validFile(dir);
  for (const [n, body] of [[1, '{"v":1,'], [2, text.slice(0, 40)]]) {
    fs.writeFileSync(file, body);
    const r = await startRelay({ stateDir: dir });
    const a = await client(r.port, 'A');
    send(a, FLAG, flag(0, 120 + n, 1));
    await sync(a);
    await stopRelay(r, [a]);
    assert.strictEqual(fs.readFileSync(file + (n === 1 ? '.bad' : '.bad.2'), 'utf8'), body, `failure ${n} kept`);
    assert.ok(r.lines.some(l => l.includes(`moved to ${path.basename(file)}${n === 1 ? '.bad' : '.bad.2'}`)), r.lines.join('\n'));
    assert.deepStrictEqual(JSON.parse(fs.readFileSync(file, 'utf8')).flags, [[120 + n, 1]], 'the team saves afresh beside it');
  }
  assert.strictEqual(fs.readFileSync(file + '.bad', 'utf8'), '{"v":1,', 'the first .bad is never replaced');
  console.log('ok  an undecodable file is moved to .bad (then .bad.2), never overwritten');
}

// Team and room names group byte-exact like sst_host.c (strcmp): two different invalid UTF-8 names
// are two teams with their own progress and state file. A file saved under the old lossy key is
// still picked up (copied, never renamed).
async function byteExactTeams() {
  const dir = freshDir();
  const r = await startRelay({ stateDir: dir });
  const ff = Buffer.from([0xff]), fe = Buffer.from([0xfe]);
  const a = await client(r.port, 'A', { team: ff }), b = await client(r.port, 'B', { team: fe });
  send(a, FLAG, flag(0, 100, 1));
  await syncAll(a, b);
  send(b, WORLD_REQUEST, cookie(3));
  await sync(b);
  assert.deepStrictEqual(transcript(b).filter(l => l.startsWith('20 ')), [], 'team fe never sees team ff progress');
  await quit(a); await quit(b);
  await wait(50);
  await stopRelay(r);
  assert.strictEqual(fs.readdirSync(dir).length, 1, 'one file: only team ff has progress');
  // After a restart each raw-named team gets back only its own progress.
  const ffAgain = await replayOfTeam(dir, ff), feAgain = await replayOfTeam(dir, fe);
  assert.deepStrictEqual(ffAgain.t.filter(l => l.startsWith('20 ')), ['20 sys 00640001'], ffAgain.lines.join('\n'));
  assert.deepStrictEqual(feAgain.t.filter(l => l.startsWith('20 ')), [], feAgain.lines.join('\n'));
  // Valid UTF-8 names keep their file names (the pre-fix hash).
  assert.strictEqual(stateFileName('room', 'team'), '7e89288b787930d5cddf1df7fdf5669034074acc18fa917c8e98afa64f62c342.json');
  assert.strictEqual(stateFileName('room', 'café'), stateFileName('room', Buffer.from('café')));
  // Legacy: a file saved before this fix under the lossy "�" key is adopted by a raw-byte team.
  const legacyDir = freshDir();
  const { file: legacy, text } = await validFile(legacyDir);
  const old = JSON.parse(text); old.team = '�';
  const legacyName = stateFileName('room', '�');
  fs.renameSync(legacy, path.join(legacyDir, legacyName));
  fs.writeFileSync(path.join(legacyDir, legacyName), JSON.stringify(old));
  const g = await replayOfTeam(legacyDir, ff);
  assert.ok(g.t.includes('20 sys 00640003'), `legacy file adopted\n${g.t.join('\n')}\n${g.lines.join('\n')}`);
  // Once the adopter has its own byte-exact file, the legacy file is retired (kept as .legacy).
  assert.ok(fs.existsSync(path.join(legacyDir, stateFileName('room', ff))), 'the adopter writes its own file');
  assert.ok(!fs.existsSync(path.join(legacyDir, legacyName)), 'the legacy file is retired');
  assert.strictEqual(JSON.parse(fs.readFileSync(path.join(legacyDir, legacyName + '.legacy'), 'utf8')).team, '\ufffd', 'kept as .legacy');
  const feLegacy = await replayOfTeam(legacyDir, fe);
  assert.deepStrictEqual(feLegacy.t.filter(l => l.startsWith('20 ')), [], 'a second raw team finds nothing to adopt');
  // Same relay, back to back, long save interval: the adopter saves at once, so a second raw team
  // joining right after still finds nothing.
  const liveDir = freshDir();
  const { file: liveFile } = await validFile(liveDir);
  fs.renameSync(liveFile, path.join(liveDir, legacyName));
  fs.writeFileSync(path.join(liveDir, legacyName), JSON.stringify(old));
  const lr = await startRelay({ stateDir: liveDir, stateIntervalMs: 60000 });
  const la = await client(lr.port, 'A', { team: ff });
  await sync(la);
  assert.ok(!fs.existsSync(path.join(liveDir, legacyName)), 'retired as soon as the adopter joins');
  const lb = await client(lr.port, 'B', { team: fe });
  send(lb, WORLD_REQUEST, cookie(5));
  await sync(lb);
  assert.deepStrictEqual(transcript(lb).filter(l => l.startsWith('20 ')), [], 'fe on the same relay adopts nothing');
  await stopRelay(lr, [la, lb]);
  console.log('ok  byte-exact team keys: invalid UTF-8 names never share progress; legacy files load once, then retire');
}

// A valid team whose name literally holds U+FFFD has the file name an invalid name had before
// byte-exact keys. An invalid-byte team never reads it (rooms likewise), and it is never moved aside.
async function legacyNeverForeign() {
  const ff = Buffer.from([0xff]);
  for (const [label, valid, invalid] of [['team', { team: '\ufffd' }, { team: ff }], ['room', { room: '\ufffd' }, { room: ff }]]) {
    const dir = freshDir();
    const r = await startRelay({ stateDir: dir });
    const a = await client(r.port, 'A', valid);
    send(a, FLAG, flag(0, 100, 1));
    await sync(a);
    await stopRelay(r, [a]);
    const name = stateFileName(valid.room || 'room', valid.team || 'team');
    const before = fs.readFileSync(path.join(dir, name), 'utf8');
    const g = await replayOfTeam(dir, invalid.team || 'team', invalid.room);
    assert.deepStrictEqual(g.t.filter(l => l.startsWith('20 ')), [], `${label}: the raw name never reads the valid file\n${g.lines.join('\n')}`);
    assert.strictEqual(fs.readFileSync(path.join(dir, name), 'utf8'), before, `${label}: the valid file is untouched`);
    assert.deepStrictEqual(fs.readdirSync(dir).filter(n => /\.(bad|legacy)/.test(n)), [], `${label}: no .bad or .legacy copies`);
    const back = await replayOfTeam(dir, valid.team || 'team', valid.room);
    assert.ok(back.t.includes('20 sys 00640001'), `${label}: the valid team keeps its progress`);
  }
  console.log('ok  a raw-byte team or room never adopts the file of a valid name holding U+FFFD');
}

// .bad copies are capped per file: the three newest are kept, numbers keep rising.
async function badCopiesCapped() {
  const dir = freshDir();
  const { file } = await validFile(dir);
  for (let n = 1; n <= 5; n++) {
    fs.writeFileSync(file, `{"v":${n},`);
    const r = await startRelay({ stateDir: dir });
    const a = await client(r.port, 'A');
    send(a, FLAG, flag(0, 120 + n, 1));
    await sync(a);
    await stopRelay(r, [a]);
  }
  const bad = fs.readdirSync(dir).filter(n => n.includes('.bad')).sort();
  const base = path.basename(file);
  assert.deepStrictEqual(bad, [`${base}.bad.3`, `${base}.bad.4`, `${base}.bad.5`], bad.join(' '));
  assert.strictEqual(fs.readFileSync(file + '.bad.5', 'utf8'), '{"v":5,', 'the newest copy is kept');
  console.log('ok  .bad copies are capped at the three newest per file');
}
async function replayOfTeam(dir, team, room = 'room') {
  const r = await startRelay({ stateDir: dir });
  const c = await client(r.port, 'C', { team, room });
  send(c, SCENE, scene('F001r', 1, 1)); send(c, WORLD_REQUEST, cookie(5));
  await sync(c);
  const t = transcript(c);
  await stopRelay(r, [c]);
  return { t, lines: r.lines };
}

// Live FLAG forwards are paced like the replay: a teammate that is not reading (its send queue held
// at half of TX_MAX by a WORLD_REQUEST replay) is not released when the other teammate re-announces
// thousands of flags after a relay restart; the merged values arrive once it reads again.
async function pacedFlagForwards() {
  const r = await startRelay();
  const a = await client(r.port, 'A');
  const N = 8000, M = 12000;
  for (let i = 0; i < N; i++) send(a, FLAG, flag(3, i, 1 + (i % 200)));
  await sync(a);
  const b = await client(r.port, 'B');
  await sync(b);
  const side = r.relay.rooms.get('room').players.get(b.id).sock;
  side.cork(); // B stops reading: everything sent to it stays in the relay's send queue
  send(b, WORLD_REQUEST, cookie(7));
  await wait(100);
  assert.ok(side.writableLength >= 64 * 1024 && side.writableLength < 128 * 1024, `replay paced at half: ${side.writableLength}`);
  for (let i = 0; i < M; i++) send(a, FLAG, flag(4, i, 1));
  send(a, FLAG, flag(3, 5, 0x80)); // new bits on a key the replay has already sent
  await sync(a);
  assert.ok(!side.writableEnded, `B was released: ${side.writableLength} bytes queued`);
  side.uncork();
  for (let i = 0; i < 200 && !b.frames.some(f => f.type === WORLD_DONE); i++) await wait(20);
  await sync(b);
  const got = new Map();
  for (const f of b.frames) if (f.type === FLAG) got.set(f.body[2] << 16 | f.body[3] | f.body[4] << 8, f.body[5]);
  assert.strictEqual(got.size, N + M, `every key arrives (${got.size})`);
  assert.strictEqual(got.get(3 << 16 | 5), 6 | 0x80, 'the merged value');
  assert.ok(!b.closed);
  await stopRelay(r, [a, b]);
  console.log(`ok  ${M} live FLAG forwards to a stalled reader mid-replay are deferred and merged, not overflowed`);
}

function cli() {
  const { parseArgs } = require(RELAY);
  let a = parseArgs(['--state-dir', '/x', '--state-interval=2.5', '--state-days', '7'], { SST_RELAY_STATE_MAX_MB: '64' });
  assert.deepStrictEqual([a.error, a.stateDir, a.limits],
    [null, '/x', { stateDays: 7, stateIntervalMs: 2500, stateMaxBytes: 64 * 1024 * 1024 }]);
  a = parseArgs([], { SST_RELAY_STATE_DIR: '/env', SST_RELAY_STATE_MAX_FILES: '0' });
  assert.deepStrictEqual([a.stateDir, a.limits], ['/env', { stateMaxFiles: 0 }]);
  assert.strictEqual(parseArgs([], {}).stateDir, null, 'off by default');
  for (const args of [['--state-dir'], ['--state-dir='], ['--state-days', '1.5'], ['--state-max-mb', '-1']])
    assert.ok(parseArgs(args, {}).error, JSON.stringify(args));
  // Off by default: no directory, no store.
  assert.strictEqual(createRelay({ udp: false }).stats().state, null);
  console.log('ok  CLI flags and environment; persistence off by default');
}

(async () => {
  cli();
  await restartReplay();
  await rejectsBadFiles();
  await hostileNames();
  await debounce();
  await evictedRetry();
  await expiryAndCaps();
  await catalogueDrift();
  await badFileKept();
  await byteExactTeams();
  await legacyNeverForeign();
  await badCopiesCapped();
  await pacedFlagForwards();
  fs.rmSync(scratch, { recursive: true, force: true });
  console.log('relay_state_test: ok');
  process.exit(0);
})().catch(e => { console.error(e); console.error(`scratch kept: ${scratch}`); process.exit(1); });
