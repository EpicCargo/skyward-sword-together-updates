// SST room transport only. Native C host remains the gameplay/protocol authority.
import { DurableObject } from "cloudflare:workers";

const CODE_ALPHABET = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
const CODE_RE = /^[ABCDEFGHJKLMNPQRSTUVWXYZ23456789]{6}$/;
const TTL_MS = 6 * 60 * 60 * 1000;
// The Worker stamps a room's expiry on its own clock and the Durable Object checks it on another
// (a different isolate, often another machine; the wall clock can also step backwards). Allow that
// much skew above the TTL so a Worker clock ahead of the object's does not fail room creation.
const CLOCK_SKEW_MS = 60 * 1000;
const MAX_DATA = 32768;
const MAX_GUESTS = 3; // the host plus 3 guests: SST_COOP_PLAYERS in the client
// Unacknowledged Worker -> client frames. A guest socket carries one channel: 256 KiB and 512
// frames. The host socket carries every guest's channel. There each guest may use those same
// limits for its own channel, and is guaranteed 256 KiB and 248 frames whatever the other guests
// do. Shares belong to the host's three guest slots, not to channels: frames a departed guest left
// unacknowledged stay charged to its slot, and the next guest to take that slot inherits them, so
// leave/rejoin churn spends only its own slot. A guest over its share is closed alone instead of
// revoking the room. OPEN/CLOSE have a reserve beyond the data shares and never take a slot's
// unused guaranteed share: only a host that stops acknowledging altogether exhausts it. Every
// limit is fixed: memory is bounded.
const MAX_PENDING = 256 * 1024, MAX_CREDITS = 512;
const HOST_GUEST_PENDING = MAX_PENDING, HOST_GUEST_CREDITS = 248; // guaranteed per guest
const HOST_DATA_PENDING = MAX_PENDING + (MAX_GUESTS - 1) * HOST_GUEST_PENDING; // 768 KiB
const HOST_DATA_CREDITS = MAX_CREDITS + (MAX_GUESTS - 1) * HOST_GUEST_CREDITS; // 1008
const CONTROL_CREDITS = 16, CONTROL_BYTES = 8 + 5 + 2 + 96; // nonce + mux header + close code/reason
const HOST_PENDING = HOST_DATA_PENDING + CONTROL_CREDITS * CONTROL_BYTES, HOST_CREDITS = HOST_DATA_CREDITS + CONTROL_CREDITS;
// Credit entry: 8-byte nonce, u16 frame size, u32 owner (the guest channel of a DATA frame, 0 for
// OPEN/CLOSE and guest sockets). Raw bytes in the attachment: the
// host's 1024 entries are 14336 bytes, under Cloudflare's 16 KiB attachment limit.
const ENTRY = 14;
// Per-socket rate limit per second. The host socket multiplexes every guest's channel (data and
// credit acknowledgements), so its allowance scales with the guests it can serve.
const RATE_MESSAGES = 512, RATE_BYTES = 1024 * 1024;
const encoder = new TextEncoder();
const decoder = new TextDecoder("utf-8", { fatal: true });
const OPEN = 1, DATA = 2, CLOSE = 3;

function json(status, error, extra = {}) {
  return new Response(JSON.stringify(error ? { error, ...extra } : extra), {
    status, headers: { "content-type": "application/json", "cache-control": "no-store", "x-content-type-options": "nosniff" },
  });
}
function random(n) { return crypto.getRandomValues(new Uint8Array(n)); }
function hex(bytes) { return Array.from(bytes, b => b.toString(16).padStart(2, "0")).join(""); }
async function digest(text) { return hex(new Uint8Array(await crypto.subtle.digest("SHA-256", encoder.encode(text)))); }
function equal(a, b) {
  if (typeof a !== "string" || typeof b !== "string" || a.length !== b.length) return false;
  let different = 0; for (let i = 0; i < a.length; i++) different |= a.charCodeAt(i) ^ b.charCodeAt(i);
  return different === 0;
}
function binary(value) {
  if (value instanceof ArrayBuffer) return new Uint8Array(value);
  if (ArrayBuffer.isView(value)) return new Uint8Array(value.buffer, value.byteOffset, value.byteLength);
  return null;
}
function mux(op, channel, payload = new Uint8Array()) {
  const result = new Uint8Array(5 + payload.length); result[0] = op;
  new DataView(result.buffer).setUint32(1, channel, true); result.set(payload, 5); return result;
}
function closePayload(code, reason) {
  const text = encoder.encode(reason).slice(0, 96), body = new Uint8Array(2 + text.length);
  new DataView(body.buffer).setUint16(0, code, true); body.set(text, 2); return body;
}
function validClose(code) { return code === 1000 || code === 1001 || code === 1002 || code === 1003 || (code >= 1007 && code <= 1014) || (code >= 3000 && code <= 4999); }
function credits(state) {
  const value = state.credits;
  if (value instanceof Uint8Array) {
    if (value.length % ENTRY || value.length > HOST_CREDITS * ENTRY) throw new Error("invalid credits");
    return value;
  }
  // An attachment written before per-guest shares: base64 of 10-byte entries without a channel.
  // Plain loops, not spread/map (those cost about half a millisecond per call).
  const raw = atob(value || "");
  if (raw.length % 10 || raw.length > MAX_CREDITS * 10) throw new Error("invalid credits");
  const list = new Uint8Array(raw.length / 10 * ENTRY);
  for (let i = 0, at = 0; i < raw.length; i += 10, at += ENTRY) for (let k = 0; k < 10; k++) list[at + k] = raw.charCodeAt(i + k);
  return list;
}
// Offset of an 8-byte nonce in a credit list, or -1. Bytes, not hex strings: building a hex Set
// per frame cost milliseconds at 512 credits, at up to 1536 frames per second.
function nonceAt(list, nonce) {
  next: for (let at = 0; at < list.length; at += ENTRY) {
    for (let k = 0; k < 8; k++) if (list[at + k] !== nonce[k]) continue next;
    return at;
  }
  return -1;
}
function setState(ws, state) { ws.serializeAttachment(state); }
function readState(ws) { try { return ws.deserializeAttachment(); } catch { return null; } }
function sockets(ctx, role) { return ctx.getWebSockets(role).filter(ws => ws.readyState === 1 && !readState(ws)?.closed); }
function stop(ws, code, reason) {
  try { const state = ws.deserializeAttachment(); if (state) { state.closed = true; setState(ws, state); } } catch { /* metadata may be unavailable after close */ }
  try { ws.close(code, reason); } catch { /* no payload or credentials logged */ }
}
async function smallBody(request, max = 256) {
  if (!request.body) return "";
  const reader = request.body.getReader(); let size = 0, pieces = [];
  for (;;) {
    const { done, value } = await reader.read(); if (done) break;
    size += value.length; if (size > max) { await reader.cancel(); throw new Error("body too large"); }
    pieces.push(value);
  }
  const bytes = new Uint8Array(size); let at = 0; for (const piece of pieces) { bytes.set(piece, at); at += piece.length; }
  return decoder.decode(bytes);
}
async function limited(env, binding, request, prefix) {
  if (!env[binding]?.limit) return false; // service remains closed without configured abuse controls
  const actor = request.headers.get("CF-Connecting-IP") || "local";
  const { success } = await env[binding].limit({ key: prefix + await digest(actor) }); return success;
}

export default {
  async fetch(request, env) {
    try {
      if (env.ROOMS_ENABLED !== "true") return json(503, "rooms_disabled");
      const url = new URL(request.url);
      if (url.protocol !== "https:" || request.headers.has("Origin") || url.search) return json(403, "request_not_allowed");
      if (url.pathname === "/api/rooms") {
        if (request.method !== "POST") return json(405, "method_not_allowed");
        let body;
        try { body = (await smallBody(request)).trim(); }
        catch (error) { return error?.message === "body too large" ? json(413, "body_too_large") : json(400, "empty_body_required"); }
        if (body && body !== "{}") return json(400, "empty_body_required");
        // Per-network first: a source already over its own budget must not keep
        // spending the shared per-location creation budget of everyone else.
        if (!await limited(env, "CREATE_LIMITER", request, "create:") ||
            !env.CREATE_GLOBAL_LIMITER?.limit || !(await env.CREATE_GLOBAL_LIMITER.limit({ key: "rooms" })).success) return json(429, "create_rate_limited");
        for (let attempt = 0; attempt < 8; attempt++) {
          const code = Array.from(random(6), b => CODE_ALPHABET[b & 31]).join("");
          const token = hex(random(32)), expires = Date.now() + TTL_MS;
          const stub = env.ROOMS.get(env.ROOMS.idFromName(code));
          const result = await stub.fetch(new Request("https://room.internal/_create", {
            method: "POST", body: JSON.stringify({ code, host_hash: await digest(token), expires_at_ms: expires }),
          }));
          if (result.status === 409) continue;
          if (result.status !== 201) return json(503, "room_create_failed");
          const base = `wss://${url.host}/r/${code}`;
          return json(201, null, { version: 1, code, host_token: token, expires_at_ms: expires,
            host_url: base + "/host", join_url: base + "/join", max_guests: MAX_GUESTS, max_data_bytes: MAX_DATA,
            credit_ack: true, envelope_bytes: 8 });
        }
        return json(503, "room_codes_busy");
      }
      const match = /^\/r\/([ABCDEFGHJKLMNPQRSTUVWXYZ23456789]{6})\/(host|join)$/.exec(url.pathname);
      if (!match) return json(404, "not_found");
      if (request.method !== "GET") return json(405, "method_not_allowed");
      if (request.headers.get("Upgrade")?.toLowerCase() !== "websocket") return json(426, "websocket_required");
      if (match[2] === "host" && !/^Bearer [0-9a-f]{64}$/.test(request.headers.get("Authorization") || "")) return json(401, "host_auth_required");
      if (!await limited(env, "CONNECT_LIMITER", request, "connect:")) return json(429, "connect_rate_limited");
      return await env.ROOMS.get(env.ROOMS.idFromName(match[1])).fetch(request);
    } catch { return json(503, "relay_unavailable"); }
  },
};

export class RoomRelay extends DurableObject {
  constructor(ctx, env) {
    super(ctx, env);
    this.revocationPending = false;
    this.ready = ctx.blockConcurrencyWhile(async () => { this.meta = await ctx.storage.get("meta"); });
  }
  async fetch(request) {
    await this.ready;
    return this.ctx.blockConcurrencyWhile(() => this.admit(request));
  }
  belongs(ws) {
    const instance = this.meta?.room_instance;
    if (!instance) return true; // Existing pre-instance rooms retain their v1 lifecycle.
    let state;
    try { state = ws.deserializeAttachment(); } catch { state = null; }
    if (state?.room_instance !== undefined) return state.room_instance === instance;
    // Closing sockets can lose their attachment; accepted tags retain the room
    // identity. A callback from an expired incarnation cannot affect a new room.
    try { return this.ctx.getTags(ws).includes(`room:${instance}`); } catch { return false; }
  }
  activeSockets(role) { return sockets(this.ctx, role).filter(ws => this.belongs(ws)); }
  async admit(request) {
    const url = new URL(request.url);
    if (url.pathname === "/_create" && request.method === "POST") {
      if (this.meta && Date.now() >= this.meta.expires_at_ms) {
        // Alarm retries are finite. An expired room whose cleanup never completed
        // must not hold its code and metadata forever: reclaim it before reuse.
        await this.revoke("Room expired"); await this.ctx.storage.deleteAll(); this.meta = null;
      }
      if (this.meta) return json(409, "code_exists");
      let meta; try { meta = JSON.parse(await smallBody(request)); } catch { return json(400, "invalid_metadata"); }
      // Strings only: JSON null/scalars or {"code":{"toString":1}} must not throw out of
      // blockConcurrencyWhile (that resets the object and every socket on it).
      if (typeof meta?.code !== "string" || typeof meta.host_hash !== "string" ||
          !CODE_RE.test(meta.code) || !/^[0-9a-f]{64}$/.test(meta.host_hash) || !Number.isSafeInteger(meta.expires_at_ms) ||
          meta.expires_at_ms <= Date.now() || meta.expires_at_ms > Date.now() + TTL_MS + CLOCK_SKEW_MS) return json(400, "invalid_metadata");
      const initialized = { code: meta.code, host_hash: meta.host_hash, created_at_ms: Date.now(), expires_at_ms: meta.expires_at_ms,
        revoked: false, connected: false, room_instance: hex(random(16)) };
      // Secure cleanup before storing any room/auth metadata. If the metadata write
      // fails (even after an ambiguous commit), its expiry alarm is already durable.
      // Publish active in-memory state only after both storage operations succeed.
      await this.ctx.storage.setAlarm(initialized.expires_at_ms);
      await this.ctx.storage.put("meta", initialized);
      this.meta = initialized;
      return json(201, null, { created: true });
    }
    const route = /^\/r\/([ABCDEFGHJKLMNPQRSTUVWXYZ23456789]{6})\/(host|join)$/.exec(url.pathname);
    if (!route || request.method !== "GET") return json(404, "not_found");
    if (!this.meta || this.meta.code !== route[1]) return json(404, "room_not_found");
    if (Date.now() >= this.meta.expires_at_ms) {
      // A visit after expiry means the cleanup alarm has not run (or exhausted its
      // retries): re-arm it so the stale room's metadata is still deleted.
      await this.revoke("Room expired");
      try { await this.ctx.storage.setAlarm(Date.now()); } catch { /* the next visit or creation retries */ }
      return json(410, "room_gone");
    }
    if (this.meta.revoked) { await this.revoke("Room closed"); return json(410, "room_gone"); }
    if (request.headers.get("Upgrade")?.toLowerCase() !== "websocket") return json(426, "websocket_required");
    const role = route[2], hosts = this.activeSockets("host");
    if (role === "host") {
      const authorization = request.headers.get("Authorization") || "";
      if (!/^Bearer [0-9a-f]{64}$/.test(authorization) || !equal(await digest(authorization.slice(7)), this.meta.host_hash)) return json(401, "host_auth_required");
      if (hosts.length) return json(409, "host_already_connected");
      if (this.meta.connected) { await this.revoke("Host disconnected"); return json(410, "room_gone"); }
    } else {
      if (!hosts.length) { if (this.meta.connected) await this.revoke("Host disconnected"); return json(this.meta.revoked ? 410 : 409, this.meta.revoked ? "room_gone" : "host_not_connected"); }
      if (this.activeSockets("guest").length >= MAX_GUESTS) return json(409, "room_full");
    }
    const pair = new WebSocketPair(), [client, server] = Object.values(pair);
    server.binaryType = "arraybuffer";
    let channel = 0;
    let opened = false;
    try {
      if (role === "join") {
        const host = hosts[0], state = readState(host);
        if (!state) {
          stop(server, 1011, "Host state lost");
          await this.revoke("Host state lost"); return json(410, "room_gone");
        }
        channel = state.next_channel;
        if (!Number.isInteger(channel) || channel < 1 || channel >= 0xffffffff) {
          stop(server, 1001, "Channel limit reached");
          await this.revoke("Channel limit reached"); return json(410, "room_gone");
        }
        // Assignment is part of admission too. A failed attachment write cannot
        // escape the concurrency callback and reset the other players' sockets.
        state.next_channel++; this.takeSlot(state, channel); setState(host, state);
      }
      const tags = [role === "host" ? "host" : "guest", `channel:${channel}`];
      const attachment = { role: role === "host" ? "host" : "guest", channel, next_channel: 1,
        credits: new Uint8Array(0), pending: 0, rate_at: Date.now(), rate_bytes: 0, rate_messages: 0, closed: false };
      if (this.meta.room_instance) {
        tags.push(`room:${this.meta.room_instance}`); attachment.room_instance = this.meta.room_instance;
      }
      this.ctx.acceptWebSocket(server, tags);
      setState(server, attachment);
      if (role === "host") { this.meta.connected = true; await this.ctx.storage.put("meta", this.meta); }
      else {
        opened = this.send(hosts[0], mux(OPEN, channel), channel);
        if (!opened) { await this.revoke("Host backpressure"); return json(503, "host_backpressure"); }
      }
      return new Response(null, { status: 101, webSocket: client });
    } catch {
      // An accepted socket still belongs to this admission until its upgrade
      // response succeeds. Failed setup must not consume a slot or backend.
      stop(server, 1011, "Connection setup failed");
      try {
        if (role === "host") await this.revoke("Host setup failed");
        else if (opened && !this.send(hosts[0], mux(CLOSE, channel, closePayload(1011, "Guest setup failed")), channel))
          await this.revoke("Host backpressure");
      } catch {
        // revoke() already closes sockets in finally and retains its pending
        // durable write. Keep the handled failure inside this request callback.
      }
      // Throwing out of blockConcurrencyWhile resets the entire object. A
      // recovered guest admission must not disconnect the other players.
      return json(503, "relay_unavailable");
    }
  }
  // Channels of the other open guests of this room (tags only: no attachment reads per frame).
  otherGuests(channel) {
    const instance = this.meta?.room_instance, result = [];
    for (const ws of this.ctx.getWebSockets("guest")) {
      if (ws.readyState !== 1) continue;
      let tags; try { tags = this.ctx.getTags(ws); } catch { continue; }
      if (instance && !tags.includes(`room:${instance}`)) continue;
      const peer = Number(tags.find(tag => tag.startsWith("channel:"))?.slice(8));
      if (peer && peer !== channel && !result.includes(peer)) result.push(peer);
    }
    return result;
  }
  // The host's guest slots: the channel that holds (or last held) each one, 0 when never used. A
  // host attachment written before slots existed derives them from the open guests.
  slots(state) {
    const value = state.slots;
    if (Array.isArray(value) && value.length === MAX_GUESTS && value.every(Number.isInteger)) return value;
    const open = this.otherGuests(0).slice(0, MAX_GUESTS);
    while (open.length < MAX_GUESTS) open.push(0);
    return open;
  }
  // Admission: give a new channel the free slot with the fewest unacknowledged frames and charge
  // that slot's leftover frames (from the guests that held it before) to the new channel.
  takeSlot(state, channel) {
    // Present guests as admission counts them (room_full), so a free slot exists below MAX_GUESTS.
    const open = this.activeSockets("guest").map(ws => { try { return Number(this.ctx.getTags(ws).find(tag => tag.startsWith("channel:"))?.slice(8)); } catch { return 0; } });
    const slots = this.slots(state), list = credits(state);
    const view = new DataView(list.buffer, list.byteOffset, list.byteLength), load = slots.map(() => 0);
    for (let at = 0; at < list.length; at += ENTRY) {
      const owner = view.getUint32(at + 10, true), index = owner ? slots.indexOf(owner) : -1;
      if (index >= 0) load[index]++;
    }
    let best = -1;
    for (let i = 0; i < slots.length; i++)
      if (!open.includes(slots[i]) && (best < 0 || load[i] < load[best])) best = i;
    if (best < 0) for (let i = 0; i < slots.length; i++) if (best < 0 || load[i] < load[best]) best = i;
    const previous = slots[best];
    if (previous) for (let at = 0; at < list.length; at += ENTRY)
      if (view.getUint32(at + 10, true) === previous) view.setUint32(at + 10, channel >>> 0, true);
    slots[best] = channel; state.slots = slots; state.credits = list;
  }
  // Whether the host socket has room for one more frame. Data stays within its slot's own limits;
  // data and control both leave every slot (open or free) its unused guaranteed share, data also
  // leaves the control reserve. Inside its guaranteed share a guest is refused only by the fixed
  // totals, which that invariant keeps free for it.
  hostRoom(state, list, channel, size, data) {
    const view = new DataView(list.buffer, list.byteOffset, list.byteLength);
    let slots = this.slots(state);
    if (data && !slots.includes(channel)) { const derived = this.slots({}); if (derived.includes(channel)) slots = derived; else return false; }
    const bytes = slots.map(() => 0), frames = slots.map(() => 0);
    let total = 0;
    for (let at = 0; at < list.length; at += ENTRY) {
      const used = view.getUint16(at + 8, true), owner = view.getUint32(at + 10, true);
      total += used;
      const index = owner ? slots.indexOf(owner) : -1; if (index >= 0) { bytes[index] += used; frames[index]++; }
    }
    const own = data ? slots.indexOf(channel) : -1, count = list.length / ENTRY;
    if (own >= 0 && (bytes[own] + size > MAX_PENDING || frames[own] >= MAX_CREDITS)) return false;
    const inside = own >= 0 && bytes[own] + size <= HOST_GUEST_PENDING && frames[own] < HOST_GUEST_CREDITS;
    if (own >= 0) { bytes[own] += size; frames[own]++; }
    // Unused guaranteed shares of every slot once this frame is sent. Each check keeps total +
    // unused shares within the fixed totals, so a frame inside its slot's share always fits.
    let reservedBytes = 0, reservedFrames = 0;
    for (let i = 0; i < slots.length; i++) {
      reservedBytes += Math.max(0, HOST_GUEST_PENDING - bytes[i]); reservedFrames += Math.max(0, HOST_GUEST_CREDITS - frames[i]);
    }
    const reserve = !data || inside; // control frames and guaranteed shares may use the control reserve
    return total + size + reservedBytes <= (reserve ? HOST_PENDING : HOST_DATA_PENDING) &&
      count + 1 + reservedFrames <= (reserve ? HOST_CREDITS : HOST_DATA_CREDITS);
  }
  // channel: the guest channel a frame belongs to; data: a guest's DATA bound for the host.
  send(ws, payload, channel, data = false) {
    try {
      if (ws.readyState !== 1) return false;
      const state = ws.deserializeAttachment(), previous = credits(state), size = payload.length + 8;
      if (state.closed) return false;
      if (state.role === "host" ? !this.hostRoom(state, previous, channel, size, data)
        : state.pending + size > MAX_PENDING || previous.length / ENTRY >= MAX_CREDITS) return false;
      let nonce;
      for (let tries = 0; tries < 8; tries++) { const candidate = random(8); if (nonceAt(previous, candidate) < 0) { nonce = candidate; break; } }
      if (!nonce) return false;
      const list = new Uint8Array(previous.length + ENTRY); list.set(previous); list.set(nonce, previous.length);
      const view = new DataView(list.buffer);
      view.setUint16(previous.length + 8, size, true); view.setUint32(previous.length + 10, data ? channel >>> 0 : 0, true);
      const frame = new Uint8Array(size); frame.set(nonce); frame.set(payload, 8);
      state.credits = list; state.pending += size; setState(ws, state); ws.send(frame); return true;
    } catch { return false; }
  }
  acknowledge(ws, text) {
    if (text.length > 64 || encoder.encode(text).length > 64) return false;
    let data; try { data = JSON.parse(text); } catch { return false; }
    if (!data || Object.keys(data).length !== 1 || typeof data.ack !== "string" || !/^[0-9a-f]{16}$/.test(data.ack)) return false;
    const state = ws.deserializeAttachment(), list = credits(state);
    const at = nonceAt(list, Uint8Array.from(data.ack.match(/../g), pair => parseInt(pair, 16)));
    if (at < 0) return false;
    state.pending -= new DataView(list.buffer, list.byteOffset).getUint16(at + 8, true);
    const rest = new Uint8Array(list.length - ENTRY); rest.set(list.subarray(0, at)); rest.set(list.subarray(at + ENTRY), at);
    state.credits = rest; setState(ws, state); return true;
  }
  async webSocketMessage(ws, message) {
    await this.ready;
    if (!this.belongs(ws)) { stop(ws, 1001, "Room replaced"); return; }
    if (!this.meta || this.meta.revoked || Date.now() >= this.meta.expires_at_ms) { await this.revoke("Room expired"); return; }
    const state = readState(ws);
    if (!state) { await this.disconnect(ws, 1011, "Connection state lost"); return; }
    if (state.closed) return;
    const bytes = binary(message), size = bytes?.length ?? encoder.encode(String(message)).length;
    const now = Date.now();
    // Wall time also survives hibernation, but can move backwards. Do not
    // accumulate several seconds of healthy traffic in a future-dated window.
    if (now < state.rate_at || now - state.rate_at >= 1000) {
      state.rate_at = now; state.rate_bytes = state.rate_messages = 0;
    }
    // A host ACK answers a frame the Worker sent it: bounded by its credits and by the guests' own
    // limits. Counting it as well let three guests at their allowed rate exhaust the host's
    // allowance with owed ACKs, so the host's next message revoked the room. Bytes still count.
    state.rate_bytes += size;
    if (state.role !== "host" || typeof message !== "string") state.rate_messages++;
    setState(ws, state);
    const share = state.role === "host" ? MAX_GUESTS : 1;
    if (state.rate_messages > RATE_MESSAGES * share || state.rate_bytes > RATE_BYTES * share) { await this.disconnect(ws, 1013, "Rate limit"); return; }
    if (typeof message === "string") { if (!this.acknowledge(ws, message)) await this.disconnect(ws, 1008, "Invalid credit acknowledgement"); return; }
    if (!bytes) { await this.disconnect(ws, 1003, "Binary transport required"); return; }
    if (state.role === "guest") {
      if (bytes.length > MAX_DATA) { await this.disconnect(ws, 1009, "Data message too large"); return; }
      const host = this.activeSockets("host")[0];
      if (!host) await this.revoke("Host backpressure");
      // Over its share of the host socket: close this guest only (its CLOSE uses the reserve).
      else if (!this.send(host, mux(DATA, state.channel, bytes), state.channel, true)) await this.disconnect(ws, 1013, "Host backpressure");
      return;
    }
    if (bytes.length < 5 || bytes.length > MAX_DATA + 5) { await this.disconnect(ws, 1009, "Invalid host message size"); return; }
    const op = bytes[0], channel = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength).getUint32(1, true);
    if (!channel || (op !== DATA && op !== CLOSE)) { await this.disconnect(ws, 1002, "Invalid host operation"); return; }
    const guest = this.activeSockets("guest").find(peer => readState(peer)?.channel === channel);
    if (!guest) return; // A late response cannot route into a reused channel (channels never repeat).
    if (op === DATA) { if (!this.send(guest, bytes.subarray(5), channel)) await this.disconnect(guest, 1013, "Guest backpressure"); }
    else {
      if (bytes.length < 7 || bytes.length > 103) { await this.disconnect(ws, 1002, "Invalid close message"); return; }
      const code = new DataView(bytes.buffer, bytes.byteOffset).getUint16(5, true); let reason;
      try { reason = decoder.decode(bytes.subarray(7)); } catch { await this.disconnect(ws, 1002, "Invalid close reason"); return; }
      if (!validClose(code)) { await this.disconnect(ws, 1002, "Invalid close code"); return; }
      stop(guest, code, reason);
    }
  }
  async disconnect(ws, code, reason) {
    if (!this.belongs(ws)) { stop(ws, code, reason); return; }
    let state; try { state = ws.deserializeAttachment(); } catch { state = null; }
    if (!state) {
      let tags; try { tags = this.ctx.getTags(ws); } catch { tags = []; }
      if (!tags.includes("host") && !tags.includes("guest")) { await this.revoke("Connection state lost"); return; }
      const channel = Number(tags.find(tag => tag.startsWith("channel:"))?.slice(8));
      state = { role: tags.includes("host") ? "host" : "guest", channel };
    }
    if (state.closed) return;
    stop(ws, code, reason);
    if (state.role === "host") { await this.revoke("Host disconnected"); return; }
    const host = this.activeSockets("host")[0];
    if (host && !this.send(host, mux(CLOSE, state.channel, closePayload(code, reason)), state.channel)) await this.revoke("Host backpressure");
  }
  async webSocketClose(ws) { await this.ready; await this.disconnect(ws, 1000, "Peer disconnected"); }
  async webSocketError(ws) { await this.ready; await this.disconnect(ws, 1011, "Peer transport error"); }
  async revoke(reason) {
    try {
      if (this.meta && (!this.meta.revoked || this.revocationPending)) {
        this.meta.revoked = true; this.meta.host_hash = ""; this.revocationPending = true;
        await this.ctx.storage.put("meta", this.meta);
        this.revocationPending = false;
      }
    } finally {
      // Storage failure cannot keep a disconnected room's transport alive.
      // Retain the pending write so a later cleanup retries its durable state.
      for (const ws of this.ctx.getWebSockets()) stop(ws, 1001, reason);
    }
  }
  async alarm() {
    await this.ready;
    if (this.meta && Date.now() < this.meta.expires_at_ms) { await this.ctx.storage.setAlarm(this.meta.expires_at_ms); return; }
    await this.revoke("Room expired"); await this.ctx.storage.deleteAll(); this.meta = null;
  }
}
