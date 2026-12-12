// Seeded fuzz for the room worker (worker.mjs) with the same in-memory Cloudflare doubles as
// worker.test.mjs. An exception that escapes a Durable Object handler (or its concurrency callback)
// resets the object and drops every player in the room, so hostile input must never throw.
//
// Inputs: malformed HTTP (methods, paths, schemes, query, Origin, Upgrade/Authorization variants,
// oversize/streamed/invalid UTF-8 bodies), bad JSON to the internal create route, hostile
// WebSocket messages from guests and the host (sizes around every limit, bad ops/channels/close
// codes/reasons, invalid UTF-8, bad credit ACK JSON, non-binary values) and abrupt close/error.
// Invariants: no handler rejects and no uncaught exception; the worker's catch-all
// "relay_unavailable" never appears (the doubles never fail, so it would hide a TypeError);
// attachments stay under 16 KiB with pending bytes and credits within their bounds; no single
// operation blocks the event loop; a well-behaved host and guest keep exchanging data in every
// room whose host is not itself fuzzed; heapUsed stays bounded across rounds.
//
// Usage: node --no-warnings --experimental-loader ./test/cloudflare-loader.mjs test/worker_fuzz_test.mjs
//   [--seed N] [--cases N] [--long] [--seconds S] [--case N]
import assert from "node:assert/strict";
import { webcrypto } from "node:crypto";
import { serialize, setFlagsFromString } from "node:v8";
import { runInNewContext } from "node:vm";
import worker, { RoomRelay } from "../worker.mjs";

setFlagsFromString("--expose-gc");
const gc = runInNewContext("gc");
const argv = process.argv.slice(2);
const arg = (name, fallback) => { const i = argv.indexOf(name); return i >= 0 && argv[i + 1] !== undefined ? Number(argv[i + 1]) : fallback; };
const LONG = argv.includes("--long");
const SEED = arg("--seed", 0x524f4f4d) >>> 0;
const ONLY = arg("--case", -1);
const CASES = arg("--cases", LONG ? Infinity : 150);
const SECONDS = arg("--seconds", LONG ? 600 : Infinity);
const OP_MAX_MS = 250;
const MAX_DATA = 32768, MAX_PENDING = 256 * 1024, MAX_CREDITS = 512;
// The host socket holds every guest's share plus a control reserve (worker.mjs HOST_*).
const HOST_PENDING = 3 * MAX_PENDING + 16 * 111, HOST_CREDITS = 1024, ENTRY = 14;
const OPEN = 1, DATA = 2, CLOSE = 3;

const failures = [];
let current = "";
function fail(what) { failures.push(`${what} (seed ${SEED}, ${current})`); console.error(`FAIL: ${failures.at(-1)}`); }
process.on("uncaughtException", e => { fail(`uncaught exception: ${e?.stack || e}`); process.exit(1); });
process.on("unhandledRejection", e => { fail(`unhandled rejection: ${e?.stack || e}`); process.exit(1); });

// ---- deterministic PRNG (mulberry32), one stream per case
function rng(seed) {
  let a = seed >>> 0;
  const next = () => {
    a = (a + 0x6d2b79f5) >>> 0; let t = a;
    t = Math.imul(t ^ (t >>> 15), t | 1); t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
  return {
    next, int: n => Math.floor(next() * n), range: (lo, hi) => lo + Math.floor(next() * (hi - lo + 1)),
    chance: p => next() < p, pick: l => l[Math.floor(next() * l.length)],
    bytes: n => { const b = new Uint8Array(n); for (let i = 0; i < n; i++) b[i] = Math.floor(next() * 256); return b; },
  };
}
const caseSeed = (seed, n) => (Math.imul(seed ^ 0x9e3779b9, 0x85ebca6b) ^ Math.imul(n + 1, 0xc2b2ae35)) >>> 0;

// ---- Cloudflare doubles (as worker.test.mjs), recording bound violations instead of throwing
// inside the worker's own try blocks, where an assertion would be swallowed.
if (!globalThis.crypto) globalThis.crypto = webcrypto;
const NativeResponse = globalThis.Response;
globalThis.Response = class extends NativeResponse {
  constructor(body, options = {}) {
    super(body, options.status === 101 ? { ...options, status: 200 } : options);
    if (options.status === 101) Object.defineProperty(this, "status", { value: 101 });
    this.webSocket = options.webSocket;
  }
};
class Socket {
  readyState = 1; sent = []; closes = []; attachment = null;
  send(value) { if (this.readyState !== 1) throw new Error("closed"); this.sent.push(typeof value === "string" ? value : new Uint8Array(value)); }
  close(code, reason) {
    if (this.readyState === 3) return;
    // workerd: code 1000 or 3000-4999 (1001-1014 too for a server), reason at most 123 UTF-8 bytes.
    if (code !== undefined && !(code >= 1000 && code <= 4999)) throw new TypeError(`invalid close code ${code}`);
    if (reason !== undefined && new TextEncoder().encode(reason).length > 123) throw new TypeError("close reason too long");
    this.readyState = 3; this.closes.push({ code, reason });
  }
  serializeAttachment(value) {
    const size = serialize(value).length;
    if (size > 16384) fail(`attachment of ${size} bytes`);
    const host = value?.role === "host";
    if (value && (value.pending > (host ? HOST_PENDING : MAX_PENDING) || value.pending < 0)) fail(`pending ${value.pending} out of bounds`);
    if (value?.credits instanceof Uint8Array && (value.credits.length % ENTRY || value.credits.length > (host ? HOST_CREDITS : MAX_CREDITS) * ENTRY)) fail("credit list over its bound");
    if (value && typeof value.credits === "string" && atob(value.credits).length > MAX_CREDITS * 10) fail("credit list over its bound");
    this.attachment = structuredClone(value);
  }
  deserializeAttachment() { return structuredClone(this.attachment); }
}
globalThis.WebSocketPair = class { constructor() { this[0] = new Socket(); this[1] = new Socket(); } };
class Context {
  queue = Promise.resolve(); sockets = []; tags = new Map(); values = new Map(); alarm = null;
  storage = {
    get: async key => structuredClone(this.values.get(key)),
    put: async (key, value) => { this.values.set(key, structuredClone(value)); },
    setAlarm: async at => { this.alarm = at; },
    deleteAll: async () => { this.values.clear(); },
  };
  // An exception escaping this callback resets the whole object in workerd.
  blockConcurrencyWhile(fn) {
    const result = this.queue.then(fn);
    this.queue = result.catch(e => fail(`exception escaped blockConcurrencyWhile: ${e?.stack || e}`));
    return result;
  }
  acceptWebSocket(ws, tags) { this.sockets.push(ws); this.tags.set(ws, tags); }
  getWebSockets(tag) { return this.sockets.filter(ws => !tag || this.tags.get(ws).includes(tag)); }
  getTags(ws) { return this.tags.get(ws) || []; }
}
function environment() {
  const rooms = new Map();
  const env = { ROOMS_ENABLED: "true", CREATE_LIMITER: { limit: async () => ({ success: true }) },
    CREATE_GLOBAL_LIMITER: { limit: async () => ({ success: true }) }, CONNECT_LIMITER: { limit: async () => ({ success: true }) } };
  env.ROOMS = { idFromName: name => name, get: name => {
    if (!rooms.has(name)) { const ctx = new Context(); rooms.set(name, { ctx, room: new RoomRelay(ctx, env) }); }
    return { fetch: request => rooms.get(name).room.fetch(request) };
  } };
  return { env, rooms };
}

// Every handler call goes through here: no rejection, no catch-all, no long block.
async function call(label, fn) {
  const t = performance.now();
  let result;
  try { result = await fn(); } catch (e) { fail(`${label} threw: ${e?.stack || e}`); return null; }
  const ms = performance.now() - t;
  if (ms > OP_MAX_MS) fail(`${label} blocked ${ms.toFixed(0)} ms`);
  if (result instanceof NativeResponse && result.status === 503) {
    const body = await result.clone().text();
    if (/relay_unavailable|room_create_failed/.test(body)) fail(`${label}: catch-all ${result.status} ${body}`);
  }
  return result;
}

// ---- inputs
const enc = new TextEncoder();
const uriSafe = text => encodeURIComponent(text.toWellFormed());
const CODE_ALPHABET = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
const HOSTILE = ["\ud800", "\udfff", "\u0000", "é", "😀", "%00", "%2F", "..", "__proto__", "constructor", "‮", " ", "\r\n"];
function hostileText(r, max = 80) {
  let s = "";
  for (let i = r.range(0, 8); i > 0; i--) s += r.chance(0.5) ? r.pick(HOSTILE) : String.fromCharCode(r.int(0x80));
  if (r.chance(0.1)) s += "x".repeat(r.pick([63, 64, 65, 123, 124, 300, 5000]));
  return s.slice(0, r.chance(0.9) ? max : 10000);
}
function body(r) {
  switch (r.int(9)) {
    case 0: return undefined;
    case 1: return "{}";
    case 2: return " {} \n";
    case 3: return "x".repeat(r.pick([255, 256, 257, 4096]));
    case 4: return r.bytes(r.range(1, 300));                                   // invalid UTF-8 likely
    case 5: return new Uint8Array([0xef, 0xbb, 0xbf, 0x7b, 0x7d]);              // BOM + {}
    case 6: { // many small chunks, past the limit
      const n = r.range(1, 400);
      return new ReadableStream({ start(c) { for (let i = 0; i < n; i++) c.enqueue(new Uint8Array([0x20])); c.close(); } });
    }
    case 7: return new ReadableStream({ pull(c) { c.error(new Error("client reset")); } });
    default: return JSON.stringify({ [hostileText(r, 20)]: hostileText(r, 20) });
  }
}
function randomRequest(r, code) {
  const scheme = r.chance(0.9) ? "https" : r.pick(["http", "wss", "ftp"]);
  const paths = ["/api/rooms", `/r/${code}/host`, `/r/${code}/join`, `/r/${code.toLowerCase()}/join`, "/r/AAAAAA/join",
    `/r/${code}/host/`, "/_create", "//api/rooms", "/api/rooms/", `/r/${code}`, "/", "/%2e%2e/api/rooms",
    `/r/${Array.from({ length: 6 }, () => r.pick(CODE_ALPHABET)).join("")}/${r.pick(["host", "join", "x"])}`];
  let path = r.pick(paths);
  if (r.chance(0.1)) path += "?" + uriSafe(hostileText(r, 20));
  if (r.chance(0.05)) path += "#frag";
  const method = r.pick(["GET", "GET", "POST", "POST", "PUT", "DELETE", "OPTIONS", "PATCH"]);
  const headers = new Headers();
  if (r.chance(0.6)) headers.set("Upgrade", r.pick(["websocket", "WebSocket", "WEBSOCKET", "websocket, h2c", "", "h2c"]));
  if (r.chance(0.5)) headers.set("Authorization", r.pick([`Bearer ${"a".repeat(64)}`, `Bearer ${"A".repeat(64)}`, "Bearer ", "bearer x",
    `Bearer ${"0".repeat(63)}`, `Bearer ${"0".repeat(65)}`, `Basic ${btoa("a:b")}`, uriSafe(hostileText(r, 40))]));
  if (r.chance(0.08)) headers.set("Origin", r.pick(["https://evil.example", "null", ""]));
  if (r.chance(0.2)) headers.set("CF-Connecting-IP", r.pick(["1.2.3.4", "::1", "", "x".repeat(500)]));
  let init = { method, headers };
  if (method !== "GET" && method !== "HEAD") {
    const b = body(r);
    if (b !== undefined) init = { ...init, body: b, duplex: "half" };
  }
  try { return new Request(`${scheme}://relay.example${path}`, init); } catch { return new Request(`https://relay.example${path}`, { method: "GET" }); }
}
function createMeta(r, code) { // the internal /_create body: valid, then damaged
  const now = Date.now();
  const valid = { code, host_hash: "ab".repeat(32), expires_at_ms: now + 1000 };
  return r.pick([
    () => "null", () => "[]", () => "\"x\"", () => "42", () => "true", () => "{",
    () => JSON.stringify({ ...valid, code: r.chance(0.5) ? code.toLowerCase() : 7 }),
    () => JSON.stringify({ ...valid, host_hash: null }), () => JSON.stringify({ ...valid, expires_at_ms: 1e300 }),
    () => JSON.stringify({ ...valid, expires_at_ms: "soon" }), () => JSON.stringify({ code: { toString: 1 } }),
    () => JSON.stringify({ __proto__: valid }), () => JSON.stringify(valid), () => "x".repeat(300),
  ])();
}
function mux(op, channel, payload = new Uint8Array()) {
  const bytes = new Uint8Array(5 + payload.length); bytes[0] = op;
  new DataView(bytes.buffer).setUint32(1, channel >>> 0, true); bytes.set(payload, 5); return bytes;
}
function wrap(r, bytes) { // the same bytes as various ArrayBuffer views
  switch (r.int(5)) {
    case 0: return bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength);
    case 1: { const big = new Uint8Array(bytes.length + 7); big.set(bytes, 3); return big.subarray(3, 3 + bytes.length); }
    case 2: return new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    case 3: return bytes.length % 2 ? bytes : new Uint16Array(bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength));
    default: return bytes;
  }
}
const unwrap = frame => ({ nonce: Buffer.from(frame.subarray(0, 8)).toString("hex"), body: frame.subarray(8) });
function size(r) { return r.pick([0, 1, 4, 5, 6, 7, 8, 100, 103, 104, MAX_DATA - 1, MAX_DATA, MAX_DATA + 1, MAX_DATA + 5, MAX_DATA + 6, 70000]); }
function ackText(r, ws) {
  const pending = ws.sent.filter(f => typeof f !== "string");
  const real = pending.length ? unwrap(r.pick(pending)).nonce : "0".repeat(16);
  return r.pick([
    () => JSON.stringify({ ack: real }), () => JSON.stringify({ ack: real.toUpperCase() }), () => JSON.stringify({ ack: real, x: 1 }),
    () => JSON.stringify({ ack: real.slice(1) }), () => JSON.stringify({ ack: 5 }), () => JSON.stringify([real]), () => "null",
    () => JSON.stringify(real), () => "{\"ack\":\"" + real + "\"", () => "x".repeat(r.pick([64, 65, 100000])),
    () => "\ud800".repeat(r.range(1, 40)), () => "é".repeat(33), () => JSON.stringify({ __proto__: { ack: real } }), () => "",
  ])();
}

// ---- one room: a good host and guest plus fuzzed guests (and sometimes a fuzzed host)
async function goodExchange(f, r) {
  // Host -> good guest and back, each acknowledged; a revoked or stalled room fails here.
  const payload = r.bytes(r.range(1, 64)), before = f.guest.sent.length;
  await call("host DATA", () => f.room.webSocketMessage(f.host, mux(DATA, f.guestChannel, payload)));
  const got = f.guest.sent.slice(before).map(unwrap).find(x => Buffer.from(x.body).equals(Buffer.from(payload)));
  if (!got) { fail("the good guest stopped receiving the host's data"); return false; }
  await ackAll(f, f.guest);
  const back = r.bytes(r.range(1, 64)), hostBefore = f.host.sent.length;
  await call("guest DATA", () => f.room.webSocketMessage(f.guest, back));
  const echo = f.host.sent.slice(hostBefore).map(unwrap).find(x => Buffer.from(x.body).equals(Buffer.from(mux(DATA, f.guestChannel, back))));
  if (!echo) { fail("the host stopped receiving the good guest's data"); return false; }
  return true;
}
async function ackAll(f, ws) { // a prompt reader: acknowledges everything still unacknowledged
  for (const frame of ws.sent.splice(0)) if (typeof frame !== "string")
    await call("ack", () => f.room.webSocketMessage(ws, JSON.stringify({ ack: unwrap(frame).nonce })));
}
async function runCase(n) {
  const r = rng(caseSeed(SEED, n));
  current = `case ${n}`;
  const f = environment();
  const created = await call("create", () => worker.fetch(new Request("https://relay.example/api/rooms", { method: "POST" }), f.env));
  if (!created || created.status !== 201) { fail(`room creation failed: ${created?.status}`); return; }
  f.meta = await created.json();
  Object.assign(f, f.rooms.get(f.meta.code));
  const connect = async (role, headers = {}) => {
    const auth = role === "host" ? { Authorization: "Bearer " + f.meta.host_token } : {};
    const res = await call(`connect ${role}`, () => worker.fetch(new Request(`https://relay.example/r/${f.meta.code}/${role}`,
      { headers: { Upgrade: "websocket", ...auth, ...headers } }), f.env));
    return res && res.status === 101 ? f.ctx.sockets.at(-1) : null;
  };
  f.host = await connect("host");
  f.guest = await connect("join");
  if (!f.host || !f.guest) { fail("good host/guest could not connect"); return; }
  f.guestChannel = new DataView(f.host.sent.at(-1).buffer).getUint32(9, true);
  await ackAll(f, f.host);
  const hostFuzzed = r.chance(0.2); // a fuzzed host may legitimately revoke the room
  const fuzzGuests = [];
  for (let step = r.range(5, 40); step > 0; step--) {
    const op = r.int(hostFuzzed ? 11 : 10);
    if (op === 0) { // public HTTP surface
      const res = await call("fetch", () => worker.fetch(randomRequest(r, f.meta.code), f.env));
      if (res && res.status === 101) fuzzGuests.push(f.ctx.sockets.at(-1));
    } else if (op === 1) { // the internal create route, reachable through any stub
      await call("_create", () => f.room.fetch(new Request("https://room.internal/_create", { method: "POST", body: createMeta(r, f.meta.code) })));
      const fresh = environment(), stub = fresh.env.ROOMS.get("ZZZZZZ");
      await call("_create fresh", () => stub.fetch(new Request("https://room.internal/_create", { method: "POST", body: createMeta(r, "ZZZZZZ") })));
    } else if (op === 2) { // another guest (may find the room full)
      const ws = await connect("join", r.chance(0.2) ? { Upgrade: "WebSocket" } : {});
      if (ws) fuzzGuests.push(ws);
    } else if (op <= 5 && fuzzGuests.length) { // a fuzzed guest's message
      const ws = r.pick(fuzzGuests);
      let message;
      switch (r.int(6)) {
        case 0: message = ackText(r, ws); break;
        case 1: case 2: message = wrap(r, r.bytes(Math.min(size(r), r.chance(0.8) ? 2048 : 70000))); break;
        case 3: message = r.pick([null, undefined, 42, {}, [], new Blob(["x"]), Symbol.iterator.description]); break;
        case 4: message = hostileText(r, 200); break;
        default: message = new ArrayBuffer(0);
      }
      await call("guest message", () => f.room.webSocketMessage(ws, message));
    } else if (op === 6 && fuzzGuests.length) { // abrupt end of a fuzzed guest, then late input
      const ws = r.pick(fuzzGuests);
      if (r.chance(0.5)) ws.readyState = 3;
      await call("guest close", () => r.chance(0.5) ? f.room.webSocketClose(ws, 1006, "", false) : f.room.webSocketError(ws, new Error("reset")));
      if (r.chance(0.5)) await call("late message", () => f.room.webSocketMessage(ws, r.bytes(8)));
    } else if (op === 7) { // a burst at the rate limit from one fuzzed guest (closes only that guest)
      const ws = fuzzGuests.at(-1);
      // The good host acknowledges as frames arrive; one that stops reading revokes the room by design.
      if (ws) for (let i = r.range(1, 600); i > 0 && ws.readyState === 1; i--) {
        await call("burst", () => f.room.webSocketMessage(ws, r.bytes(r.range(1, 32))));
        if (r.chance(0.9)) await ackAll(f, f.host);
      }
    } else if (op === 8) await call("alarm", () => f.room.alarm());
    else if (op === 10) { // the host itself misbehaves
      const channel = r.pick([0, f.guestChannel, 0xffffffff, r.int(1e6), ...fuzzGuests.map(ws => Number(f.ctx.getTags(ws).find(t => t.startsWith("channel:"))?.slice(8)) || 0)]);
      let payload = r.bytes(Math.min(size(r), 2048));
      const kind = r.int(4);
      if (kind === 0) { // CLOSE with hostile codes and reasons
        const code = r.pick([0, 999, 1000, 1004, 1005, 1006, 1007, 1015, 2999, 3000, 4999, 5000, 65535]);
        const reason = r.chance(0.5) ? enc.encode(hostileText(r, 120)) : r.bytes(r.range(0, 110));
        payload = new Uint8Array(2 + reason.length); new DataView(payload.buffer).setUint16(0, code, true); payload.set(reason, 2);
      }
      const message = kind === 3 ? ackText(r, f.host) : wrap(r, mux(r.pick([0, OPEN, DATA, CLOSE, 255]), channel, payload));
      await call("host message", () => f.room.webSocketMessage(f.host, message));
    }
    await ackAll(f, f.host);
    for (const ws of fuzzGuests) if (r.chance(0.5)) await ackAll(f, ws);
    if (!hostFuzzed && f.guest.readyState === 1 && !(await goodExchange(f, r))) return;
    await ackAll(f, f.guest);
  }
  if (!hostFuzzed && (f.host.readyState !== 1 || f.guest.readyState !== 1)) fail("a good host or guest was disconnected by another guest's input");
}

// ---- directed regressions
const regressions = [
  { name: "the internal create route answers 400 to non-object JSON and non-string fields", async run() {
    // worker.mjs admit(): JSON.parse("null") left meta null and meta.code threw out of
    // blockConcurrencyWhile, which resets the Durable Object (every room socket on it).
    for (const text of ["null", "42", "\"code\"", "true", '{"code":{"toString":1}}', '{"code":"ABCDEF","host_hash":{"toString":1}}']) {
      const f = environment(), stub = f.env.ROOMS.get("ABCDEF");
      const res = await stub.fetch(new Request("https://room.internal/_create", { method: "POST", body: text }));
      assert.equal(res.status, 400, `${text}: ${res.status}`);
      assert.deepEqual(await res.json(), { error: "invalid_metadata" });
    }
  } },
  { name: "credit bookkeeping stays cheap with 1000 host frames outstanding", async run() {
    // worker.mjs send()/acknowledge(): every frame rebuilt a Set of hex strings over all
    // outstanding credits (and spread/map-converted the list): about 3.5 ms per frame to a host
    // with 511 credits and 1.5 ms per unmatched ACK, against a host allowance of 1536 frames/s.
    // Three open guests: data frames also tally every guest's share of the host list.
    const room = Object.create(RoomRelay.prototype), ws = new Socket(), peers = [1, 2, 3].map(() => new Socket());
    room.ctx = { getWebSockets: () => peers, getTags: peer => [`channel:${peers.indexOf(peer) + 1}`] };
    ws.serializeAttachment({ role: "host", channel: 0, credits: new Uint8Array(0), pending: 0, closed: false });
    const payload = new Uint8Array(20);
    for (let i = 0; i < 900; i++) assert.ok(room.send(ws, payload, 1 + i % 3, true));
    let t = performance.now();
    for (let i = 0; i < 100; i++) assert.ok(room.send(ws, payload, 1 + i % 3, true));
    const send = (performance.now() - t) / 100;
    t = performance.now();
    for (let i = 0; i < 100; i++) assert.equal(room.acknowledge(ws, JSON.stringify({ ack: "0123456789abcdef" })), false);
    const ack = (performance.now() - t) / 100;
    assert.ok(send < 0.6 && ack < 0.3, `per frame ${send.toFixed(3)} ms, per unmatched ACK ${ack.toFixed(3)} ms at 1000 credits`);
    // An ACK still releases exactly its own frame.
    const frame = ws.sent[123], nonce = Buffer.from(frame.subarray(0, 8)).toString("hex"), before = ws.deserializeAttachment();
    assert.equal(room.acknowledge(ws, JSON.stringify({ ack: nonce })), true);
    assert.equal(room.acknowledge(ws, JSON.stringify({ ack: nonce })), false);
    assert.equal(ws.deserializeAttachment().pending, before.pending - frame.length);
  } },
  { name: "three guests at their full message rate do not push the host over its own limit", async run() {
    // worker.mjs webSocketMessage(): host ACKs counted toward the host's 3 x 512 messages/s, so
    // the ACKs owed for three guests' allowed traffic used the whole allowance and the host's
    // next own message revoked the room. Each host ACK answers a frame the Worker sent.
    const f = environment();
    const created = await worker.fetch(new Request("https://relay.example/api/rooms", { method: "POST" }), f.env);
    const meta = await created.json(), { ctx, room } = f.rooms.get(meta.code);
    const join = async role => {
      await worker.fetch(new Request(`https://relay.example/r/${meta.code}/${role}`, { headers: { Upgrade: "websocket",
        ...(role === "host" ? { Authorization: "Bearer " + meta.host_token } : {}) } }), f.env);
      return ctx.sockets.at(-1);
    };
    const host = await join("host"), guests = [await join("join"), await join("join"), await join("join")];
    const ackHost = async () => { for (const frame of host.sent.splice(0)) await room.webSocketMessage(host, JSON.stringify({ ack: unwrap(frame).nonce })); };
    await ackHost();
    const realNow = Date.now, wall = realNow() + 5000;
    Date.now = () => wall; // one rate window for everyone
    try {
      for (let i = 0; i < 512; i++) for (const g of guests) { await room.webSocketMessage(g, Uint8Array.from([i & 0xff])); await ackHost(); }
      await room.webSocketMessage(host, mux(DATA, 1, Uint8Array.from([1])));
      assert.equal(host.readyState, 1, `host closed: ${JSON.stringify(host.closes)}`);
      assert.equal(room.meta.revoked, false);
      for (const g of guests) assert.equal(g.readyState, 1);
    } finally { Date.now = realNow; }
  } },
];

// ---- main
const t0 = Date.now();
if (ONLY < 0) for (const reg of regressions) {
  current = reg.name;
  try { await reg.run(); console.log(`ok  ${reg.name}`); } catch (e) { fail(`${reg.name}: ${e.message}`); }
}
gc(); gc();
const baseline = process.memoryUsage().heapUsed;
let peak = baseline, n = ONLY >= 0 ? ONLY : 0, cases = 0;
const last = ONLY >= 0 ? ONLY + 1 : CASES, deadline = Date.now() + SECONDS * 1000;
while (n < last && Date.now() < deadline) {
  await runCase(n++); cases++;
  if (cases % 200 === 0) {
    gc(); gc();
    const h = process.memoryUsage().heapUsed; peak = Math.max(peak, h);
    if (h - baseline > 64 * 1024 * 1024) fail(`heapUsed grew ${((h - baseline) / 1048576).toFixed(1)} MiB`);
    if (LONG && cases % 5000 === 0) console.log(`${cases} cases, ${((Date.now() - t0) / 1000).toFixed(0)} s, heap ${(h / 1048576).toFixed(1)} MiB`);
  }
}
console.log(`worker_fuzz_test: seed ${SEED}, ${cases} cases, ${((Date.now() - t0) / 1000).toFixed(1)} s, heap ${(baseline / 1048576).toFixed(1)} -> peak ${(peak / 1048576).toFixed(1)} MiB`);
if (failures.length) { console.error(`worker_fuzz_test: ${failures.length} failure(s); seed ${SEED}`); process.exit(1); }
console.log("worker_fuzz_test: OK");
