// Skyward Sword Together relay. Protocol: docs/protocol.md. No dependencies (Node >= 18).
'use strict';
const net = require('node:net');
const dgram = require('node:dgram');
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');

const PROTO = 47; // keep equal to SST_PROTO in client/src/sst_net.h
const trialRewards = new Map([[206,68],[207,138],[208,20],[209,180]]);
const walletGifts = new Map([[360,111]]);
const batreauxRewards = new Map([[902,108],[903,94],[904,109],[905,33],[906,110],[907,33]]);
const pouchItems = new Set([70,100,101,102,103,104,114,116,117,118,119,120,121,122,123,124,125,126,128,129,130,131,132,133,134,135,136,153]);
const shieldRewards = new Map(Array.from({length:10},(_,i)=>[1209+i,116+i]));
const ammoRewards = new Map(Array.from({length:9},(_,i)=>[1219+i,128+i]));
const pouchGifts = new Map([[35,153],[814,114]]);
const shopRewards = new Map([[813,94],[814,114],[1202,113],[1203,113],[1204,113],[1205,199],[1206,199],[1207,199],[1208,70]]);
const questFlags = new Set([326,373,383,384,387,394,398,472,477,482,553,561,575,636,639]);
const questReserved = new Set([35,326,360,361,373,382,383,384,386,387,394,395,398,472,473,477,478,481,482,547,548,549,550,551,552,553,554,555,556,557,558,559,560,561,575,635,636,639,663,664,771,707,708,813,814]);
const crystalReceipts = new Set([934,935,936,938,940,941,942,943,944,945,946,947,3620,3636,3639]);
const rewardCatalogue = new Map(require('./reward-catalogue.json'));
const containerScenes = new Set([...rewardCatalogue.keys()].filter(i => i >= 832));
const keyPieces = new Set([1352, 1353, 1354, 1356, 1408]);
const heartPickups = new Set([993, 1028, 1446, 1576, 2343]);
// sst_chest_known_item for container identities (< 4160): the exact reviewed reward, or undefined.
const knownContainerItem = i => rewardCatalogue.get(i) ?? batreauxRewards.get(i) ??
  (keyPieces.has(i) ? 28 : heartPickups.has(i) ? 94 : crystalReceipts.has(i) ? 48 : undefined);
const MAX_FRAME = 65536; // the built-in host refuses client frames over 512 bytes; the relay keeps its limit
const TX_MAX = 128 * 1024; // sst_host.c TX_MAX: per-connection send queue bound
// sst_host.h SST_COOP_PLAYERS: one co-op team holds at most four players (the room worker's
// host plus max_guests 3). A room may hold several teams, so the relay counts per room+team.
const COOP_PLAYERS = 4;
const IDLE_TEAMS = 64; // team states kept after their last player leaves (see createRelay teamIdle)
// Monotonic milliseconds (like sst_now_ms in the C host): a wall-clock step on the relay machine
// must not keep an old pose fresh or a stale enemy-motion incumbent elected.
const wallStart = Date.now(), monoStart = performance.now();
const nowMs = () => wallStart + Math.floor(performance.now() - monoStart);
const T = {
  HELLO: 0x01, WELCOME: 0x02, PLAYER_JOIN: 0x03, PLAYER_LEAVE: 0x04, ERROR: 0x05, PING: 0x06, PONG: 0x07,
  SCENE: 0x10, POSE: 0x11, SKEL: 0x12, FLAG: 0x20, WORLD_REQUEST: 0x21, RESYNC: 0x22, CHEST: 0x23, WORLD_DONE: 0x24, ENEMY: 0x30, MOTION: 0x31,
  PROP: 0x32, PICKUP: 0x33, PROPS_ALL: 0x34, ANIM: 0x35, PROP_EVENT: 0x36,
};
// sst_host.c fail() reasons: the peer gets ERROR(reason), then the connection closes.
const FATAL = { [T.SCENE]: 'Invalid scene', [T.POSE]: 'Invalid pose', [T.FLAG]: 'Invalid shared flag',
  [T.WORLD_REQUEST]: 'Invalid world request', [T.CHEST]: 'Invalid chest reward', [T.RESYNC]: 'Invalid resync request',
  [T.ENEMY]: 'Invalid enemy event', [T.MOTION]: 'Invalid enemy movement', [T.PING]: 'Invalid ping',
  [T.PICKUP]: 'Invalid pickup request', [T.HELLO]: 'Invalid join request' };
class Fatal extends Error {}
const regularEnemies = new Set([
  0x14f, 0x156, 0x158, 0x15a, 0x15c, 0x15f, 0x162, 0x163, 0x164, 0x166,
  0x169, 0x16a, 0x16d, 0x16e, 0x170, 0x173, 0x174, 0x175, 0x176, 0x177,
  0x178, 0x179, 0x17a, 0x17b, 0x17c, 0x17e, 0x17f, 0x180, 0x181, 0x182, 0x184,
  0x185, 0x186, 0x187, 0x188, 0x18a, 0x18b, 0x18c, 0x18e, 0x190,
]);
function sameArea(a, b) { return a.stage === b.stage && a.room === b.room && a.layer === b.layer; }
function motionEligible(p) {
  return p.pose?.length === 36 && nowMs() - p.poseTime <= 1500 &&
    (p.pose[34] & 0xe0) === 0x20 && p.pose.readUInt16LE(30) > 0;
}
// Mirrors sst_host.c motion_owner + sst_motion_pick_owner_sticky: the peer whose MOTION was relayed
// most recently in this area (within 1000 ms) keeps ownership while eligible; otherwise lowest ID.
const MOTION_INCUMBENT_MS = 1000;
function motionOwner(p, area, peers) {
  const now = nowMs();
  const eligible = [p, ...peers].filter(o => o.team === p.team && o.scene && sameArea(o.scene, area) && motionEligible(o));
  const incumbent = eligible.filter(o => o.motionAt && now - o.motionAt <= MOTION_INCUMBENT_MS)
    .sort((a, b) => b.motionAt - a.motionAt)[0];
  if (incumbent) return incumbent.id;
  return eligible.reduce((m, o) => (m === 0 || o.id < m ? o.id : m), 0);
}

const bossStage = s => s[0] === 'B' || s === 'F403' || s === 'F406';
// Mirrors sst_enemy_anim.c stage_ok: 1..7 identifier bytes, D/F prefix, no boss arenas.
function animStageOk(s) { return /^[DF][A-Za-z0-9_]{0,6}$/.test(s) && !bossStage(s); }

// ---- optional carried objects 0x32/0x34 and lifecycle 0x36: a port of client/src/sst_props.c
// (codec, validation, host arbitration) and the sst_host.c gates. Malformed or ineligible frames
// are ignored here, never fatal (the built-in host closes on a malformed 0x32/0x34).
const PROP = { PROFILE: 0x1f0, BIG: 0x1f1, BARREL: 0x209, FRESH_MS: 1500, WIRE_MAX: 110, EVENT_WIRE_MAX: 122,
  CONTEST_MS: 250, REVOKE_MS: 250, HOLDS: 128, CARRY: 1, PLACE: 2, THROW: 3, BREAK: 4, DROP: 5, REVOKE: 6 };
const f32 = Math.fround;
function propStageLength(s) { return /^[A-Za-z0-9_]{1,7}$/.test(s) ? s.length : 0; }
function propProfileAllowed(profile, params) {
  if (profile === PROP.PROFILE || profile === PROP.BIG) return true;
  const type = params & 15;
  return profile === PROP.BARREL && (type === 0 || type === 15) && ((params >>> 6) & 3) >= 2;
}
function propKeyEqual(a, b) {
  return a.placed === b.placed && a.profile === b.profile && a.params === b.params && a.room === b.room && a.layer === b.layer;
}
const propBounded = v => Number.isFinite(v) && Math.abs(v) <= 1000000;
// shape_valid with single-precision intermediates, exactly as the C host computes them.
function propShapeValid(p, reach) {
  if (!propStageLength(p.scene.stage) || !propProfileAllowed(p.key.profile, p.key.params) || p.key.placed === 0xffff ||
    p.key.layer !== p.scene.layer || (p.key.room !== p.scene.room && p.key.room !== 0xff)) return false;
  const m = p.matrix;
  let source = 0, matrix = 0;
  for (let i = 0; i < 3; i++) {
    if (!propBounded(p.origin[i]) || !propBounded(p.pos[i]) || !propBounded(m[i * 4 + 3])) return false;
    let d = f32(p.pos[i] - p.origin[i]); source = f32(source + f32(d * d));
    d = f32(p.pos[i] - m[i * 4 + 3]); matrix = f32(matrix + f32(d * d));
    let norm = 0;
    for (let j = 0; j < 3; j++) {
      const v = m[i * 4 + j];
      if (!Number.isFinite(v)) return false;
      norm = f32(norm + f32(v * v));
    }
    if (!Number.isFinite(norm) || Math.abs(f32(norm - 1)) > f32(0.05)) return false;
    for (let j = 0; j < i; j++) {
      let dot = 0;
      for (let k = 0; k < 3; k++) dot = f32(dot + f32(m[i * 4 + k] * m[j * 4 + k]));
      if (Math.abs(dot) > f32(0.05)) return false;
    }
  }
  const det = f32(f32(f32(m[0] * f32(f32(m[5] * m[10]) - f32(m[6] * m[9]))) -
    f32(m[1] * f32(f32(m[4] * m[10]) - f32(m[6] * m[8])))) + f32(m[2] * f32(f32(m[4] * m[9]) - f32(m[5] * m[8]))));
  return Number.isFinite(det) && Math.abs(f32(det - 1)) <= f32(0.1) && matrix <= 128 * 128 &&
    (reach < 0 || source <= reach * reach);
}
function propValid(p) { // sst_prop_valid: legacy CARRY/PLACE
  return (p.phase === PROP.CARRY || p.phase === PROP.PLACE) && propShapeValid(p, p.phase === PROP.CARRY ? 512 : -1);
}
function propEventValid(p) { // sst_prop_event_valid: THROW/BREAK/DROP/REVOKE plus host PLACE
  if (![PROP.THROW, PROP.BREAK, PROP.DROP, PROP.REVOKE, PROP.PLACE].includes(p.phase) ||
    !propProfileAllowed(p.key.profile, p.key.params) ||
    (p.phase !== PROP.THROW && p.velocity.some(v => v !== 0)) ||
    (p.phase !== PROP.REVOKE && p.holder) || (p.phase === PROP.REVOKE && !p.holder)) return false;
  if (p.phase === PROP.THROW) {
    let speed = 0;
    for (const v of p.velocity) { if (!Number.isFinite(v)) return false; speed = f32(speed + f32(v * v)); }
    if (!Number.isFinite(speed) || speed > 3000 * 3000) return false;
    return propShapeValid(p, 3000);
  }
  return propShapeValid(p, -1);
}
// Decodes a 0x32/0x34 body (event=false) or a 0x36 body (event=true); null when invalid.
// `base` keeps the 103+n byte common body so host-originated REVOKE/snapshots re-encode exactly.
function propDecode(b, event) {
  if (b.length < 104 || b.length > (event ? PROP.EVENT_WIRE_MAX : PROP.WIRE_MAX)) return null;
  const n = b[0];
  if (!n || n > 7 || b.length < 103 + n) return null;
  for (let i = 1; i <= n; i++) if (!b[i]) return null;
  const o = 1 + n, phase = b[o + 17];
  const tail = event ? (phase === PROP.THROW ? 12 : phase === PROP.REVOKE ? 2 : 0) : 0;
  if (b.length !== 103 + n + tail) return null;
  const p = {
    scene: { stage: b.toString('latin1', 1, o), room: b[o], layer: b[o + 1] },
    key: { placed: b.readUInt16LE(o + 3), profile: b.readUInt16LE(o + 5), params: b.readUInt32LE(o + 7), room: b[o + 11], layer: b[o + 12] },
    sequence: b.readUInt32LE(o + 13), phase, poseTick: b.readUInt32LE(o + 18),
    origin: [0, 1, 2].map(i => b.readFloatLE(o + 22 + 4 * i)),
    matrix: Array.from({ length: 12 }, (_, i) => b.readFloatLE(o + 36 + 4 * i)),
    pos: [0, 1, 2].map(i => b.readFloatLE(o + 84 + 4 * i)),
    velocity: [0, 0, 0], holder: 0, base: Buffer.from(b.subarray(0, 103 + n)),
  };
  if (tail === 12) p.velocity = [0, 1, 2].map(i => b.readFloatLE(103 + n + 4 * i));
  if (tail === 2) p.holder = b.readUInt16LE(103 + n);
  return (event ? propEventValid(p) : propValid(p)) ? p : null;
}
// sst_prop_event_encode of a host-originated event: common body with the phase patched;
// REVOKE appends the winning holder. These phases never carry a velocity tail.
function propEventBody(p, phase, holder = 0) {
  const b = Buffer.from(p.base);
  b[b[0] + 18] = phase;
  return phase === PROP.REVOKE ? Buffer.concat([b, u16(holder)]) : b;
}
function propArea(scene) { // normal_area: entrance and invalid stages are not area identity
  return propStageLength(scene.stage) ? { stage: scene.stage, room: scene.room, layer: scene.layer } : { stage: '', room: 0, layer: 0 };
}
const propFresh = (at, now) => now >= at && now - at <= PROP.FRESH_MS;
const propHeld = phase => phase === PROP.CARRY || phase === PROP.THROW;
// Host arbitration (sst_prop_arbiter_*): one holder per team/area/key in a fixed 128-slot table,
// first free slot reused, fail-open when full. Slot order is the snapshot order.
function createPropArbiter() {
  const holds = Array.from({ length: PROP.HOLDS }, () => ({ used: false }));
  const clear = h => { for (const k of Object.keys(h)) delete h[k]; h.used = false; };
  function find(team, area, key) {
    let empty = null;
    for (const h of holds) {
      if (!h.used) { if (!empty) empty = h; continue; }
      if (h.team === team && sameArea(h.scene, area) && propKeyEqual(h.key, key)) return { h, empty };
    }
    return { h: null, empty };
  }
  function fill(h, team, area, key) {
    clear(h);
    Object.assign(h, { used: true, broken: false, hasSettled: false, team, scene: area, key, holder: 0, revoked: 0, placer: 0,
      acquiredMs: 0, lastMs: 0, revokedMs: 0, last: null, settled: null });
    return h;
  }
  function arbitrate(team, from, p, now) {
    const v = { forward: false, revokeTo: 0, revoke: null };
    if (!from || p.phase === PROP.REVOKE) return v;
    const area = propArea(p.scene);
    let { h, empty } = find(team, area, p.key);
    if (h && h.broken) return v; // destroyed: drop duplicates and stale streams
    const active = !!(h && h.holder && propFresh(h.lastMs, now));
    if (propHeld(p.phase)) {
      if (active && h.holder !== from) {
        const q = h.holder;
        if (p.phase === PROP.CARRY && h.last.phase === PROP.CARRY && from < q &&
          now >= h.acquiredMs && now - h.acquiredMs <= PROP.CONTEST_MS) {
          // Near-simultaneous lift: lowest ID wins, exactly as receivers resolve it.
          v.revokeTo = q; v.revoke = propEventBody(h.last, PROP.REVOKE, from);
          h.holder = from; h.last = p; h.lastMs = now; h.revoked = 0;
          v.forward = true;
          return v;
        }
        if (h.revoked !== from || now < h.revokedMs || now - h.revokedMs >= PROP.REVOKE_MS) {
          v.revokeTo = from; v.revoke = propEventBody(p, PROP.REVOKE, q);
          h.revoked = from; h.revokedMs = now;
        }
        return v; // suppressed: other players only ever see the winner
      }
      if (!h) {
        if (!empty) { v.forward = true; return v; } // fail open when the table is full
        h = fill(empty, team, area, p.key);
      }
      if (!active) { h.acquiredMs = now; h.revoked = 0; }
      h.holder = from; h.last = p; h.lastMs = now;
      v.forward = true;
      return v;
    }
    // PLACE / DROP / BREAK
    if (active && h.holder !== from) return v;
    const wasHolder = !!(h && h.holder === from);
    if (h) h.holder = 0;
    if (p.phase === PROP.PLACE || p.phase === PROP.BREAK) {
      if (!h) {
        if (!empty) { v.forward = true; return v; }
        h = fill(empty, team, area, p.key);
      }
      // A bystander's older resting place must not replace the last holder's placement.
      if (p.phase === PROP.PLACE && h.hasSettled && !wasHolder && h.placer !== from) { v.forward = true; return v; }
      h.placer = from; h.settled = p; h.hasSettled = true;
      if (p.phase === PROP.BREAK) h.broken = true;
    } else if (h && !h.hasSettled) clear(h); // DROP: object back at its native home
    v.forward = true;
    return v;
  }
  function release(id) {
    if (!id) return;
    for (const h of holds) {
      if (!h.used) continue;
      if (h.holder === id) h.holder = 0;
      if (h.revoked === id) h.revoked = 0;
      if (!h.holder && !h.hasSettled) clear(h);
    }
  }
  function prune(seats) { // [{team, scene}]; native objects respawn once an area is empty
    for (const h of holds)
      if (h.used && !seats.some(s => s.team === h.team && sameArea(h.scene, propArea(s.scene)))) clear(h);
  }
  function snapshots(team, scene) {
    if (!propStageLength(scene.stage)) return [];
    const area = propArea(scene);
    return holds.filter(h => h.used && h.hasSettled && h.team === team && sameArea(h.scene, area))
      .map(h => propEventBody(h.settled, h.settled.phase));
  }
  return { arbitrate, release, prune, snapshots };
}

// ---- collected pickups 0x33: a port of client/src/sst_pickup.c (codec, validation, host
// receipts) and the sst_host.c gates. One receipt table per relay room and team, like chests.
const PICKUP = { AREAS: 16, PER_AREA: 256, RECORDS: 4096, WIRE_MAX: 96, DROP_PARAMS: 0x001bfc00 };
const pickupItems = new Set([2, 3, 4, 32, 33, 34, 6, 7, 8, 40, 41, 42, 57, 60]);
const pickupItem = item => pickupItems.has(item) || (item >= 141 && item <= 152) || (item >= 161 && item <= 176);
const pickupZeroToken = t => t.every(v => v === 0);
function pickupValid(p) { // sst_pickup_valid
  if (!propStageLength(p.scene.stage) || !pickupItem(p.item) ||
    (p.placed === 0xffff ? pickupZeroToken(p.token) : !pickupZeroToken(p.token))) return false;
  const raw = p.params & 511, kind = (p.params >>> 20) & 15;
  if (kind === 1) return p.placed === 0xffff && ((p.params & ~511) >>> 0) === PICKUP.DROP_PARAMS && raw === p.item;
  const flag = (p.params >>> 10) & 255;
  if (kind || (flag !== 255 && (flag >= 128 || p.placed === 0xffff))) return false;
  if (raw === p.item) return true;
  if (raw === 61 || raw === 62) return [165, 166, 168].includes(p.item);
  if (raw === 63) return p.item === 171 || p.item === 173;
  if (raw === 64) return p.item >= 174 && p.item <= 176;
  return false;
}
function pickupKeyEqual(a, fromA, b, fromB) { // sst_pickup_key_equal
  if (!propStageLength(a.scene.stage) || !propStageLength(b.scene.stage) || !sameArea(a.scene, b.scene)) return false;
  if (a.placed === 0xffff || b.placed === 0xffff)
    return a.placed === 0xffff && b.placed === 0xffff && !!fromA && fromA === fromB && !pickupZeroToken(a.token) && a.token.equals(b.token);
  return a.placed === b.placed && a.params === b.params;
}
function pickupSameReward(a, b) {
  if (a.placed !== b.placed || a.params !== b.params || !a.token.equals(b.token)) return false;
  if (a.item === b.item) return true;
  const raw = a.params & 511;
  return raw >= 61 && raw <= 64 && ((a.params >>> 20) & 15) === 0 && pickupValid(a) && pickupValid(b);
}
function pickupDecode(b) { // sst_pickup_decode: direction 0 request, exact length
  if (b.length < 26 || b.length > PICKUP.WIRE_MAX || b[0] !== 0) return null;
  const n = b[1];
  if (!n || n > 7 || b.length !== 25 + n) return null;
  for (let i = 0; i < n; i++) if (!b[2 + i]) return null;
  const o = 2 + n;
  const p = { scene: { stage: b.toString('latin1', 2, o), room: b[o], layer: b[o + 1], entrance: b[o + 2] },
    placed: b.readUInt16LE(o + 3), params: b.readUInt32LE(o + 5), item: b.readUInt16LE(o + 9),
    sequence: b.readUInt32LE(o + 11), token: Buffer.from(b.subarray(o + 15, o + 23)) };
  return pickupValid(p) ? p : null;
}
function pickupCommitBody(c, snapshot) { // sst_pickup_commit_encode
  const p = c.pickup, stage = Buffer.from(p.scene.stage, 'latin1'), b = Buffer.alloc(31 + stage.length);
  let o = 0;
  b[o++] = snapshot ? 2 : 1; b[o++] = stage.length; stage.copy(b, o); o += stage.length;
  b[o++] = p.scene.room; b[o++] = p.scene.layer; b[o++] = p.scene.entrance;
  b.writeUInt16LE(p.placed, o); o += 2; b.writeUInt32LE(p.params >>> 0, o); o += 4; b.writeUInt16LE(p.item, o); o += 2;
  b.writeUInt32LE(p.sequence >>> 0, o); o += 4; p.token.copy(b, o); o += 8;
  b.writeUInt32LE(c.epoch >>> 0, o); o += 4; b.writeUInt16LE(c.from, o);
  return b;
}
function pickupRefusalBody(p) { // sst_pickup_refusal_encode: direction 3, the exact request
  const stage = Buffer.from(p.scene.stage, 'latin1'), b = Buffer.alloc(25 + stage.length);
  let o = 0;
  b[o++] = 3; b[o++] = stage.length; stage.copy(b, o); o += stage.length;
  b[o++] = p.scene.room; b[o++] = p.scene.layer; b[o++] = p.scene.entrance;
  b.writeUInt16LE(p.placed, o); o += 2; b.writeUInt32LE(p.params >>> 0, o); o += 4; b.writeUInt16LE(p.item, o); o += 2;
  b.writeUInt32LE(p.sequence >>> 0, o); o += 4; p.token.copy(b, o);
  return b;
}
// Host receipts (sst_pickup_host_*): fixed slots, first free reused; slot order is snapshot order.
// serial: the epoch counter to continue from (a restored team); onChange: called after any
// change to the counter, areas or receipts (the optional state store marks the team dirty).
function createPickupHost(serial = 0, onChange = () => {}) {
  const areas = new Array(PICKUP.AREAS).fill(null), records = new Array(PICKUP.RECORDS).fill(null);
  const areaOf = scene => areas.findIndex(a => a && sameArea(a.scene, scene));
  function begin(scene) {
    if (!propStageLength(scene.stage)) return 0;
    const old = areaOf(scene);
    if (old >= 0) return areas[old].epoch;
    if (serial === 0xffffffff) return 0; // never reuse an epoch after counter wrap
    const i = areas.indexOf(null);
    if (i < 0) return 0;
    areas[i] = { scene: propArea(scene), epoch: ++serial, count: 0 };
    onChange();
    return areas[i].epoch;
  }
  function prune(occupied) { // invalid input never clears anything (relay teams have no 16-player bound)
    if (occupied.some(s => !propStageLength(s.stage))) return;
    let changed = false;
    areas.forEach((a, i) => {
      if (!a || occupied.some(s => sameArea(a.scene, s))) return;
      records.forEach((r, j) => { if (r && r.area === i) records[j] = null; });
      areas[i] = null; changed = true;
    });
    if (changed) onChange();
  }
  function claim(from, p) { // -> { result: 'new' | 'duplicate' | 'invalid' | 'full', commit }
    if (!from || !pickupValid(p)) return { result: 'invalid' };
    const area = areaOf(p.scene);
    if (area < 0) return { result: 'invalid' };
    let empty = -1;
    for (let i = 0; i < PICKUP.RECORDS; i++) {
      const r = records[i];
      if (!r) { if (empty < 0) empty = i; continue; }
      if (r.area !== area || !pickupKeyEqual(r.commit.pickup, r.commit.from, p, from)) continue;
      if (!pickupSameReward(r.commit.pickup, p)) return { result: 'invalid' };
      return { result: 'duplicate', commit: r.commit };
    }
    if (empty < 0 || areas[area].count >= PICKUP.PER_AREA) return { result: 'full' };
    const commit = { pickup: p, epoch: areas[area].epoch, from };
    records[empty] = { area, commit }; areas[area].count++;
    onChange();
    return { result: 'new', commit };
  }
  function snapshots(scene) {
    if (!propStageLength(scene.stage)) return [];
    const area = areaOf(scene);
    return area < 0 ? [] : records.filter(r => r && r.area === area).map(r => pickupCommitBody(r.commit, true));
  }
  // The durable form (state store): the epoch counter, then areas and receipts by slot.
  function dump() {
    const out = { serial, areas: [], receipts: [] };
    areas.forEach((a, i) => { if (a) out.areas.push([i, a.scene.stage, a.scene.room, a.scene.layer, a.epoch]); });
    records.forEach((r, i) => {
      if (!r) return;
      const p = r.commit.pickup;
      out.receipts.push([i, r.area, r.commit.from, r.commit.epoch, p.scene.entrance, p.placed, p.params >>> 0, p.item,
        p.sequence >>> 0, p.token.toString('hex')]);
    });
    return out;
  }
  return { begin, prune, claim, snapshots, dump };
}

// Shared-flag keys the relay never caches or forwards (receipt/pouch transactions, quest and
// trial bookkeeping): FLAG ignores them, and a saved team state entry holding one is dropped.
function flagIgnored(kind, index) {
  if (kind === 0 && (questReserved.has(index) || index >= 206 && index <= 210)) return true;
  if (kind === 1 && (index === 199 || index === 490 || index === 508 || index === 180 || index === 113 || pouchItems.has(index) || index >= 108 && index <= 111)) return true; // receipt/pouch transactions only
  return kind === 2 && index < 3328 &&
    ([520, 521, 522, 524, 576, 161, 196, 614, 744, 1511].includes(index) ||
     crystalReceipts.has(832 + index) || containerScenes.has(832 + index));
}
// sst_chest_valid: a CHEST claim the relay accepts (anything else is fatal on the wire).
function chestAllowed(index, item) {
  const quest = index >= 4160 && (shopRewards.get(index - 4160) === item || shieldRewards.get(index - 4160) === item || ammoRewards.get(index - 4160) === item || (item === 35 && questFlags.has(index - 4160)) || trialRewards.get(index - 4160) === item || pouchGifts.get(index - 4160) === item || walletGifts.get(index - 4160) === item);
  const table = index < 832 ? Math.floor(index / 32) : Math.floor((index - 832) / 128);
  const smallKey = item === 1 && [7, 11, 12, 15, 17, 18, 20].includes(table);
  const keyPiece = item === 28 && keyPieces.has(index);
  const crystal = item === 48 && crystalReceipts.has(index);
  const dungeonItem = item === 50 ? [11, 12, 14, 15, 17, 18, 20].includes(table) :
    ({25: 12, 26: 15, 27: 18, 29: 11, 30: 14, 31: 17})[item] === table;
  // Known identities admit only their exact reviewed item (sst_chest_valid).
  const known = index < 4160 ? knownContainerItem(index) : undefined;
  if (known !== undefined && known !== item) return false;
  return !(index >= 5388 || !(quest || index < 4160 && (smallKey || keyPiece || crystal || dungeonItem || item === 113 || pouchItems.has(item) || [2, 3, 4, 9, 10, 11, 12, 13, 14, 19, 20, 32, 33, 49, 52, 53, 56, 68, 71, 75, 76, 77, 90, 91, 92, 94, 99, 105, 108, 109, 110, 111, 126, 137, 138, 140, 153].includes(item) || item >= 161 && item <= 176)));
}

// ---- encoding helpers
class Reader {
  constructor(buf) { this.b = buf; this.o = 0; }
  need(n) { if (this.o + n > this.b.length) throw new Error('short frame'); }
  u8() { this.need(1); return this.b[this.o++]; }
  u16() { this.need(2); const v = this.b.readUInt16LE(this.o); this.o += 2; return v; }
  u32() { this.need(4); const v = this.b.readUInt32LE(this.o); this.o += 4; return v; }
  bytes(n) { this.need(n); const v = this.b.subarray(this.o, this.o + n); this.o += n; return v; }
  str() { const n = this.u8(); return this.bytes(n).toString('utf8'); }
  // sst_host.c rdstr: under SST_STR (64) bytes, no NUL; raw bytes (stages compare byte-exact).
  hstr() { const n = this.u8(); if (n >= 64) throw new Error('long string'); const b = this.bytes(n); if (b.includes(0)) throw new Error('NUL in string'); return b; }
}
// sst_utf8_prefix (sst_net.h): the longest prefix within max bytes that ends on a UTF-8 code-point
// boundary; a trailing incomplete sequence (an older peer's mid-character cut) is dropped too.
function utf8Prefix(b, max) {
  let n = Math.min(b.length, max);
  const z = b.subarray(0, n).indexOf(0);
  if (z >= 0) n = z;
  let start = n;
  for (let back = 0; back < 3 && start && (b[start - 1] & 0xc0) === 0x80; back++) start--;
  if (!start) return b.subarray(0, n);
  const lead = b[start - 1];
  const need = lead >= 0xf0 && lead < 0xf8 ? 4 : lead >= 0xe0 && lead < 0xf0 ? 3 : lead >= 0xc0 && lead < 0xe0 ? 2 : 1;
  return b.subarray(0, need > 1 && n - (start - 1) < need ? start - 1 : n);
}
// Player strings travel as raw bytes (a Buffer), so the relay forwards exactly what the built-in
// host forwards; text (reasons) is encoded. Either way a cut keeps whole characters.
function strBuf(s, max = 255) {
  const b = utf8Prefix(Buffer.isBuffer(s) ? s : Buffer.from(String(s), 'utf8'), max);
  return Buffer.concat([Buffer.from([b.length]), b]);
}
function u16(v) { const b = Buffer.alloc(2); b.writeUInt16LE(v); return b; }
function u32(v) { const b = Buffer.alloc(4); b.writeUInt32LE(v >>> 0); return b; }

// ---- optional UDP movement: a port of client/src/sst_udp.h and the sst_host.c UDP path (same
// wire format, token/sequence/CRC checks, epochs, per-receiver budget and TCP spill limits).
const UDP = { OFFER: 0x08, READY: 0x09, SCENE: 0x0a, HEADER: 29, MAX: 192, TIMEOUT: 1500, POSE_RESERVE: 400,
  MOTION_SPILL_MS: 100, POSE_SPILL_MS: 100, PROBE_GAP_MS: 100 };
const MAGIC = Buffer.from('SSU1');
const CRC_TABLE = Int32Array.from({ length: 256 }, (_, n) => {
  let c = n;
  for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
  return c;
});
// sst_udp_crc: IEEE CRC-32 of the datagram with the CRC field (bytes 25..28) skipped.
function udpCrc(b) {
  let crc = -1;
  for (let i = 0; i < b.length; i++) if (i < 25 || i >= 29) crc = CRC_TABLE[(crc ^ b[i]) & 0xff] ^ (crc >>> 8);
  return (crc ^ -1) >>> 0;
}
function udpPack(token, seq, type, body) { // sst_udp_pack
  if (body.length > UDP.MAX - UDP.HEADER) return null;
  const out = Buffer.alloc(UDP.HEADER + body.length);
  MAGIC.copy(out, 0); token.copy(out, 4); out.writeUInt32LE(seq >>> 0, 20); out[24] = type; body.copy(out, 29);
  out.writeUInt32LE(udpCrc(out), 25);
  return out;
}
// sst_udp_valid, minus the token (the caller found the player by it): size, magic, newer sequence, CRC.
const udpNewer = (seq, last) => ((seq - last) | 0) > 0;
function udpValid(b, last) {
  return b.length >= UDP.HEADER && b.length <= UDP.MAX && udpNewer(b.readUInt32LE(20), last) && b.readUInt32LE(25) === udpCrc(b);
}
// SstUdpBudget token bucket: sst_udp_feedback and sst_udp_spend_share with C unsigned arithmetic.
const udpBudget = () => ({ at: 0, credit: 0, rate: 0 });
function udpFeedback(b, good, share) { // sst_udp_feedback_share: same rate*share/4 cap as the bucket
  if (!share) share = 1;
  if (!b.rate) b.rate = 6000;
  b.rate = good ? (b.rate < 23500 ? b.rate + 500 : 24000) : (b.rate > 3000 ? Math.floor(b.rate / 2) : 1500);
  const cap = Math.floor(b.rate * share / 4);
  if (b.credit > cap) b.credit = cap;
}
function udpSpendShare(b, now, bytes, reserve, share) {
  if (!share) share = 1;
  if (!b.rate) { b.rate = 6000; b.credit = 1500 * share; b.at = now; }
  const rate = b.rate * share, cap = Math.floor(rate / 4), add = Math.floor((now - b.at) * rate / 1000);
  if (add) { b.credit = add + b.credit > cap ? cap : add + b.credit; b.at = now; }
  if (bytes + reserve > b.credit) return false;
  b.credit -= bytes;
  return true;
}
function udpPoseValid(pose) { // sst_udp_pose_valid
  if (pose.length !== 36) return false;
  for (const off of [4, 8, 12, 24]) { const v = pose.readFloatLE(off); if (!Number.isFinite(v) || Math.abs(v) > 1000000) return false; }
  return true;
}
// An IPv4 peer of a dual-stack socket appears as ::ffff:a.b.c.d; compare the plain form.
const plainAddress = a => (typeof a === 'string' && a.startsWith('::ffff:') ? a.slice(7) : a || '');
function frame(type, ...parts) {
  const body = Buffer.concat(parts);
  const head = Buffer.alloc(5);
  head.writeUInt32LE(body.length + 1, 0);
  head[4] = type;
  return Buffer.concat([head, body]);
}

// Connection limits for an internet-facing relay (0 turns a limit off). Every accepted TCP
// connection counts, joined or not, so a flood cannot exhaust file descriptors and a slow sender
// cannot hold a slot past the join deadline. See docs/hosting.md.
const LIMITS = { maxConnections: 256, maxPerIp: 16, helloTimeoutMs: 10000 };
// sst_host.c drops a connection it has heard nothing from for 30 s (clients PING every 5 s).
const IDLE_MS = 30000;
const REFUSE_LINGER_MS = 2000; // a refused socket that will not take its ERROR and close is destroyed after this
// The per-IP key: an IPv4 address, or an IPv6 /64 (one subscriber's usual allocation, so a single
// host cannot dodge the cap by cycling addresses inside its own prefix).
function ipKey(address) {
  const a = plainAddress(address).split('%')[0];
  if (!a.includes(':')) return a;
  const [head, tail] = a.split('::');
  const h = head ? head.split(':') : [], t = tail ? tail.split(':') : [];
  const groups = tail === undefined ? h : [...h, ...Array(Math.max(0, 8 - h.length - t.length)).fill('0'), ...t];
  return groups.slice(0, 4).map(g => (parseInt(g, 16) || 0).toString(16)).join(':') + '::/64';
}

// ---- optional team-state persistence (--state-dir, docs/hosting.md). Off unless a directory is
// given. Each room/team's durable progress (flags, chests, pickup receipts; never poses, tokens or
// addresses) is one JSON file named by a hash, so no room name ever becomes a path. Writes are
// whole-file and atomic (temp file, fsync, rename); loads are lazy and strictly validated.
const STATE = { VERSION: 1, FILE_MAX: 8 * 1024 * 1024, DAYS: 30, MAX_FILES: 10000, MAX_BYTES: 256 * 1024 * 1024,
  INTERVAL_MS: 5000, SWEEP_MS: 60 * 60 * 1000, COPIES: 3 };
const STATE_NAME = /^[0-9a-f]{64}\.json$/, STATE_TEMP = /^[0-9a-f]{64}\.json\.tmp-/;
// Room and team keys are byte-exact like sst_host.c (strcmp on the raw bytes): a name that is valid
// UTF-8 is keyed by its text; any other byte string by NAME_RAW plus its bytes as latin1. A lone
// surrogate never comes out of decoding valid UTF-8, so the two forms cannot collide. Before, every
// invalid name decoded lossily (U+FFFD), so different byte strings shared one team and state file.
const NAME_RAW = '\udc00';
function nameKey(b) {
  const text = b.toString('utf8');
  return Buffer.from(text, 'utf8').equals(b) ? text : NAME_RAW + b.toString('latin1');
}
function nameBytes(key) {
  if (Buffer.isBuffer(key)) return key;
  return key.startsWith(NAME_RAW) ? Buffer.from(key.slice(NAME_RAW.length), 'latin1') : Buffer.from(key, 'utf8');
}
// The hash covers the raw name bytes, so a valid UTF-8 name keeps the file name it always had.
function stateFileName(room, team) { // room and team names never hold NUL
  return crypto.createHash('sha256').update(Buffer.concat([Buffer.from(`sst-relay-state-v${STATE.VERSION}\0`), nameBytes(room),
    Buffer.from([0]), nameBytes(team)])).digest('hex') + '.json';
}
// The file name an invalid UTF-8 name had before keys were byte-exact (lossy text), or null.
function legacyStateFileName(room, team) {
  const r = nameBytes(room), t = nameBytes(team);
  if (nameKey(r) === r.toString('utf8') && nameKey(t) === t.toString('utf8')) return null;
  return stateFileName(r.toString('utf8'), t.toString('utf8'));
}
// A valid name holding U+FFFD has the file name some invalid name had before keys were byte-exact,
// and the same recorded text. Its file also records the raw name bytes (hex), so an invalid-byte
// name never adopts it as its legacy file. Other files stay as before (the raw field is optional).
const rawNames = (room, team) => [nameBytes(room).toString('hex'), nameBytes(team).toString('hex')];
const needsRaw = (room, team) => `${room}\0${team}`.includes('\ufffd');
function encodeTeamState(room, team, flags, chests, pickups) {
  const byKey = (a, b) => a[0] - b[0];
  return JSON.stringify({ v: STATE.VERSION, room, team, ...(needsRaw(room, team) ? { raw: rawNames(room, team) } : {}),
    flags: [...flags].sort(byKey), chests: [...chests].sort(byKey),
    pickups: pickups ? pickups.dump() : { serial: 0, areas: [], receipts: [] } });
}
const isInt = (v, lo, hi) => Number.isInteger(v) && v >= lo && v <= hi;
const exactKeys = (o, keys) => !!o && typeof o === 'object' && !Array.isArray(o) &&
  Object.keys(o).length === keys.length && keys.every(k => Object.prototype.hasOwnProperty.call(o, k));
function list(l, what, max) {
  if (!Array.isArray(l) || l.length > max) throw new Error(`bad ${what} list`);
  return l;
}
// Throws with a reason unless `text` is a state file this relay could have written for room/team
// (whole-file problems: not JSON, unexpected fields, version, another room or team, a list that is
// not one). Entries are checked one by one against today's catalogue and live-claim rules: one that
// fails (a flag id that is now reserved, a chest whose reward changed, a pickup receipt that is no
// longer valid) is dropped alone and named in `dropped`, so the rest of the team's progress loads.
// Pickup receipts are checked like live claims; only the epoch counter is restored (see restoreTeam).
// lossy: a legacy file keyed by the lossy text of an invalid UTF-8 name (legacyStateFileName).
function decodeTeamState(text, room, team, lossy = false) {
  let d;
  try { d = JSON.parse(text); } catch { throw new Error('not valid JSON (truncated or corrupt)'); }
  const keys = ['v', 'room', 'team', 'flags', 'chests', 'pickups'];
  if (!exactKeys(d, keys) && !exactKeys(d, [...keys, 'raw'])) throw new Error('unexpected fields');
  if (d.v !== STATE.VERSION) throw new Error(`unsupported version ${JSON.stringify(d.v)}`);
  const want = lossy ? [nameBytes(room).toString('utf8'), nameBytes(team).toString('utf8')] : [room, team];
  if (d.room !== want[0] || d.team !== want[1]) throw new Error('belongs to another room or team');
  if ('raw' in d) {
    const raw = rawNames(room, team);
    if (!Array.isArray(d.raw) || d.raw.length !== 2 || d.raw[0] !== raw[0] || d.raw[1] !== raw[1]) {
      // Under a lossy key: the byte-exact file of the valid name with that text, not a legacy file.
      if (lossy) throw Object.assign(new Error('the file of a valid name'), { foreign: true });
      throw new Error('belongs to another room or team');
    }
  }
  const dropped = [], drop = (what, entry) => dropped.push(`${what} ${JSON.stringify(entry)}`);
  const flags = new Map(), chests = new Map();
  let last = -1;
  for (const t of list(d.flags, 'flag', 16 * 65536)) {
    const [key, value] = Array.isArray(t) && t.length === 2 ? t : [];
    if (!isInt(key, last + 1, 0xfffff) || !isInt(value, 1, 255) || flagIgnored(key >>> 16, key & 0xffff)) { drop('flag', t); continue; }
    flags.set(key, value);
    last = key;
  }
  last = -1;
  for (const t of list(d.chests, 'chest', 5388)) {
    const [index, item] = Array.isArray(t) && t.length === 2 ? t : [];
    if (!isInt(index, last + 1, 5387) || !isInt(item, 0, 0xffff) || !chestAllowed(index, item)) { drop('chest', t); continue; }
    chests.set(index, item);
    last = index;
  }
  const k = d.pickups;
  if (!exactKeys(k, ['serial', 'areas', 'receipts']) || !isInt(k.serial, 0, 0xffffffff)) throw new Error('bad pickup state');
  const areas = new Map();
  last = -1;
  for (const t of list(k.areas, 'pickup area', PICKUP.AREAS)) {
    const [slot, stage, aroom, layer, epoch] = Array.isArray(t) && t.length === 5 ? t : [];
    const scene = { stage, room: aroom, layer };
    if (!isInt(slot, last + 1, PICKUP.AREAS - 1) || typeof stage !== 'string' || !propStageLength(stage) ||
      !isInt(aroom, 0, 255) || !isInt(layer, 0, 255) || !isInt(epoch, 1, k.serial) ||
      [...areas.values()].some(a => a.epoch === epoch || sameArea(a.scene, scene))) { drop('pickup area', t); continue; }
    areas.set(slot, { scene, epoch, receipts: [] });
    last = slot;
  }
  last = -1;
  for (const t of list(k.receipts, 'pickup receipt', PICKUP.RECORDS)) {
    const [slot, area, from, epoch, entrance, placed, params, item, sequence, token] = Array.isArray(t) && t.length === 10 ? t : [];
    const a = areas.get(area);
    let ok = isInt(slot, last + 1, PICKUP.RECORDS - 1) && !!a && isInt(from, 1, 0xffff) && epoch === a.epoch &&
      isInt(entrance, 0, 255) && isInt(placed, 0, 0xffff) && isInt(params, 0, 0xffffffff) && isInt(item, 0, 0xffff) &&
      isInt(sequence, 1, 0xffffffff) && typeof token === 'string' && /^[0-9a-f]{16}$/.test(token);
    const p = ok && { scene: { ...a.scene, entrance }, placed, params, item, sequence, token: Buffer.from(token, 'hex') };
    try {
      ok = ok && pickupValid(p) && a.receipts.length < PICKUP.PER_AREA && !a.receipts.some(o => pickupKeyEqual(o.p, o.from, p, from));
    } catch { ok = false; }
    if (!ok) { drop('pickup receipt', t); continue; }
    a.receipts.push({ p, from });
    last = slot;
  }
  return { flags, chests, serial: k.serial, dropped };
}
// The directory: an in-memory index of its state files (name -> size, mtime), expiry after `days`
// (0: never), and caps on file count and total bytes (0: none) that remove the oldest files first,
// never one in `keep` (teams with a connected player). Files it did not write are left alone.
function createStateStore({ dir, days, maxFiles, maxBytes, fileMax, log }) {
  dir = path.resolve(dir);
  fs.mkdirSync(dir, { recursive: true, mode: 0o700 });
  const files = new Map();
  const counters = { loads: 0, writes: 0, rejected: 0, dropped: 0, expired: 0, evicted: 0, failures: 0 };
  const limit = maxBytes ? Math.min(fileMax, maxBytes) : fileMax;
  // nowMs, not Date.now: a wall-clock step back must not make later saves look older to the caps.
  const expired = f => days > 0 && nowMs() - f.mtimeMs > days * 86400000;
  for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
    if (!e.isFile()) continue;
    const full = path.join(dir, e.name);
    if (STATE_TEMP.test(e.name)) { try { fs.unlinkSync(full); } catch { /* gone or in use */ } continue; } // an interrupted write
    if (!STATE_NAME.test(e.name)) continue;
    try { const st = fs.statSync(full); files.set(e.name, { size: st.size, mtimeMs: st.mtimeMs }); } catch { /* vanished */ }
  }
  function remove(name, why) {
    try { fs.unlinkSync(path.join(dir, name)); } catch (e) {
      if (e.code !== 'ENOENT') { log(`state: could not remove ${name} (${why}): ${e.code || e.message}`); return false; }
    }
    files.delete(name);
    log(`state: removed ${name} (${why})`);
    return true;
  }
  function sweep(keep = new Set()) {
    for (const [name, f] of [...files])
      if (!keep.has(name) && expired(f) && remove(name, `unused for over ${days} days`)) counters.expired++;
    let total = 0;
    for (const f of files.values()) total += f.size;
    const over = () => (maxFiles && files.size > maxFiles) || (maxBytes && total > maxBytes);
    if (!over()) return;
    for (const [name, f] of [...files].filter(([n]) => !keep.has(n)).sort((a, b) => a[1].mtimeMs - b[1].mtimeMs)) {
      if (!over()) break;
      if (remove(name, 'state directory over its size or file cap')) { total -= f.size; counters.evicted++; }
    }
  }
  // Names whose file could not be read or decoded and could not be moved aside: never overwritten.
  const blocked = new Set();
  // Byte-exact file name -> the legacy (lossy-key) file its team adopted, retired after its first save.
  const adopted = new Map();
  // A file this relay failed to decode, in whole or in part, is kept before anything replaces it:
  // <name>.bad, then .bad.2, .bad.3 ... (numbers only rise; an existing copy is never replaced).
  // Only the STATE.COPIES newest are kept per file. A retired legacy file is kept the same way as
  // <name>.legacy. These are not state files: the sweep, expiry and caps leave them alone.
  function copies(name, kind) {
    const re = new RegExp(`^${name.replace(/\./g, '\\.')}\\.${kind}(?:\\.(\\d+))?$`), out = [];
    for (const n of fs.readdirSync(dir)) { const m = re.exec(n); if (m) out.push([m[1] ? Number(m[1]) : 1, n]); }
    return out.sort((a, b) => a[0] - b[0]);
  }
  function keepCopy(name, move, kind = 'bad') {
    let have = [];
    try { have = copies(name, kind); } catch { /* unreadable directory: the copy below fails too */ }
    const n = have.length ? have[have.length - 1][0] + 1 : 1, copy = `${name}.${kind}${n > 1 ? `.${n}` : ''}`;
    try {
      if (move) fs.renameSync(path.join(dir, name), path.join(dir, copy));
      else fs.copyFileSync(path.join(dir, name), path.join(dir, copy), fs.constants.COPYFILE_EXCL);
    } catch (e) {
      blocked.add(name);
      log(`state: could not keep a copy of ${name} as ${copy} (${e.code || e.message}); not saving over it`);
      return null;
    }
    if (move) files.delete(name);
    for (const [, old] of have.slice(0, Math.max(0, have.length + 1 - STATE.COPIES))) {
      try { fs.unlinkSync(path.join(dir, old)); log(`state: removed ${old} (over ${STATE.COPIES} kept copies)`); } catch { /* gone */ }
    }
    return copy;
  }
  const keepBad = (name, move) => keepCopy(name, move, 'bad');
  function readState(name) {
    const fd = fs.openSync(path.join(dir, name), 'r');
    try {
      const st = fs.fstatSync(fd);
      if (!st.isFile()) throw new Error('not a file');
      if (st.size > limit) throw new Error(`${st.size} bytes, over the ${limit}-byte limit`);
      const buf = Buffer.alloc(st.size);
      let o = 0;
      while (o < buf.length) { const n = fs.readSync(fd, buf, o, buf.length - o, o); if (!n) break; o += n; }
      return buf.subarray(0, o).toString('utf8');
    } finally { fs.closeSync(fd); }
  }
  function load(room, team) {
    const own = stateFileName(room, team);
    let name = own, lossy = false;
    // A team whose name is not valid UTF-8 and has no file of its own may still have one under its
    // old lossy name: it is read from there until the team's first save writes its own file, which
    // retires it. A file recording raw name bytes (a valid name's own file) is never adopted.
    const legacy = !files.has(own) && legacyStateFileName(room, team);
    if (legacy && files.has(legacy) && ![...adopted.values()].includes(legacy)) { name = legacy; lossy = true; }
    const f = files.get(name);
    if (!f) return null;
    if (expired(f)) { if (remove(name, `unused for over ${days} days`)) counters.expired++; return null; }
    let saved;
    try {
      saved = decodeTeamState(readState(name), room, team, lossy);
    } catch (e) {
      if (e.code === 'ENOENT') { files.delete(name); return null; }
      if (e.foreign) return null; // another (valid) team's file: not ours, nothing to report
      counters.rejected++;
      const why = e.code || e.message;
      // A legacy file that belongs to another team (its lossy text matched) is left as it is.
      const bad = lossy ? null : keepBad(name, true);
      log(`state: ignored ${name} for room "${room}" team "${team}": ${why}${bad ? `; moved to ${bad}` : ''}`);
      return null;
    }
    if (saved.dropped.length) {
      counters.dropped += saved.dropped.length;
      for (const what of saved.dropped.slice(0, 8)) log(`state: dropped ${what} from ${name} (not valid in this build)`);
      if (saved.dropped.length > 8) log(`state: dropped ${saved.dropped.length - 8} more entries from ${name}`);
      // A legacy file is never saved over (the team writes its own), and is kept as .legacy when retired.
      const bad = lossy ? null : keepBad(name, false);
      if (bad) log(`state: kept the original of ${name} as ${bad}`);
    }
    if (lossy) {
      adopted.set(own, name);
      saved.adopted = true;
      log(`state: room "${room}" team "${team}" loaded its pre-byte-exact file ${name}; its next save writes ${own}`);
    }
    counters.loads++;
    return saved;
  }
  function save(room, team, text, keep) {
    const name = stateFileName(room, team), buf = Buffer.from(text, 'utf8');
    if (blocked.has(name)) {
      counters.failures++;
      return 'refused'; // its undecodable file could not be moved aside (logged on load)
    }
    if (buf.length > limit) {
      counters.failures++;
      log(`state: not saving room "${room}" team "${team}": ${buf.length} bytes, over the ${limit}-byte limit`);
      return 'refused'; // permanent until the team's state shrinks: no retry
    }
    const tmp = path.join(dir, `${name}.tmp-${process.pid}-${crypto.randomBytes(4).toString('hex')}`);
    let fd = null;
    try {
      fd = fs.openSync(tmp, 'wx', 0o600);
      for (let o = 0; o < buf.length;) o += fs.writeSync(fd, buf, o, buf.length - o);
      fs.fsyncSync(fd);
      fs.closeSync(fd); fd = null;
      fs.renameSync(tmp, path.join(dir, name));
    } catch (e) {
      if (fd !== null) try { fs.closeSync(fd); } catch { /* already closed */ }
      try { fs.unlinkSync(tmp); } catch { /* never created */ }
      counters.failures++;
      log(`state: could not save room "${room}" team "${team}": ${e.code || e.message}`);
      return 'retry'; // transient (locked file, full disk): the caller tries again after the interval
    }
    // Make the rename itself durable where the platform allows (Windows cannot open a directory).
    try { const d = fs.openSync(dir, 'r'); try { fs.fsyncSync(d); } finally { fs.closeSync(d); } } catch { /* best effort */ }
    files.set(name, { size: buf.length, mtimeMs: nowMs() });
    counters.writes++;
    keep.add(name);
    retire(name, keep);
    sweep(keep);
    return 'saved';
  }
  // The team now has its own file: the legacy file it adopted is moved aside as <legacy>.legacy,
  // unless a connected valid team uses that name or it has since become a valid name's own file.
  function retire(name, keep) {
    const legacy = adopted.get(name);
    if (!legacy || keep.has(legacy)) return;
    if (!files.has(legacy)) { adopted.delete(name); return; } // swept or evicted meanwhile
    let marked = true;
    try { marked = 'raw' in JSON.parse(readState(legacy)); } catch { /* unreadable: leave it */ }
    adopted.delete(name);
    if (marked) return;
    const copy = keepCopy(legacy, true, 'legacy');
    blocked.delete(legacy); // a failed move only leaves the file in place: its owner may still save
    if (copy) log(`state: retired ${legacy} (now saved as ${name}); kept as ${copy}`);
  }
  function stats() {
    let bytes = 0;
    for (const f of files.values()) bytes += f.size;
    return { dir, files: files.size, bytes, ...counters };
  }
  return { load, save, sweep, stats, dir,
    has: (room, team) => { const own = stateFileName(room, team); return files.has(own) || adopted.has(own); } };
}

// udp: bind the optional UDP movement socket on the TCP port once the server listens (false: TCP only).
// maxConnections, maxPerIp, helloTimeoutMs: see LIMITS (0 disables one).
// idleTimeoutMs: test hook for IDLE_MS.
// stateDir: keep team progress in this directory across restarts (null: memory only); stateDays,
// stateMaxFiles, stateMaxBytes (0: no limit) and stateIntervalMs: see STATE. stateFileMax: test hook.
function createRelay({ log = () => {}, maxId = 0xfff0, udp = true, idleTimeoutMs = IDLE_MS, // maxId: test hook for id wraparound
  maxConnections = LIMITS.maxConnections, maxPerIp = LIMITS.maxPerIp, helloTimeoutMs = LIMITS.helloTimeoutMs,
  stateDir = null, stateDays = STATE.DAYS, stateMaxFiles = STATE.MAX_FILES, stateMaxBytes = STATE.MAX_BYTES,
  stateIntervalMs = STATE.INTERVAL_MS, stateFileMax = STATE.FILE_MAX } = {}) {
  const rooms = new Map();   // room name -> { players: Map<id, Player>, teams: Map<team, Map<key, Buffer>> }
  const sessions = new Map(); // session hex -> Player
  const history = [];         // sst_host.c HISTORY: the last 32 sessions keep their id for a rejoin
  let nextId = 1, nextHistory = 0;
  const udpTokens = new Map(); // token hex -> Player holding that UDP offer (one per TCP connection)
  let udpSock = null, udpError = null, sceneSerial = 0; // sceneSerial: sst_host.c scene_serial (UDP epochs)
  // Team progress (flags, chests, pickup receipts) outlives its players so a team that drops out
  // together can rejoin, like the C host's caches; but any name opens a room, so only the most
  // recently emptied IDLE_TEAMS team states are kept, and a room with no players and no kept team
  // state is deleted. Without this bound every unique room/team name stayed in memory forever.
  const idle = new Map(); // room + NUL + team (names never hold NUL) -> [room, team], oldest first
  function teamActive(roomName, team) { idle.delete(roomName + '\0' + team); }
  function teamIdle(roomName, team) {
    const r = rooms.get(roomName);
    if (!r || [...r.players.values()].some(o => o.team === team)) return;
    flushTeam(roomName, team); // the team emptied: its progress goes to disk now, not after the interval
    if (r.teams.has(team) || r.chests.has(team) || r.pickups.has(team)) {
      const key = roomName + '\0' + team;
      idle.delete(key); idle.set(key, [roomName, team]);
    }
    while (idle.size > IDLE_TEAMS) {
      const [key, [oldRoom, oldTeam]] = idle.entries().next().value;
      idle.delete(key);
      const o = rooms.get(oldRoom);
      flushTeam(oldRoom, oldTeam); // (already clean: it was flushed when it emptied)
      // A write that failed re-armed its retry. The memory it would retry from is deleted below, so
      // the retry would replace the team's last good file with an empty state: cancel it instead.
      const retry = dirty.get(key);
      if (retry) { clearTimeout(retry); dirty.delete(key); log(`state: room "${oldRoom}" team "${oldTeam}" left memory with an unsaved change; its last saved file is kept`); }
      if (o) { o.teams.delete(oldTeam); o.chests.delete(oldTeam); o.pickups.delete(oldTeam); roomSweep(oldRoom); }
    }
    roomSweep(roomName);
  }
  function roomSweep(roomName) {
    const r = rooms.get(roomName);
    if (r && !r.players.size && !r.teams.size && !r.chests.size && !r.pickups.size) rooms.delete(roomName);
  }

  // Optional persistence (createStateStore). A team's progress is marked dirty when it changes and
  // written at most once per stateIntervalMs, at once when the team empties, and on exit. A team
  // the relay does not hold in memory is read back the first time a player of it joins.
  const store = stateDir ? createStateStore({ dir: stateDir, days: stateDays, maxFiles: stateMaxFiles,
    maxBytes: stateMaxBytes, fileMax: stateFileMax, log }) : null;
  const dirty = new Map(); // room + NUL + team -> pending write timer
  let sweepTimer = null;
  if (store) {
    store.sweep(keepNames());
    sweepTimer = setInterval(() => store.sweep(keepNames()), STATE.SWEEP_MS);
    sweepTimer.unref();
  }
  function keepNames() { // state files of teams with a connected player: never expired or evicted
    const keep = new Set();
    for (const [name, r] of rooms)
      for (const team of new Set([...r.players.values()].map(o => o.team))) keep.add(stateFileName(name, team));
    return keep;
  }
  function markDirty(roomName, team) {
    if (!store) return;
    const key = roomName + '\0' + team;
    if (dirty.has(key)) return;
    const timer = setTimeout(() => { dirty.delete(key); saveTeam(roomName, team); }, stateIntervalMs);
    timer.unref();
    dirty.set(key, timer);
  }
  function flushTeam(roomName, team) {
    const key = roomName + '\0' + team, timer = dirty.get(key);
    if (!timer) return;
    clearTimeout(timer);
    dirty.delete(key);
    saveTeam(roomName, team);
  }
  function flushState() {
    for (const key of [...dirty.keys()]) { const [roomName, team] = key.split('\0'); flushTeam(roomName, team); }
  }
  function saveTeam(roomName, team) {
    const r = rooms.get(roomName);
    if (!r) return;
    const flags = r.teams.get(team) || new Map(), chests = r.chests.get(team) || new Map(), pickups = r.pickups.get(team);
    // A team that only looked around (scenes bump the pickup epoch counter) gets no file of its own,
    // so probing random room names cannot fill the directory; an existing file keeps its counter current.
    if (!flags.size && !chests.size && !(pickups && pickups.dump().receipts.length) && !store.has(roomName, team)) return;
    if (store.save(roomName, team, encodeTeamState(roomName, team, flags, chests, pickups), keepNames()) === 'retry')
      markDirty(roomName, team);
  }
  // A joining team the relay holds nothing for (never seen since start, or evicted from the idle
  // set) gets its saved flags and chests back, so a WORLD_REQUEST replays exactly what it would
  // have without the restart. Pickup receipts are not revived: they end when the last teammate
  // leaves an area (pickup_prune), and nobody of this team is connected here, so a relay that never
  // restarted would hold no receipts now either. Only the epoch counter continues, so an area is
  // never handed an epoch the team already saw.
  function restoreTeam(roomName, team) {
    if (!store) return;
    const r = rooms.get(roomName);
    if (r && (r.teams.has(team) || r.chests.has(team) || r.pickups.has(team))) return; // memory wins
    const saved = store.load(roomName, team);
    if (!saved) return;
    const here = room(roomName);
    here.teams.set(team, saved.flags);
    here.chests.set(team, saved.chests);
    here.pickups.set(team, createPickupHost(saved.serial, () => markDirty(roomName, team)));
    // Entries this build dropped: save the cleaned state (the original is kept as .bad), so the
    // next load neither drops them again nor makes another .bad copy.
    // A team that adopted its legacy file saves its own byte-exact file at once (retiring the
    // legacy one), so no other invalid name adopts it meanwhile.
    if (saved.adopted) saveTeam(roomName, team);
    else if (saved.dropped.length) markDirty(roomName, team);
    log(`state: restored room "${roomName}" team "${team}" (${saved.flags.size} flags, ${saved.chests.size} chests)`);
  }

  function room(name) {
    let r = rooms.get(name);
    if (!r) rooms.set(name, (r = { players: new Map(), teams: new Map(), chests: new Map(), props: createPropArbiter(), pickups: new Map() }));
    return r;
  }
  function pickupHost(p) {
    const r = room(p.room);
    const roomName = p.room, team = p.team;
    if (!r.pickups.has(team)) r.pickups.set(team, createPickupHost(0, () => markDirty(roomName, team)));
    return r.pickups.get(p.team);
  }
  function teamCache(p) {
    const r = room(p.room);
    let t = r.teams.get(p.team);
    if (!t) r.teams.set(p.team, (t = new Map()));
    return t;
  }
  function chestCache(p) {
    const r = room(p.room);
    if (!r.chests.has(p.team)) r.chests.set(p.team, new Map());
    return r.chests.get(p.team);
  }
  // sst_host.c TX_MAX: a player whose send queue would pass this is not reading (frozen game,
  // stalled link). Like the host, stop reading it and close it once its queue reaches the kernel
  // (or after the 30 s idle timeout), instead of buffering without bound. LEAVE follows on close.
  function send(p, buf) {
    const s = p.sock;
    if (!s || s.destroyed || s.writableEnded) return;
    if (s.writableLength + buf.length > TX_MAX) { release(p, s); return; }
    s.write(buf);
  }
  function release(p, s) {
    log(`release #${p.id} ${p.name}: send queue full (${s.writableLength} bytes), not reading`);
    p.replay = null; p.flagDefer = null;
    s.pause();
    s.end(() => s.destroy());
  }
  // sst_host.c catchup(): a WORLD_REQUEST replay (cached CHEST by index, fresh teammate poses, this
  // area's pickup receipts, FLAG by key, then WORLD_DONE) streams while the send queue is below
  // half of TX_MAX and resumes on 'drain', so a large cache paces to the reader instead of
  // overflowing. A small replay still completes within the request, in the same order.
  // Everything sent after a request is the complete cache, each chest and flag once: the game drops
  // what it cannot apply yet (loading) and asks again 250 ms after progress resumes, so the part of a
  // pass already sent does not count. Like sst_host.c, a pass in progress is extended to one full
  // turn from its cursor (wrapping), not restarted, and only the latest token is acknowledged, after
  // its own turn (`doneLeft`), however many untagged requests extend the pass behind it.
  function requestWorld(p, body) {
    const w = p.replay || (p.replay = { chests: null, snapshot: false, flags: null, cookie: null, doneLeft: 0 });
    // The key order is cached per team until a new key arrives: a flood of requests must not sort a
    // large cache once per request (it blocked the relay for seconds). pump() skips deleted keys.
    syncReplay(p, w);
    w.chests = extendPass(w.chests, sortedKeys(chestCache(p)));
    w.flags = extendPass(w.flags, sortedKeys(teamCache(p)));
    p.flagDefer = null; // a full flag turn sends every held-back key, merged
    if (body.length === 4) { w.cookie = Buffer.from(body); w.doneLeft = w.flags.left; w.doneEnd = w.flags.cur; w.doneMoved = false; }
    w.snapshot = true;
    pump(p);
  }
  // A pass is a sorted key array, a position in it (taken modulo its length), the keys still owed,
  // and in key space the cursor (`cur`, past the last key sent) and where the turn ends (`end`).
  // Extending an idle pass starts at the lowest key; a running one continues from its cursor for
  // one full turn, like sst_host.c's slot cursor.
  function extendPass(pass, keys) {
    const cur = pass && pass.left ? pass.cur : 0;
    return { keys, at: pass && pass.left ? pass.at % keys.length : 0, left: keys.length, cur, end: cur };
  }
  // sst_host.c walks the live cache, so a key learned (or cleared) after a pass began is sent (or
  // skipped) when it lies ahead of the cursor within the turn. Moves a pass to the current key array
  // with the same cursor and end, so it does too, and recounts what is left of the token's own turn.
  function syncReplay(p, w) {
    if (w.chests) w.chests = remapPass(w.chests, sortedKeys(chestCache(p)));
    if (!w.flags) return;
    const keys = sortedKeys(teamCache(p));
    if (w.flags.keys === keys) return;
    w.flags = remapPass(w.flags, keys);
    if (w.cookie) w.doneLeft = span(keys, w.flags.cur, w.doneEnd, !w.doneMoved);
  }
  function remapPass(pass, keys) {
    if (pass.keys === keys) return pass;
    return { keys, at: lowerBound(keys, pass.cur), left: pass.left ? span(keys, pass.cur, pass.end, true) : 0, cur: pass.cur, end: pass.end };
  }
  // The keys in the circular key range [from, to); from === to is every key for a full turn, none otherwise.
  function span(keys, from, to, full) {
    const a = lowerBound(keys, from), b = lowerBound(keys, to);
    return from < to ? b - a : from > to ? keys.length - a + b : full ? keys.length : 0;
  }
  function lowerBound(keys, key) {
    let at = 0, hi = keys.length;
    while (at < hi) { const mid = (at + hi) >> 1; if (keys[mid] < key) at = mid + 1; else hi = mid; }
    return at;
  }
  function passNext(pass) {
    const key = pass.keys[pass.at++ % pass.keys.length];
    pass.left--; pass.cur = key + 1;
    return key;
  }
  // A running pass moves to the current key array on every pump (syncReplay), so a key learned
  // into a sorted cache is merged into a new array instead of re-sorting the whole cache: a
  // shuffled 1M-key sort took about 250 ms, once per drain while a teammate kept learning flags.
  function sortedKeys(cache) {
    const s = cache.sorted, add = cache.added;
    cache.added = null;
    if (s && add && s.length + add.length === cache.size) {
      add.sort((a, b) => a - b);
      const out = new Array(cache.size);
      for (let i = 0, j = 0, o = 0; o < out.length; o++) out[o] = j >= add.length || (i < s.length && s[i] < add[j]) ? s[i++] : add[j++];
      cache.sorted = out;
    } else if (!s || s.length !== cache.size) cache.sorted = [...cache.keys()].sort((a, b) => a - b);
    return cache.sorted;
  }
  function cacheAdd(cache, key, value) {
    if (cache.sorted && !cache.has(key)) (cache.added || (cache.added = [])).push(key);
    cache.set(key, value);
  }
  // sst_host.c forward(): a live FLAG forward to a teammate whose queue is at least half full (or
  // who is still owed earlier ones) is deferred as a key range; pump() later sends every cached key
  // in it, merged, as sender 0, at the replay's pace. Before, thousands of forwards (a teammate
  // re-announcing its flags after a restart) on top of a half-full replay passed TX_MAX and the
  // reader was released.
  function forwardFlag(o, key, out) {
    if (!o.flagDefer && o.sock.writableLength < TX_MAX / 2) { send(o, out); return; }
    const d = o.flagDefer || (o.flagDefer = { lo: key, hi: key });
    if (key < d.lo) d.lo = key;
    if (key > d.hi) d.hi = key;
  }
  function pump(p) {
    const s = p.sock;
    if (!s || s.destroyed || s.writableEnded) return;
    if (p.replay) pumpReplay(p);
    const d = p.flagDefer;
    if (!d || p.replay) return;
    const sys = { id: 0 }, cache = teamCache(p), keys = sortedKeys(cache);
    let lo = 0, hi = keys.length;
    while (lo < hi) { const mid = (lo + hi) >>> 1; if (keys[mid] < d.lo) lo = mid + 1; else hi = mid; }
    for (let i = lo; i < keys.length && keys[i] <= d.hi; i++) {
      if (s.writableLength >= TX_MAX / 2 || s.writableEnded) return; // resumed on 'drain'
      const key = keys[i], value = cache.get(key);
      d.lo = key + 1;
      if (value) send(p, forwarded(T.FLAG, sys, Buffer.from([key >>> 16, key & 0xff, (key >>> 8) & 0xff, value])));
    }
    if (p.flagDefer === d) p.flagDefer = null; // every cached key in the range is sent (a deleted one is skipped)
  }
  function pumpReplay(p) {
    const w = p.replay, s = p.sock;
    syncReplay(p, w);
    const room = () => s.writableLength < TX_MAX / 2 && !s.writableEnded;
    const sys = { id: 0 };
    while (w.chests.left && room()) {
      const index = passNext(w.chests), item = chestCache(p).get(index);
      if (item) send(p, forwarded(T.CHEST, sys, Buffer.concat([u16(index), u16(item)])));
    }
    if (w.chests.left || !room()) return;
    if (w.snapshot) {
      w.snapshot = false;
      for (const o of others(p)) if (o.team === p.team && o.pose && nowMs() - o.poseTime < 1000)
        send(p, forwarded(T.POSE, o, o.pose));
      for (const snap of pickupHost(p).snapshots(p.scene)) send(p, frame(T.PICKUP, snap));
    }
    const cache = teamCache(p);
    const done = () => { if (w.cookie && !w.doneLeft) { send(p, frame(T.WORLD_DONE, w.cookie)); w.cookie = null; } };
    done(); // an empty flag cache
    while (w.flags.left && room()) {
      const key = passNext(w.flags), value = cache.get(key);
      if (value) send(p, forwarded(T.FLAG, sys, Buffer.from([key >>> 16, key & 0xff, (key >>> 8) & 0xff, value])));
      if (w.cookie) { w.doneLeft--; w.doneMoved = true; done(); }
    }
    if (!w.flags.left && w.cookie) { w.doneLeft = 0; done(); } // never strand a token at the end of a pass
    if (p.replay === w && !w.chests.left && !w.snapshot && !w.flags.left) p.replay = null;
  }
  function others(p) { return [...room(p.room).players.values()].filter(o => o !== p && o.sock); }
  function forwarded(type, p, body) { return frame(type, u16(p.id), body); }
  // ---- optional object events, gated like sst_host.c (prop_eligible, prop_rate, prop_relay)
  function propPrune(r) {
    r.props.prune([...r.players.values()].filter(o => o.sock && o.scene.stage).map(o => ({ team: o.team, scene: o.scene })));
  }
  // sst_host.c pickup_prune: an area's receipts end only when no teammate remains in it. Only
  // stages valid for pickups (sst_pickup_scene_valid) occupy an area: one teammate whose SCENE stage
  // is valid there but not here (e.g. "F-00") made every prune a no-op, and 16 areas later every
  // claim was refused. The library keeps "invalid input clears nothing".
  function pickupPrune(r, team) {
    if (!r.pickups.has(team)) return;
    r.pickups.get(team).prune([...r.players.values()].filter(o => o.sock && o.team === team && propStageLength(o.scene.stage)).map(o => o.scene));
  }
  function poseValid(pose) {
    for (const off of [4, 8, 12, 24]) { const v = pose.readFloatLE(off); if (!Number.isFinite(v) || Math.abs(v) > 1000000) return false; }
    return true;
  }
  function pickupEligible(p, pickup, now) {
    return !!p.pose && p.pose.length === 36 && now >= p.poseTime && now - p.poseTime <= 5000 && poseValid(p.pose) &&
      p.pose.readUInt16LE(30) > 0 && !(p.pose[34] & 0xc0) && sameArea(p.scene, pickup.scene) && !bossStage(pickup.scene.stage);
  }
  // sst_host.c pickup_request: authenticated, per-peer ordered claims; a NEW commit goes to the
  // whole team in every area (including the collector's ACK); a DUPLICATE or a refusal only to the requester.
  function onPickup(p, body) {
    const pickup = pickupDecode(body);
    if (!pickup) throw new Fatal(FATAL[T.PICKUP]);
    if (!pickup.sequence || !pickupEligible(p, pickup, nowMs())) return;
    if (p.pickupLast) {
      const delta = (pickup.sequence - p.pickupLast.sequence) >>> 0;
      if (!delta) {
        if (!pickupKeyEqual(pickup, p.id, p.pickupLast, p.id) || pickup.item !== p.pickupLast.item) return;
      } else if (delta >= 0x80000000) return;
    }
    p.pickupLast = pickup;
    const { result, commit } = pickupHost(p).claim(p.id, pickup);
    // Never recorded (full area/table, no area slot, conflicting reward): only the claimer hears, so it
    // stops resending; its native collection is already kept.
    if (result === 'full' || result === 'invalid') { send(p, frame(T.PICKUP, pickupRefusalBody(pickup))); return; }
    if (result === 'duplicate') send(p, frame(T.PICKUP, pickupCommitBody(commit, true)));
    if (result !== 'new') return;
    const out = frame(T.PICKUP, pickupCommitBody(commit, false));
    for (const o of room(p.room).players.values()) if (o.sock && o.team === p.team) send(o, out);
  }
  function propEligible(p, prop, now) {
    if (!p.pose || p.pose.length !== 36 || now < p.poseTime || now - p.poseTime > PROP.FRESH_MS) return false;
    for (const off of [4, 8, 12, 24]) { const v = p.pose.readFloatLE(off); if (!Number.isFinite(v) || Math.abs(v) > 1000000) return false; }
    const ticks = (p.pose.readUInt32LE(0) - prop.poseTick) | 0;
    // A defeat DROP (0092) can trail the health-0/event pose: DROP only releases, so it skips health and 0x40.
    // BREAK too (the breaker dies or enters an event that tick): it is never retried. Same as sst_host.c.
    const drop = prop.phase === PROP.DROP || prop.phase === PROP.BREAK;
    return (drop || p.pose.readUInt16LE(30) > 0) && !(p.pose[34] & (drop ? 0x80 : 0xc0)) && ticks >= -45 && ticks <= 45 &&
      sameArea(p.scene, prop.scene) && !bossStage(prop.scene.stage);
  }
  function propRate(p, phase, now) { // THROW shares the 30/s carry allowance, BREAK/DROP the 16/s placement one
    if (!p.propRate || now < p.propRate.at || now - p.propRate.at >= 1000) p.propRate = { at: now, carries: 0, places: 0 };
    const place = phase === PROP.PLACE, limit = place ? 16 : 30;
    if ((place ? p.propRate.places : p.propRate.carries) >= limit) return false;
    if (place) p.propRate.places++; else p.propRate.carries++;
    return true;
  }
  function propRelay(p, type, prop, body, now) {
    const r = room(p.room);
    const v = r.props.arbitrate(p.team, p.id, prop, now);
    if (v.revoke) { // host-originated (sender 0) REVOKE to the losing contender
      const loser = r.players.get(v.revokeTo);
      if (loser && loser.sock) send(loser, forwarded(T.PROP_EVENT, { id: 0 }, v.revoke));
    }
    // Reliable live event, team and exact area; never enters the flag/chest/world caches.
    if (v.forward) for (const o of others(p)) if (o.team === p.team && sameArea(o.scene, p.scene)) send(o, forwarded(type, p, body));
  }

  // Ids wrap after 0xfff0 joins; skip any id a retained session still holds so a long-lived
  // relay never gives a newcomer the id of a live (or reconnectable) player.
  // Like sst_host.c, ids reserved for a recent session's rejoin are skipped too; only when
  // nothing else is free (the tiny maxId test hook) may a reserved id be handed out.
  function allocId() {
    const used = new Set([...sessions.values()].map(s => s.id));
    for (const reserve of [true, false]) {
      const taken = reserve ? new Set([...used, ...history.map(h => h.id)]) : used;
      for (let n = 0; n < maxId; n++) {
        const id = nextId;
        nextId = nextId >= maxId ? 1 : nextId + 1;
        if (!taken.has(id)) return id;
      }
    }
    return 0;
  }
  // A fresh connection: what sst_host.c's zeroed Peer slot starts with.
  function resetConnection(p) {
    p.scene = { stage: '', room: 0, layer: 0, entrance: 0 }; p.sceneBody = Buffer.from([0, 0, 0, 0]);
    p.pose = null; p.poseTime = 0; p.motionAt = 0; p.propRate = null; p.lastRequest = 0; p.pickupLast = null;
    p.replay = null; p.flagDefer = null;
    // sst_host.c starts every connection from a zeroed Peer: a new UDP offer, sequences, endpoint,
    // budget and spill state. The previous connection's token stops matching at once.
    udpForget(p);
    p.udpOffered = p.udpReady = p.udpSceneReady = false; p.udpAddress = null;
    p.udpRxSeq = p.udpProbeSeq = p.udpTxSeq = p.udpScene = p.udpCookie = p.udpProbe = 0;
    p.udpAt = p.udpProbeAt = 0; p.udpBudget = udpBudget();
    p.motionSpillAt = 0; p.motionSpillKey = 0n; p.motionSpillProbe = 0n; p.motionSpillProbing = false;
    p.poseSpillAt = new Map(); // sender id -> last budget-starved POSE spilled to this player over TCP
    p.tcpAddress = plainAddress(p.sock && p.sock.remoteAddress);
  }
  function onHello(sock, r) {
    // Check the version before parsing the rest so any other build (or a body too short to
    // carry one) gets a readable ERROR instead of a silent drop.
    const proto = r.b.length >= 2 ? r.u16() : -1;
    if (proto !== PROTO) {
      const sent = proto < 0 ? 'no protocol sent' : `you ${proto}`;
      sock.end(frame(T.ERROR, strBuf(`Update the mod: protocol mismatch (${sent}, relay ${PROTO})`)));
      return null;
    }
    // sst_host.c keeps the joiner's raw name bytes (rdstr) and re-sends them with str(): at most
    // SST_STR-1 bytes, cut on a code-point boundary. Keep the bytes, not a lossy decoded string.
    const nameBytes = Buffer.from(utf8Prefix(r.hstr(), 63)), name = nameBytes.toString('utf8');
    // The UI labels an empty Room as public: either spelling joins the same room (sst_host.c hello).
    // Room and team group byte-exact like sst_host.c's strcmp (nameKey), not by decoded text.
    const roomName = nameKey(r.hstr()) || 'public', teamRaw = r.hstr(), team = nameKey(teamRaw);
    // Teammates get the team's raw bytes like the name's (sst_host.c str()), not a re-encoded string:
    // invalid UTF-8 would otherwise turn into U+FFFD bytes the host never sends.
    const teamBytes = Buffer.from(utf8Prefix(teamRaw, 63));
    if (r.b.length - r.o !== 16) throw new Fatal(FATAL[T.HELLO]);
    const session = r.bytes(16).toString('hex');
    let p = sessions.get(session);
    if (p && p.room === roomName && p.team === team) {
      if (p.sock && p.sock !== sock) p.sock.destroy();  // reconnect replaces the old socket, keeps the id
      p.sock = sock;
      p.name = name; p.nameBytes = nameBytes; p.teamBytes = teamBytes;
      // The host starts the replacement from a zeroed connection (no scene, pose, rates or pickup
      // order) and prunes areas nobody occupies any more; the holder's object holds stay.
      resetConnection(p);
      const here = room(p.room);
      pickupPrune(here, p.team);
      propPrune(here);
      log(`reconnect #${p.id} ${name}`);
    } else {
      // sst_host.c hello(): the same session elsewhere is dropped, connection included. Leaving
      // only the player kept its socket open: a ghost that still relayed into its old room.
      if (p) { const old = p.sock; p.sock = null; leave(p); if (old && old !== sock) old.destroy(); }
      // sst_host.c hello(): refuse a fifth teammate before an id or rejoin record is spent.
      // A reconnect (same session, room and team) took the branch above and is never refused.
      const teammates = [...(rooms.get(roomName)?.players.values() || [])].filter(o => o.sock && o.team === team).length;
      if (teammates >= COOP_PLAYERS) { sock.end(frame(T.ERROR, strBuf(`Session full (${COOP_PLAYERS} players)`))); return null; }
      const kept = history.find(h => h.session === session && ![...sessions.values()].some(s => s.id === h.id));
      const id = kept ? kept.id : allocId();
      // "Session full" like sst_host.c: clients keep auto-reconnecting until a slot frees.
      if (!id) { sock.end(frame(T.ERROR, strBuf('Session full (relay has no free player slots)'))); return null; }
      if (!kept) history[nextHistory++ % 32] = { session, id };
      p = { id, name, nameBytes, room: roomName, team, teamBytes, session, sock };
      restoreTeam(roomName, team);
      teamActive(roomName, team);
      resetConnection(p);
      sessions.set(session, p);
      const here = room(roomName);
      // The relay cannot reject a wrong Room or Team (any name opens a new room), so the guest
      // lands online but alone. Point the operator at the likely typo.
      const elsewhere = [...rooms].filter(([n, r]) => n !== roomName && r.players.size).map(([n]) => `"${n}"`);
      const teams = [...new Set([...here.players.values()].map(o => o.team))].filter(t => t !== team);
      here.players.set(p.id, p);
      log(`join #${p.id} ${name} room="${roomName}" team="${team}"`);
      if (here.players.size === 1 && elsewhere.length)
        log(`note: #${p.id} is alone in room "${roomName}" while ${elsewhere.slice(0, 4).join(', ')} has players; Room is case-sensitive, check spelling`);
      if (teams.length)
        log(`note: #${p.id} team "${team}" differs from ${teams.map(t => `"${t}"`).join(', ')} in this room; players see only their own team`);
    }
    const list = others(p);
    // Like sst_host.c hello(): an empty legacy list, then a JOIN per peer. A room holds any number of
    // teams, and the client rejects (finally) a WELCOME listing more than 16 players.
    send(p, frame(T.WELCOME, u16(p.id), Buffer.from([0])));
    // sst_host.c hello(): a fresh random UDP token right after WELCOME, private to this connection.
    if (udpSock) {
      let token = null;
      try { token = crypto.randomBytes(16); } catch { /* no secure randomness: no UDP offer */ }
      if (token) {
        p.udpToken = token; p.udpOffered = true;
        udpTokens.set(token.toString('hex'), p);
        send(p, frame(UDP.OFFER, token));
      }
    }
    // Like sst_host.c hello(): each peer's scene (and UDP epoch), then its pose if fresh (any area),
    // so the joiner has presence before the first streamed sample or WORLD_REQUEST snapshot.
    for (const o of list) {
      send(p, frame(T.PLAYER_JOIN, u16(o.id), strBuf(o.nameBytes, 63), strBuf(o.teamBytes, 63)));
      send(p, forwarded(T.SCENE, o, o.sceneBody));
      if (o.udpSceneReady) send(p, udpContext(o));
      if (o.team === p.team && o.pose && nowMs() - o.poseTime < 1000) send(p, forwarded(T.POSE, o, o.pose));
    }
    for (const o of list) send(o, frame(T.PLAYER_JOIN, u16(p.id), strBuf(p.nameBytes, 63), strBuf(p.teamBytes, 63)));
    return p;
  }

  function leave(p) {
    const r = rooms.get(p.room);
    if (!r || r.players.get(p.id) !== p) return;
    r.players.delete(p.id);
    sessions.delete(p.session);
    p.replay = null;
    udpForget(p);
    for (const o of r.players.values()) send(o, frame(T.PLAYER_LEAVE, u16(p.id)));
    pickupPrune(r, p.team);
    r.props.release(p.id);
    propPrune(r);
    teamIdle(p.room, p.team);
    log(`leave #${p.id} ${p.name}`);
  }

  // ---- optional UDP movement (sst_host.c receive_udp/forward). TCP stays the authority: identity,
  // scenes, liveness and every reliable event; UDP only carries replaceable POSE/MOTION samples.
  const alive = p => !!(p.sock && !p.sock.destroyed && !p.sock.writableEnded);
  function udpForget(p) {
    if (p.udpToken && udpTokens.get(p.udpToken.toString('hex')) === p) udpTokens.delete(p.udpToken.toString('hex'));
    p.udpToken = null; p.udpOffered = false;
  }
  function udpContext(o) { return frame(UDP.SCENE, u16(o.id), u32(o.udpCookie), u32(o.udpScene)); }
  // sst_host.c udp_live: probed endpoint, confirmed over TCP, current epoch, heard within 1.5 s.
  function udpLive(p, now) {
    return p.udpReady && p.udpSceneReady && !!p.udpAddress && now - p.udpAt < UDP.TIMEOUT && alive(p);
  }
  // Only ever to the endpoint a token-bearing probe from the TCP peer's address established.
  function udpSend(to, type, body) {
    to.udpTxSeq = (to.udpTxSeq + 1) >>> 0;
    const out = udpPack(to.udpToken, to.udpTxSeq, type, body);
    if (!out || !udpSock || !to.udpAddress) return false;
    // dgram send throws synchronously (bad port, closed socket); a throw here must never stop the relay.
    try { udpSock.send(out, to.udpAddress.port, to.udpAddress.address, () => {}); } catch { return false; }
    return true;
  }
  // sst_host.c udp_share: the senders sharing `to`'s downlink bucket (teammates in its area whose
  // movement can arrive by UDP), at least 1. See sst_udp_spend_share.
  function udpShare(to) {
    let k = 0;
    for (const o of room(to.room).players.values())
      if (o !== to && alive(o) && o.team === to.team && o.udpSceneReady && sameArea(o.scene, to.scene)) k++;
    return k || 1;
  }
  // sst_host.c pose_spill: a starved budget spills one POSE per sender per SST_UDP_POSE_SPILL_MS to TCP.
  function poseSpill(to, from, now) {
    const at = to.poseSpillAt.get(from) || 0;
    if (at && now >= at && now - at < UDP.POSE_SPILL_MS) return false;
    if (to.poseSpillAt.size >= 64 && !to.poseSpillAt.has(from)) to.poseSpillAt.clear(); // bounded
    to.poseSpillAt.set(from, now);
    return true;
  }
  // sst_host.c motion_spill: one MOTION per SST_UDP_MOTION_SPILL_MS, rotating through actor keys.
  function motionSpill(to, body, now) {
    const off = 1 + body[0] + 2;
    if (!body.length || off + 8 > body.length || now < to.motionSpillAt || now - to.motionSpillAt < UDP.MOTION_SPILL_MS) return false;
    const key = BigInt(body.readUInt32LE(off)) | BigInt(body.readUInt32LE(off + 4)) << 32n;
    if (key <= to.motionSpillKey) {
      if (!to.motionSpillProbing) { to.motionSpillProbing = true; to.motionSpillProbe = key; return false; }
      if (key !== to.motionSpillProbe) return false;
    }
    to.motionSpillAt = now; to.motionSpillKey = key; to.motionSpillProbing = false;
    return true;
  }
  // sst_host.c forward() for POSE/MOTION. `receivers` are the TCP recipients. A sample goes by UDP
  // to a UDP-live teammate unless it is a POSE that arrived over TCP (the sender's reliable 10 Hz
  // copy stays reliable); a starved budget falls back to the bounded spills, never to every sample.
  function forwardMovement(p, type, body, reliable, receivers) {
    const now = nowMs(), tcp = forwarded(type, p, body);
    for (const o of receivers) {
      if ((type === T.MOTION || !reliable) && p.udpSceneReady && o.team === p.team && udpLive(o, now)) {
        const live = Buffer.concat([u16(p.id), u32(p.udpScene), u32(o.udpScene), body]);
        if (udpSpendShare(o.udpBudget, now, UDP.HEADER + live.length, type === T.MOTION ? UDP.POSE_RESERVE : 0, udpShare(o))) {
          if (udpSend(o, type, live) && type === T.MOTION) o.motionSpillAt = now; // UDP still carries some
        } else if (type === T.POSE && o.sock.writableLength < TX_MAX / 4 && poseSpill(o, p.id, now)) send(o, tcp);
        else if (type === T.MOTION && o.sock.writableLength < TX_MAX / 4 && motionSpill(o, body, now)) send(o, tcp);
      } else send(o, tcp);
    }
  }
  function onPose(p, body, reliable) {
    if (body.length !== 36) throw new Fatal(FATAL[T.POSE]);
    p.pose = body; p.poseTime = nowMs();
    // Exact stage+room+layer like sst_host.c forward(); entrance is not area identity. A TCP pose
    // reaches every team in the area as before; a UDP pose (relay rooms may hold several teams)
    // reaches teammates only, so other teams still get the reliable copy and no converted stream.
    forwardMovement(p, T.POSE, body, reliable,
      others(p).filter(o => sameArea(o.scene, p.scene) && (reliable || o.team === p.team)));
  }
  function onMotion(p, body, reliable) {
    const r = new Reader(body);
    const area = { stage: r.hstr().toString('latin1'), room: r.u8(), layer: r.u8() };
    if (body.length - r.o !== 44) throw new Fatal(FATAL[T.MOTION]);
    const data = r.bytes(44), profile = data.readUInt16LE(12);
    if (!regularEnemies.has(profile) || data.readUInt16LE(2) !== profile ||
      data.readUInt16LE(0) === 0xffff || !/^[DF][^]{0,6}$/.test(area.stage) || // sst_motion_valid
      ['F403', 'F406'].includes(area.stage) || !sameArea(p.scene, area) || !motionEligible(p)) return;
    for (const offset of [14, 18, 22, 32, 36, 40]) {
      const v = data.readFloatLE(offset);
      if (!Number.isFinite(v) || Math.abs(v) > (offset >= 32 ? 1000 : 1e6)) return;
    }
    if (motionOwner(p, area, others(p)) !== p.id) return;
    p.motionAt = nowMs();
    // sst_host.c: a receiver with a 64 KiB TCP backlog misses MOTION unless UDP can carry it.
    const now = nowMs();
    forwardMovement(p, T.MOTION, body, reliable, others(p).filter(o => o.team === p.team && sameArea(o.scene, area) &&
      (o.sock.writableLength < 65536 || udpLive(o, now))));
  }
  // sst_host.c receive_udp. Cheap checks first (size, magic, token lookup, TCP peer address), then
  // sequence and CRC; nothing is logged or remembered for a datagram that fails them, and only a
  // probe answer (same size as the probe) ever goes back. Malformed movement is dropped, never fatal.
  function onDatagram(b, rinfo) {
    // Source port 0 cannot be answered (dgram send rejects it): drop before any state is written.
    if (!rinfo || !rinfo.port) return;
    if (b.length < UDP.HEADER || b.length > UDP.MAX || b.compare(MAGIC, 0, 4, 0, 4) !== 0) return;
    const p = udpTokens.get(b.toString('hex', 4, 20));
    if (!p || !p.udpOffered || !alive(p) || plainAddress(rinfo.address) !== p.tcpAddress) return;
    const type = b[24];
    if (!udpValid(b, type ? p.udpRxSeq : p.udpProbeSeq)) return;
    const body = b.subarray(UDP.HEADER), now = nowMs();
    if (!type) {
      if (body.length !== 4 || !body.readUInt32LE(0) || now - p.udpProbeAt < UDP.PROBE_GAP_MS) return;
      // An authenticated probe (re)establishes the endpoint: NAT rebinding moves it to the new port.
      p.udpProbeSeq = b.readUInt32LE(20); p.udpProbeAt = now; p.udpAt = now;
      p.udpAddress = { address: rinfo.address, port: rinfo.port }; p.udpProbe = body.readUInt32LE(0);
      udpSend(p, 0, Buffer.from(body));
    } else if ((type === T.POSE || type === T.MOTION) && p.udpSceneReady && body.length >= 4 &&
      body.readUInt32LE(0) === p.udpScene && p.udpAddress && rinfo.port === p.udpAddress.port) {
      const payload = Buffer.from(body.subarray(4));
      if (type === T.POSE && (!udpPoseValid(payload) ||
        (p.pose && ((payload.readUInt32LE(0) - p.pose.readUInt32LE(0)) | 0) <= 0))) return;
      if (type === T.MOTION && (payload.length < 1 || payload[0] >= 64 || payload.length !== payload[0] + 47 ||
        payload.subarray(1, 1 + payload[0]).includes(0))) return;
      p.udpRxSeq = b.readUInt32LE(20); p.udpAt = now;
      try { if (type === T.POSE) onPose(p, payload, false); else onMotion(p, payload, false); } catch { /* never fatal */ }
    }
  }

  function onFrame(state, type, body) {
    const r = new Reader(body);
    if (!state.p) {
      if (type !== T.HELLO) throw new Fatal('Expected join request');
      state.p = onHello(state.sock, r);
      if (state.p && state.joined) state.joined();
      return;
    }
    const p = state.p;
    switch (type) {
      case T.PING:
        if (body.length !== 4) throw new Fatal(FATAL[T.PING]);
        send(p, frame(T.PONG, body)); break;
      case UDP.READY: // the client heard probe echo `probe` (one of the last four), or 0: TCP fallback
        if (body.length === 4 && p.udpOffered) {
          const probe = body.readUInt32LE(0), behind = (p.udpProbe - probe) >>> 0;
          p.udpReady = !!probe && behind < 4 && nowMs() - p.udpAt < UDP.TIMEOUT;
          udpFeedback(p.udpBudget, p.udpReady, udpShare(p));
        }
        break;
      case UDP.SCENE: // the sender's scene barrier: publish its epoch and cookie to the room, itself included
        if (body.length === 4 && p.udpOffered) {
          p.udpCookie = body.readUInt32LE(0); p.udpSceneReady = true;
          const context = udpContext(p);
          for (const o of room(p.room).players.values()) if (o.sock) send(o, context);
        }
        break;
      case T.SCENE: {
        p.scene = { stage: r.hstr().toString('latin1'), room: r.u8(), layer: r.u8(), entrance: r.u8() };
        if (r.o !== body.length) throw new Fatal(FATAL[T.SCENE]);
        p.sceneBody = Buffer.from(body);
        p.pose = null; p.motionAt = 0;
        p.propRate = null;
        // A new UDP epoch: movement datagrams from the previous scene can no longer enter.
        p.udpScene = sceneSerial = (sceneSerial + 1) >>> 0; p.udpSceneReady = false;
        for (const o of others(p)) send(o, forwarded(T.SCENE, p, body));
        const here = room(p.room);
        // sst_host.c order: prune empty pickup areas, then this area's receipts as snapshots.
        pickupPrune(here, p.team);
        if (pickupHost(p).begin(p.scene))
          for (const snap of pickupHost(p).snapshots(p.scene)) send(p, frame(T.PICKUP, snap));
        // A holder's objects stay behind in the area it left; an arrival learns the settled
        // placements and tombstones (sender 0) that other occupants still see.
        here.props.release(p.id);
        propPrune(here);
        if (!bossStage(p.scene.stage))
          for (const snap of here.props.snapshots(p.team, p.scene)) send(p, forwarded(T.PROP_EVENT, { id: 0 }, snap));
        break;
      }
      case T.POSE: onPose(p, body, true); break;
      case T.SKEL: // optional streamed skeleton segment, opaque; same area, dropped under backpressure
        if (body.length < 7 || body.length > 510 || !p.pose) break;
        for (const o of others(p)) if (sameArea(o.scene, p.scene) && o.sock.writableLength < 6144) send(o, forwarded(T.SKEL, p, body));
        break;
      case T.FLAG: {
        if (body.length !== 4 || body[0] >= 16) throw new Fatal(FATAL[T.FLAG]);
        const kind = r.u8(), index = r.u16(), value = r.u8();
        if (flagIgnored(kind, index)) break;
        const key = (kind << 16) | index;
        const cache = teamCache(p);
        // OR-merge into the team cache; rebroadcast the merged byte only when it gained bits.
        const prev = cache.get(key) ?? 0, merged = prev | value;
        if (merged === prev) break;
        cacheAdd(cache, key, merged);
        markDirty(p.room, p.team);
        const out = forwarded(T.FLAG, p, Buffer.from([kind, body[1], body[2], merged]));
        for (const o of others(p)) if (o.team === p.team) forwardFlag(o, key, out); // paced, see forwardFlag
        break;
      }
      case T.WORLD_REQUEST: {
        if (body.length !== 0 && body.length !== 4 || body.length === 4 && !body.readUInt32LE(0))
          throw new Fatal(FATAL[T.WORLD_REQUEST]);
        requestWorld(p, body); // paced like sst_host.c catchup(); see pump()
        break;
      }
      case T.CHEST: {
        if (body.length !== 4) throw new Fatal(FATAL[T.CHEST]);
        const index = r.u16(), item = r.u16();
        if (!chestAllowed(index, item)) throw new Fatal('Unsupported chest reward');
        const cache = chestCache(p);
        // Uncatalogued items are advisory (receivers grant their own native item), so the first claim
        // cannot poison the reward. A claim never retires or suppresses scene switches.
        if (!cache.has(index)) {
          cacheAdd(cache, index, item);
          markDirty(p.room, p.team);
          // sst_chest_quest_flag depends on the location only, not on the item.
          if (index >= 4160 && questFlags.has(index - 4160) && teamCache(p).delete(index - 4160)) teamCache(p).sorted = null;
          for (const o of others(p)) if (o.team === p.team) send(o, forwarded(T.CHEST, p, body));
        }
        break;
      }
      case T.RESYNC:
        if (body.length) throw new Fatal(FATAL[T.RESYNC]);
        if (nowMs() - (p.lastRequest || 0) >= 1000) {
          p.lastRequest = nowMs();
          for (const o of others(p)) if (o.team === p.team) send(o, forwarded(type, p, body));
        }
        break;
      case T.ENEMY: {
        const stage = r.hstr().toString('latin1'), areaRoom = r.u8(), layer = r.u8();
        if (body.length - r.o !== 19 || body[body.length - 1] > 1) throw new Fatal(FATAL[T.ENEMY]);
        if (stage !== p.scene.stage || areaRoom !== p.scene.room || layer !== p.scene.layer) break;
        for (const o of others(p)) if (o.team === p.team && o.scene.stage === stage &&
          o.scene.room === areaRoom && o.scene.layer === layer) send(o, forwarded(type, p, body));
        break;
      }
      case T.MOTION: onMotion(p, body, true); break;
      case T.ANIM: { // optional enemy animation state (docs/enemy-animation-sync.md); never fatal
        const n = body.length ? body[0] : 0;
        if (n < 1 || n > 7 || body.length !== 1 + n + 2 + 41) break;
        const area = { stage: body.subarray(1, 1 + n).toString('latin1'), room: body[1 + n], layer: body[2 + n] };
        const data = body.subarray(3 + n), profile = data.readUInt16LE(12);
        // sst_anim_decode/sst_anim_valid, then the host's area and owner gates.
        if (!regularEnemies.has(profile) || data.readUInt16LE(2) !== profile || data.readUInt16LE(0) === 0xffff ||
          !animStageOk(area.stage) || data[24] > 4 || !sameArea(p.scene, area) || !motionEligible(p)) break;
        const clip = data.readUInt32LE(19);
        const frameAt = data.readFloatLE(25), length = data.readFloatLE(29), speed = data.readFloatLE(33);
        const rate = data.readFloatLE(37); // owner native AnmObj rate: 0 (unknown) or 0.25..4
        if (![frameAt, length, speed, rate].every(Number.isFinite) || Math.abs(speed) > 600) break;
        if (rate !== 0 && !(rate >= 0.25 && rate <= 4)) break;
        // clip 0 means unknown: frame, length, speed and rate must all be zero.
        if (clip ? !(length > 0 && length <= 65536 && frameAt >= 0 && frameAt <= length)
          : frameAt !== 0 || length !== 0 || speed !== 0 || rate !== 0) break;
        if (motionOwner(p, area, others(p)) !== p.id) break;
        // Host parity: dropped once the receiver's backlog reaches 8 KiB.
        for (const o of others(p)) if (o.team === p.team && sameArea(o.scene, area) && o.sock.writableLength < 8192)
          send(o, forwarded(T.ANIM, p, body));
        break;
      }
      case T.PICKUP: onPickup(p, body); break;
      case T.PROP:
      case T.PROPS_ALL: { // optional carried objects; malformed bodies are ignored, never fatal
        const prop = propDecode(body, false);
        if (!prop || (type === T.PROP && prop.key.profile !== PROP.PROFILE)) break;
        const now = nowMs();
        if (propEligible(p, prop, now) && propRate(p, prop.phase, now)) propRelay(p, type, prop, body, now);
        break;
      }
      case T.PROP_EVENT: { // optional object lifecycle; malformed bodies are ignored like unknown types
        const prop = propDecode(body, true);
        // PLACE/REVOKE on 0x36 are host-originated only; a peer cannot forge them.
        if (!prop || ![PROP.THROW, PROP.BREAK, PROP.DROP].includes(prop.phase)) break;
        const now = nowMs();
        if (propEligible(p, prop, now) && propRate(p, prop.phase === PROP.THROW ? PROP.CARRY : PROP.PLACE, now))
          propRelay(p, T.PROP_EVENT, prop, body, now);
        break;
      }
      default: break;  // unknown types are ignored, so newer clients can add optional messages
    }
  }

  // Connection accounting: every open accepted socket (joined or not) by its ipKey.
  const conn = { open: 0, preHello: 0, peak: 0, perIp: new Map(),
    refusedTotal: 0, refusedPerIp: 0, helloTimeouts: 0, dropped: 0 };
  // ERROR(reason), then a half-close. What the peer already sent (a real client's HELLO) is read
  // and discarded: closing with unread data sends a reset, and a Windows client then loses the
  // ERROR. The socket goes once the peer closes too, or after REFUSE_LINGER_MS regardless.
  // Refusals start "Session full" so the game keeps auto-reconnecting (sst_net.c rejected_retry).
  function refuse(sock, reason) {
    const linger = setTimeout(() => sock.destroy(), REFUSE_LINGER_MS);
    linger.unref();
    sock.on('close', () => clearTimeout(linger));
    sock.on('error', () => {});
    sock.on('data', () => {});
    sock.on('end', () => sock.destroy());
    sock.end(frame(T.ERROR, strBuf(reason)));
  }
  const server = net.createServer(sock => {
    const ip = ipKey(sock.remoteAddress);
    if (maxConnections && conn.open >= maxConnections) {
      conn.refusedTotal++;
      log(`refuse ${ip}: relay full (${conn.open} connections)`);
      refuse(sock, `Session full (relay at its ${maxConnections}-connection limit)`);
      return;
    }
    const fromIp = conn.perIp.get(ip) || 0;
    if (maxPerIp && fromIp >= maxPerIp) {
      conn.refusedPerIp++;
      log(`refuse ${ip}: ${fromIp} connections from this address`);
      refuse(sock, `Session full (${maxPerIp} connections from your address)`);
      return;
    }
    conn.open++; conn.preHello++; conn.peak = Math.max(conn.peak, conn.open);
    conn.perIp.set(ip, fromIp + 1);
    sock.setNoDelay(true);
    const state = { sock, p: null, buf: Buffer.alloc(0) };
    // Until a HELLO is accepted the connection holds a slot for at most helloTimeoutMs, however
    // slowly it trickles bytes (the 30 s idle timeout below resets on every byte). Like sst_host.c's
    // 5 s pre-join drop it closes without an ERROR, so a real client on a bad link just reconnects.
    let helloTimer = null;
    const joined = () => {
      if (!state.counted) return;
      state.counted = false; conn.preHello--;
      if (helloTimer) { clearTimeout(helloTimer); helloTimer = null; }
    };
    state.counted = true;
    state.joined = joined;
    if (helloTimeoutMs) helloTimer = setTimeout(() => {
      helloTimer = null;
      if (state.p || state.closing || sock.destroyed) return;
      conn.helloTimeouts++;
      log(`drop connection from ${ip}: no join request within ${helloTimeoutMs} ms`);
      state.closing = true;
      sock.destroy();
    }, helloTimeoutMs);
    sock.on('close', () => {
      joined();
      conn.open--;
      const n = (conn.perIp.get(ip) || 1) - 1;
      if (n) conn.perIp.set(ip, n); else conn.perIp.delete(ip);
    });
    // Silence means only nothing received. Node's socket.setTimeout also restarts on every write the
    // kernel accepts, so a player whose path blacked out (or whose PC vanished) while teammates kept
    // playing stayed in the room, a ghost with its pot and enemy-motion seat, until its send buffer
    // filled: minutes, not 30 s. tests/blackout_test.py.
    const idle = setTimeout(() => {
      if (state.p && state.p.sock === sock) log(`drop #${state.p.id} ${state.p.name}: nothing received for ${idleTimeoutMs / 1000} s`);
      sock.destroy();
    }, idleTimeoutMs);
    idle.unref();
    sock.on('close', () => clearTimeout(idle));
    sock.on('data', chunk => {
      idle.refresh();
      if (state.closing || sock.writableEnded) return; // refused or released: nothing more is read
      state.buf = Buffer.concat([state.buf, chunk]);
      let type = -1;
      try {
        while (state.buf.length >= 4) {
          const len = state.buf.readUInt32LE(0);
          type = -1;
          if (len < 1 || len > MAX_FRAME) throw new Fatal('Invalid packet size');
          if (state.buf.length < 4 + len) break;
          type = state.buf[4];
          const body = state.buf.subarray(5, 4 + len);
          state.buf = state.buf.subarray(4 + len);
          onFrame(state, type, body);
          if (sock.destroyed || sock.writableEnded) return;
        }
      } catch (e) {
        // Like sst_host.c fail(): ERROR(reason), then close. Clients treat it as final.
        const why = e instanceof Fatal ? e.message : FATAL[type] || 'Invalid packet size';
        log(`drop connection: ${why} (${e.message})`);
        state.closing = true;
        sock.end(frame(T.ERROR, strBuf(why)), () => sock.destroy());
      }
    });
    sock.on('drain', () => { if (state.p && state.p.sock === sock) pump(state.p); });
    sock.on('close', () => { if (state.p && state.p.sock === sock) { state.p.sock = null; leave(state.p); } });
    sock.on('error', () => {});
  });
  // Node's own hard cap (server.maxConnections) closes at accept without a word: it only bites when
  // refused sockets that never take their ERROR pile up during REFUSE_LINGER_MS.
  if (maxConnections) server.maxConnections = maxConnections * 2 + 64;
  server.on('drop', () => { conn.dropped++; });
  // The UDP movement socket shares the TCP port and address. It is optional like the C host's: when
  // it cannot bind, no UDP_OFFER goes out and every player moves over TCP.
  let udpSettled = Promise.resolve(false);
  server.on('listening', () => {
    // listen() only handles bind errors. A later server error (accept EMFILE under a connection
    // flood) with no listener would be thrown and end every room; log it and keep serving.
    server.on('error', e => log(`server error: ${e.code || e.message}`));
    if (!udp) return;
    const { port, address, family } = server.address();
    udpSettled = new Promise(resolve => {
      const s = dgram.createSocket(family === 'IPv6' ? 'udp6' : 'udp4');
      s.once('error', e => {
        udpError = e;
        log(`UDP ${port} unavailable (${e.code || e.message}); movement uses TCP`);
        try { s.close(); } catch { /* not bound */ }
        resolve(false);
      });
      s.bind(port, address, () => {
        s.removeAllListeners('error');
        s.on('error', () => {}); // a send to a vanished endpoint must not stop the relay
        s.on('message', onDatagram);
        s.unref();               // TCP keeps the relay alive; UDP never holds it open alone
        if (!server.listening) { s.close(); resolve(false); return; }
        udpSock = s; udpError = null;
        resolve(true);
      });
    });
  });
  server.on('close', () => {
    flushState();
    if (sweepTimer) { clearInterval(sweepTimer); sweepTimer = null; }
    if (udpSock) { try { udpSock.close(); } catch { /* already closed */ } udpSock = null; }
  });
  return {
    server, rooms,
    // Writes every team with unsaved progress now (the CLI calls it on SIGINT/SIGTERM/SIGHUP).
    flushState,
    // Read-only sizes of the relay's retained state (tests bound them after disconnect storms).
    stats() {
      let players = 0, teams = 0, flags = 0;
      for (const r of rooms.values()) {
        players += r.players.size;
        teams += new Set([...r.teams.keys(), ...r.chests.keys(), ...r.pickups.keys()]).size;
        for (const t of r.teams.values()) flags += t.size;
      }
      return { rooms: rooms.size, players, teams, flags, sessions: sessions.size, udpTokens: udpTokens.size, history: history.length,
        // Connection limits: open sockets (joined or not), those still before a HELLO, distinct
        // addresses, the high-water mark, and what was refused, timed out or dropped since start.
        connections: conn.open, preHello: conn.preHello, addresses: conn.perIp.size, peakConnections: conn.peak,
        refusedTotal: conn.refusedTotal, refusedPerIp: conn.refusedPerIp, helloTimeouts: conn.helloTimeouts, dropped: conn.dropped,
        limits: { maxConnections, maxPerIp, helloTimeoutMs },
        // The optional state directory: files, bytes, and loads/writes/rejected/expired/evicted/failures.
        state: store ? store.stats() : null };
    },
    // Resolves once the UDP socket bound (true) or failed (false); clients connecting earlier get no offer.
    get udpReady() { return udpSettled; },
    get udpError() { return udpError; },
    get udpPort() { return udpSock ? udpSock.address().port : 0; },
    // server.listen plus the UDP bind: resolves { port, udp } once both are settled.
    listen(port = 0, host = '0.0.0.0') {
      return new Promise((resolve, reject) => {
        const fail = e => reject(e);
        server.once('error', fail);
        server.listen(port, host, () => {
          server.removeListener('error', fail);
          udpSettled.then(ok => resolve({ port: server.address().port, udp: ok }));
        });
      });
    },
  };
}

// ---- first-session connectivity self-check (`node server/relay.js --selftest [PORT]`).
// Binds TCP and UDP on the port the in-game host uses, proves both answer on this PC over loopback,
// and prints what to forward. It cannot see the router or the public address.
// Address scope for first-session advice. Pure: no lookups, nothing is sent.
const SCOPE_TEXT = {
  public: 'public internet address',
  private: 'home network (LAN) address',
  shared: 'VPN (such as Tailscale) or carrier-grade NAT range 100.64.0.0/10',
  'link-local': 'link-local: no address from the router (DHCP failed)',
  loopback: 'this PC only (loopback)',
  reserved: 'reserved or special-purpose address',
  'ipv6-global': 'public IPv6 address',
  'ipv6-ula': 'private IPv6 (ULA) address',
  'ipv6-link-local': 'IPv6 link-local address',
  'ipv6-loopback': 'this PC only (IPv6 loopback)',
  invalid: 'not an IP address',
};
function addressScope(ip) {
  ip = String(ip || '').trim().replace(/^\[(.*)\]$/, '$1');
  if (net.isIPv4(ip)) {
    const [a, b] = ip.split('.').map(Number);
    if (a === 127) return 'loopback';
    if (a === 10 || (a === 172 && b >= 16 && b <= 31) || (a === 192 && b === 168)) return 'private';
    if (a === 100 && b >= 64 && b <= 127) return 'shared';
    if (a === 169 && b === 254) return 'link-local';
    if (a === 0 || a >= 224 || ip.startsWith('192.0.0.') || (a === 198 && (b === 18 || b === 19))) return 'reserved';
    return 'public';
  }
  const v = ip.replace(/%.*$/, '').toLowerCase();
  if (net.isIPv6(v)) {
    const mapped = /^::ffff:(\d+\.\d+\.\d+\.\d+)$/.exec(v);
    if (mapped) return addressScope(mapped[1]);
    if (v === '::1') return 'ipv6-loopback';
    if (/^fe[89ab]/.test(v)) return 'ipv6-link-local';
    if (/^f[cd]/.test(v)) return 'ipv6-ula';
    if (/^[23]/.test(v)) return 'ipv6-global';
    return 'reserved';
  }
  return 'invalid';
}
// What the router's WAN address (from its status page) and the public address (from any
// "what is my IP" site) say about hosting. Both are typed by the player; nothing is fetched.
function natVerdict(wan, pub, port = 7623) {
  wan = String(wan || '').trim(); pub = pub ? String(pub).trim() : '';
  const w = addressScope(wan), p = pub ? addressScope(pub) : null;
  const room = 'Use a launcher room code (Host & Play) or a VPN such as Tailscale instead.';
  if (w === 'invalid') return { verdict: 'invalid', text: `"${wan}" is not an IP address. Copy the WAN or Internet IPv4 address from the router status page.` };
  if (w.startsWith('ipv6')) return { verdict: 'ipv6', text: `${wan} is IPv6, but the in-game host listens on IPv4 only. Look for the router's IPv4 WAN address. ` +
    `If the router has none (IPv6-only or DS-Lite), you cannot host directly. ${room}` };
  // Routers show 0.0.0.0 or a DS-Lite address (192.0.0.0/29) when they have no IPv4 internet address of their own.
  if (wan === '0.0.0.0' || /^192\.0\.0\.[0-7]$/.test(wan)) return { verdict: 'ipv6', text: `The router's WAN address ${wan} means it ` +
    `has no IPv4 internet address of its own (IPv6-only or DS-Lite). The in-game host listens on IPv4 only, so you cannot host directly. ${room}` };
  if (w === 'shared') return { verdict: 'cgnat', text: `The router's WAN address ${wan} is in 100.64.0.0/10, the range ISPs use for carrier-grade NAT. ` +
    `Port forwarding cannot reach this PC. ${room} Some ISPs give a public IPv4 address on request.` };
  if (w === 'private') return { verdict: 'double-nat', text: `The router's WAN address ${wan} is private: another router or modem sits in front of it (double NAT). ` +
    `Forward the ports on both boxes, or put the modem in bridge mode. ${room}` };
  if (w !== 'public') return { verdict: 'invalid', text: `${wan} (${SCOPE_TEXT[w]}) is not a WAN address. Copy the WAN or Internet IPv4 address from the router status page.` };
  if (pub && p !== 'public') return { verdict: 'invalid', text: `${pub} (${SCOPE_TEXT[p]}) is not a public IPv4 address. Copy the IPv4 address a "what is my IP" site shows.` };
  if (pub && pub !== wan) return { verdict: 'cgnat', text: `The router's WAN address ${wan} differs from your public address ${pub}: ` +
    `your ISP uses carrier-grade NAT, or this PC browses through a VPN (turn it off and compare again). Port forwarding cannot reach this PC. ${room}` };
  return { verdict: 'public', text: `The router's WAN address ${wan} is public` + (pub ? ' and matches your public address' : '') +
    `, so port forwarding can work. Guests join ${wan}:${port}.` + (pub ? '' : ' Compare it with a "what is my IP" site to rule out carrier-grade NAT.') };
}
const ROUTER_FAIL = { cgnat: 'carrier-grade NAT', 'double-nat': 'double NAT', ipv6: 'a router without IPv4' };
function lanAddresses(interfaces = require('node:os').networkInterfaces()) {
  const v4 = [], v6 = [];
  for (const [name, list] of Object.entries(interfaces))
    for (const a of list || []) {
      if (a.internal) continue;
      const scope = addressScope(a.address);
      if (a.family === 'IPv4' || a.family === 4) v4.push({ address: a.address, name, scope });
      else if (scope === 'ipv6-global') v6.push({ address: a.address, name, scope });
    }
  return { v4, v6 };
}
// Advice lines about this PC's own addresses (selftest; separate for tests).
function addressAdvice({ v4, v6 }, port) {
  const out = [];
  out.push(`This PC's IPv4 address${v4.length === 1 ? '' : 'es'}: ` +
    (v4.length ? v4.map(a => `${a.address} (${a.name}, ${SCOPE_TEXT[a.scope]})`).join(', ') : 'none found'));
  const lan = v4.filter(a => a.scope === 'private'), pub = v4.filter(a => a.scope === 'public');
  const vpn = v4.some(a => a.scope === 'shared');
  if (pub.length) out.push(`NOTE: ${pub[0].address} is a public address on this PC itself: there is no router to forward. ` +
    `Allow TCP and UDP ${port} in the firewall and give guests ${pub[0].address}:${port}.`);
  else if (lan.length > 1) out.push('NOTE: several home network addresses. Forward to the one in the same range as your router ' +
    '(often 192.168.x.x). Others usually belong to Hyper-V, WSL, a virtual machine or a VPN.');
  else if (!lan.length && !vpn) out.push('NOTE: no home network IPv4 address found. Connect to the router (cable or Wi-Fi) first.');
  if (vpn) out.push('NOTE: a 100.64-100.127 address is usually a VPN such as Tailscale. ' +
    'Guests on the same VPN can join that address with no port forwarding.');
  if (v6.length && !pub.length) out.push('NOTE: this PC also has a public IPv6 address, but the in-game host listens on IPv4 only. Give guests an IPv4 address.');
  return out;
}
function bindError(kind, port, e) {
  if (e.code === 'EADDRINUSE')
    return `${kind} port ${port} is already in use. If the game is hosting (or a relay runs) on this PC, that is expected: ` +
      `stop it first, or check it from another PC with sst-network-check HOST:${port} ROOM TEAM --udp.`;
  if (e.code === 'EACCES') return `${kind} port ${port} needs other permissions or is reserved by the system; try another port.`;
  return `${kind} port ${port} could not be opened: ${e.message}`;
}
async function selftest({ port = 7623, host = '0.0.0.0', out = console.log, timeoutMs = 2000, wan = null, publicIp = null,
  interfaces = null } = {}) {
  const results = { tcp: false, udp: false, port };
  const relay = createRelay();
  const target = host === '0.0.0.0' ? '127.0.0.1' : host;
  out(`SST connectivity self-check (protocol ${PROTO}). Nothing leaves this PC.`);
  let bound;
  try {
    bound = await relay.listen(port, host);
  } catch (e) {
    out(`FAIL TCP: ${bindError('TCP', port, e)}`);
    return results;
  }
  port = results.port = bound.port;
  const probe = dgram.createSocket('udp4');
  try {
    // A real co-op join: WELCOME over TCP, and with UDP bound the relay's private UDP_OFFER token.
    const join = await new Promise(resolve => {
      const hello = Buffer.alloc(2); hello.writeUInt16LE(PROTO);
      const got = { welcome: false, token: null, sock: null };
      const sock = got.sock = net.connect(port, target, () =>
        sock.write(frame(T.HELLO, hello, strBuf('selftest'), strBuf('selftest'), strBuf(''), crypto.randomBytes(16))));
      let buf = Buffer.alloc(0);
      const done = () => { clearTimeout(timer); resolve(got); };
      const timer = setTimeout(done, timeoutMs);
      sock.on('data', d => {
        buf = Buffer.concat([buf, d]);
        while (buf.length >= 5 && buf.length >= 4 + buf.readUInt32LE(0)) {
          const len = buf.readUInt32LE(0), type = buf[4], body = buf.subarray(5, 4 + len);
          buf = buf.subarray(4 + len);
          if (type === T.WELCOME) got.welcome = true;
          if (type === UDP.OFFER && body.length === 16) got.token = Buffer.from(body);
          if (got.welcome && (got.token || !bound.udp)) return done();
        }
      });
      sock.on('error', done);
    });
    results.tcp = join.welcome;
    out(results.tcp ? `PASS TCP ${port}: listening on ${host} and a co-op handshake completed over ${target}.`
      : `FAIL TCP ${port}: listening, but a local connection got no co-op welcome. A local firewall or security tool may block it.`);
    if (!bound.udp) out(`WARN UDP: ${bindError('UDP', port, relay.udpError || new Error('not bound'))}`);
    else {
      // The relay's own movement path: an authenticated probe must come back as its same-size answer.
      const nonce = crypto.randomBytes(4).readUInt32LE(0) || 1, body = u32(nonce);
      results.udp = !!join.token && await new Promise(resolve => {
        const timer = setTimeout(() => { resolve(false); }, timeoutMs);
        probe.on('message', m => {
          if (m.length === UDP.HEADER + 4 && m[24] === 0 && m.subarray(4, 20).equals(join.token) &&
            m.readUInt32LE(25) === udpCrc(m) && m.readUInt32LE(UDP.HEADER) === nonce) { clearTimeout(timer); resolve(true); }
        });
        probe.on('error', () => { clearTimeout(timer); resolve(false); });
        probe.send(udpPack(join.token, 1, 0, body), port, target);
      });
      out(results.udp ? `PASS UDP ${port}: the relay answered a movement probe on this PC.`
        : `WARN UDP ${port}: bound, but no local probe answer came back. A local firewall may drop UDP; movement would use TCP.`);
    }
    if (join.sock) join.sock.destroy();
  } finally {
    try { probe.close(); } catch { /* never bound */ }
    await new Promise(r => relay.server.close(r));
  }
  for (const line of addressAdvice(interfaces ? lanAddresses(interfaces) : lanAddresses(), port)) out(line);
  out('To host over the internet, on your router forward to this PC:');
  out(`  TCP ${port} (required: join, progress, rewards, and movement fallback)`);
  out(`  UDP ${port} (optional: smoother movement, for the in-game host and this relay alike)`);
  out('Also allow the game (or node) through the PC firewall for both. Guests join PUBLIC-IP:' + port +
    ' with the same Room and Team. LAN guests use the LAN address above.');
  let routerFail = '';
  if (wan) {
    const v = natVerdict(wan, publicIp, port);
    results.nat = v.verdict;
    routerFail = ROUTER_FAIL[v.verdict] || '';
    out(`${v.verdict === 'public' ? 'PASS' : routerFail ? 'FAIL' : 'WARN'} ROUTER: ${v.text}`);
  } else {
    out('ROUTER: not checked. Open your router status page and note its WAN (Internet) IPv4 address, and the address a ' +
      '"what is my IP" site shows. Then run again with --wan WAN-IP --public PUBLIC-IP to spot carrier-grade NAT.' +
      (publicIp ? ' (--public alone is not enough: add --wan.)' : ''));
  }
  out('This check cannot test the port forward itself. Have a friend run ' +
    `sst-network-check YOUR-PUBLIC-IP:${port} ROOM TEAM --udp while you host. Testing your own public IP from this ` +
    'network often fails even when forwarding works (many routers lack NAT loopback), so it proves nothing.');
  results.ok = results.tcp && !routerFail;
  if (results.tcp && routerFail) out(`RESULT: FAIL (this PC is ready, but ${routerFail} blocks direct hosting; use a room code or VPN)`);
  else out(results.tcp ? 'RESULT: PASS (TCP ready' + (results.udp ? ', UDP ready)' : '; UDP unavailable, movement would use TCP)')
    : 'RESULT: FAIL (TCP is not usable on this port)');
  return results;
}

module.exports = { createRelay, selftest, PROTO, T, UDP, frame, strBuf, udpPack, udpCrc, COOP_PLAYERS, LIMITS, ipKey,
  STATE, stateFileName, nameKey, addressScope, natVerdict, lanAddresses, addressAdvice };

// `--name value`, `--name=value` or the environment variable; null when neither is given.
const CLI_LIMITS = [
  { flag: '--max-connections', env: 'SST_RELAY_MAX_CONNECTIONS', key: 'maxConnections', scale: 1, integer: true },
  { flag: '--max-per-ip', env: 'SST_RELAY_MAX_PER_IP', key: 'maxPerIp', scale: 1, integer: true },
  { flag: '--hello-timeout', env: 'SST_RELAY_HELLO_TIMEOUT', key: 'helloTimeoutMs', scale: 1000, integer: false },
  { flag: '--state-days', env: 'SST_RELAY_STATE_DAYS', key: 'stateDays', scale: 1, integer: true },
  { flag: '--state-max-files', env: 'SST_RELAY_STATE_MAX_FILES', key: 'stateMaxFiles', scale: 1, integer: true },
  { flag: '--state-max-mb', env: 'SST_RELAY_STATE_MAX_MB', key: 'stateMaxBytes', scale: 1024 * 1024, integer: true },
  { flag: '--state-interval', env: 'SST_RELAY_STATE_INTERVAL', key: 'stateIntervalMs', scale: 1000, integer: false },
];
function parseArgs(args, env = process.env) {
  const out = { help: false, selftest: false, positional: [], limits: {}, stateDir: null, wan: null, publicIp: null, error: null };
  const raw = {};
  for (let i = 0; i < args.length; i++) {
    const a = args[i];
    if (a === '--help' || a === '-h') out.help = true;
    else if (a === '--selftest') out.selftest = true;
    else if (a.startsWith('-')) {
      const [name, inline] = a.split(/=(.*)/s);
      const spec = CLI_LIMITS.find(c => c.flag === name);
      const ip = name === '--wan' || name === '--public';
      if (!spec && !ip && name !== '--state-dir') { out.error = `Unknown option "${a}". See --help.`; return out; }
      const value = inline !== undefined ? inline : args[++i];
      if (value === undefined) { out.error = `${name} needs a value. See --help.`; return out; }
      if (spec) raw[spec.key] = [name, value];
      else if (ip) {
        if (addressScope(value) === 'invalid') { out.error = `${name} needs an IP address, not "${value}".`; return out; }
        out[name === '--wan' ? 'wan' : 'publicIp'] = value;
      }
      else if (!value) { out.error = '--state-dir needs a directory. See --help.'; return out; }
      else out.stateDir = value;
    } else out.positional.push(a);
  }
  for (const c of CLI_LIMITS) {
    const [name, value] = raw[c.key] || (env[c.env] !== undefined && env[c.env] !== '' ? [c.env, env[c.env]] : []);
    if (name === undefined) continue;
    const n = Number(value);
    if (String(value).trim() === '' || !Number.isFinite(n) || n < 0 || (c.integer && !Number.isInteger(n)) || n * c.scale > 0x7fffffff) {
      out.error = `Invalid ${name} "${value}". Use ${c.integer ? 'a whole number' : 'a number of seconds'}, 0 for no limit.`;
      return out;
    }
    out.limits[c.key] = Math.round(n * c.scale);
  }
  if (out.stateDir === null && env.SST_RELAY_STATE_DIR) out.stateDir = env.SST_RELAY_STATE_DIR;
  return out;
}

module.exports.parseArgs = parseArgs;

if (require.main === module) {
  const opts = parseArgs(process.argv.slice(2));
  if (opts.help) {
    console.log('Usage: node server/relay.js [OPTIONS] [PORT]  run the relay on TCP+UDP PORT (default 7623, or $PORT)\n' +
      '       node server/relay.js --selftest [PORT]     check this PC can bind TCP+UDP PORT and print what to forward\n' +
      '         [--wan IP] [--public IP]                 also judge the router: its WAN IPv4 (status page) and the\n' +
      '                                                  address a "what is my IP" site shows; spots CGNAT/double NAT\n' +
      '\n' +
      'Options (each also read from an environment variable; 0 turns a limit off):\n' +
      `  --max-connections N   open TCP connections in total, joined or not (default ${LIMITS.maxConnections};\n` +
      '                        $SST_RELAY_MAX_CONNECTIONS)\n' +
      `  --max-per-ip N        open TCP connections from one IPv4 address or IPv6 /64, joined or not\n` +
      `                        (default ${LIMITS.maxPerIp}; $SST_RELAY_MAX_PER_IP)\n` +
      `  --hello-timeout SEC   seconds a new connection has to send its join request (default ${LIMITS.helloTimeoutMs / 1000};\n` +
      '                        $SST_RELAY_HELLO_TIMEOUT)\n' +
      'Over a connection limit the relay answers "Session full (...)" (the game retries); a connection\n' +
      'that sends no join request in time is closed.\n' +
      '\n' +
      'Saved team progress (off unless a directory is given; see docs/hosting.md):\n' +
      '  --state-dir DIR       keep each team\'s flags, chests and pickup receipts in DIR so a restart\n' +
      '                        does not lose them ($SST_RELAY_STATE_DIR)\n' +
      `  --state-interval SEC  write a changed team at most this often (default ${STATE.INTERVAL_MS / 1000}; also on\n` +
      '                        empty and on exit; $SST_RELAY_STATE_INTERVAL)\n' +
      `  --state-days N        delete a team file unused for N days (default ${STATE.DAYS}; $SST_RELAY_STATE_DAYS)\n` +
      `  --state-max-files N   keep at most N team files, oldest removed first (default ${STATE.MAX_FILES};\n` +
      '                        $SST_RELAY_STATE_MAX_FILES)\n' +
      `  --state-max-mb N      keep at most N MiB of team files (default ${STATE.MAX_BYTES / 1048576}; $SST_RELAY_STATE_MAX_MB)\n` +
      'Also: $HOST sets the listen address (default 0.0.0.0).');
    process.exit(0);
  }
  if (opts.error) { console.error(opts.error); process.exit(2); }
  const port = Number(opts.positional[0] ?? process.env.PORT ?? 7623);
  if (!Number.isInteger(port) || port < 0 || port > 65535) {
    console.error(`Invalid port "${opts.positional[0] ?? process.env.PORT}". Use a number from 1 to 65535.`);
    process.exit(2);
  }
  const host = process.env.HOST || '0.0.0.0';
  if (opts.selftest) {
    selftest({ port, host, wan: opts.wan, publicIp: opts.publicIp }).then(r => process.exit(r.ok ? 0 : 1), e => { console.error(e); process.exit(1); });
  } else {
    let relay;
    try {
      relay = createRelay({ log: m => console.log(new Date().toISOString(), m), ...opts.limits, stateDir: opts.stateDir });
    } catch (e) {
      console.error(`Cannot use the state directory "${opts.stateDir}": ${e.code || e.message}`);
      process.exit(2);
    }
    if (opts.stateDir) {
      // Save unsaved team progress before going; a crash loses at most the last write interval.
      for (const signal of ['SIGINT', 'SIGTERM', 'SIGHUP'])
        process.on(signal, () => { relay.flushState(); process.exit(0); });
    }
    relay.listen(port, host).then(({ port: bound, udp }) => {
      const { maxConnections, maxPerIp, helloTimeoutMs } = relay.stats().limits;
      console.log(`Skyward Sword Together relay on tcp://${host}:${bound} (protocol ${PROTO}, ` +
        (udp ? `UDP movement on udp://${host}:${bound})` : 'TCP only: UDP port unavailable)'));
      console.log(`Limits: ${maxConnections || 'unlimited'} connections, ${maxPerIp || 'unlimited'} per address, ` +
        `join within ${helloTimeoutMs ? helloTimeoutMs / 1000 + ' s' : 'the 30 s idle timeout'}.`);
      const state = relay.stats().state;
      console.log(state ? `Team progress is saved in ${state.dir} (${state.files} team file${state.files === 1 ? '' : 's'}).`
        : 'Team progress is kept in memory only (see --state-dir).');
      console.log(`Guests join this PC's address:${bound}. Over the internet, forward TCP ${bound}` +
        (udp ? ` and UDP ${bound} (optional; without it movement uses TCP).` : '.'));
    }, e => { console.error(bindError('TCP', port, e)); process.exit(1); });
  }
}
