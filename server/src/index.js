// PocketLink sync + update server (Cloudflare Worker).
//
// Save sync
//   POST /v1/groups                     -> { groupId, token }      new sync group (first device)
//   POST /v1/pair            (auth)     -> { code, expiresIn }     code to add another device
//   POST /v1/pair/redeem  {code,device} -> { groupId, token }      second device joins
//   GET  /v1/files           (auth)     -> { files: [{kind,name,sha256,size,updated,device}] }
//   GET  /v1/files/:kind/:name (auth)   -> bytes (+ X-Sha256 header)
//   PUT  /v1/files/:kind/:name (auth)   body = bytes, X-Base-Sha256 = sha we last synced ("none" if new)
//        -> 200 { sha256 } or 409 { current } when another device changed it first
// Updates (public, no auth)
//   GET  /updates/<path>                -> files from R2 under updates/ (manifest.json, builds)
//   GET  /download/<platform>           -> latest install file for windows-x64, windows-arm64, ios,
//                                          android or trimui-brick, with a friendly file name
//
// Website: everything else that matches a file in ../site is served by Workers Static Assets
// (see wrangler.toml) before this code runs.
//
// Link cable relay (public; the room code is the secret)
//   POST /v1/link/rooms                 -> { code }               new room, open for 30 minutes
//   GET  /v1/link/rooms/:code/ws?name=&build=  (WebSocket)        join; first to join hosts
//   Same Wi-Fi rooms run on the host's device; the server only lists them:
//   POST /v1/link/rooms {lan:{addr,port,name,title,gba}} -> { code }  (also lists it, below)
//   POST /v1/link/rooms/:code/lan {addr,port,name,title,gba}  keep it listed (every 30 s)
//   DELETE /v1/link/rooms/:code/lan                            stop listing it (game started)
//   GET  /v1/link/rooms/:code/lan       -> { addr, port }       404 = an online room
//   GET  /v1/link/nearby                -> { games: [{code,name,title,gba}] } hosted from the
//                                          caller's network (same public IPv4, or IPv6 /64)
//   Binary messages: client sends [target slot or 255 = everyone] + payload,
//   and receives [sender slot] + payload. The room sends JSON text messages
//   {type:"welcome"|"players"|"error"} and players can send {type:"lock"} (host only).
//
// Diagnostics (public; the code is the secret)
//   POST /v1/logs   body = text (<= 512 KB) -> { code }   a device's log, kept for 14 days
//   GET  /v1/logs/:code                    -> text
//
// Auth: "Authorization: Bearer <token>". Only SHA-256(token) is stored.

const KINDS = new Set(["save", "state"]);
const MAX_FILE = 4 * 1024 * 1024;
const PAIR_TTL = 600;  // seconds
const CODE_ALPHABET = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";  // no 0/O/1/I

export default {
  async fetch(req, env) {
    try {
      return await route(req, env);
    } catch (e) {
      if (e instanceof HttpError) return json({ error: e.message }, e.status);
      console.error(e);
      return json({ error: "internal error" }, 500);
    }
  },
};

class HttpError extends Error {
  constructor(status, message) { super(message); this.status = status; }
}

async function route(req, env) {
  const url = new URL(req.url);
  const p = url.pathname;
  const m = req.method;

  if (p === "/v1/health") return json({ ok: true });
  if (p.startsWith("/updates/") && (m === "GET" || m === "HEAD")) return serveUpdate(p.slice(9), env);
  const dm = p.match(/^\/download\/([a-z0-9-]+)$/);
  if (dm && (m === "GET" || m === "HEAD")) return serveDownload(dm[1], m, env);

  if (p === "/v1/logs" && m === "POST") return putLog(req, env);
  const logm = p.match(/^\/v1\/logs\/([A-Za-z0-9]{6})$/);
  if (logm && m === "GET") return getLog(logm[1].toUpperCase(), env);

  if (p === "/v1/link/rooms" && m === "POST") return createRoom(req, env);
  if (p === "/v1/link/nearby" && m === "GET") return listNearby(req, env);
  const lanm = p.match(/^\/v1\/link\/rooms\/([A-Za-z0-9]{6})\/lan$/);
  if (lanm) return lanRoom(req, lanm[1].toUpperCase(), env);
  const lm = p.match(/^\/v1\/link\/rooms\/([A-Za-z0-9]{6})\/ws$/);
  if (lm) {
    const code = lm[1].toUpperCase();
    return env.ROOMS.get(env.ROOMS.idFromName(code)).fetch(req);
  }

  if (p === "/v1/groups" && m === "POST") return createGroup(env);
  if (p === "/v1/pair/redeem" && m === "POST") return redeemPair(req, env);

  const group = await authenticate(req, env);
  if (p === "/v1/pair" && m === "POST") return createPair(group, env);
  if (p === "/v1/files" && m === "GET") return listFiles(group, env);

  const fm = p.match(/^\/v1\/files\/([a-z]+)\/(.+)$/);
  if (fm) {
    const kind = fm[1];
    const name = decodeURIComponent(fm[2]);
    checkName(kind, name);
    if (m === "GET") return getFile(group, kind, name, env);
    if (m === "PUT") return putFile(req, group, kind, name, env);
  }
  throw new HttpError(404, "not found");
}

// ---------- device logs ----------

const MAX_LOG = 512 * 1024;
const LOG_TTL_MS = 14 * 24 * 3600 * 1000;

async function putLog(req, env) {
  const body = await req.arrayBuffer();
  if (body.byteLength === 0) throw new HttpError(400, "empty log");
  if (body.byteLength > MAX_LOG) throw new HttpError(413, "log too large");
  const code = randomCode();
  await env.FILES.put(`logs/${code}.txt`, body, {
    httpMetadata: { contentType: "text/plain; charset=utf-8" },
    customMetadata: { device: (req.headers.get("user-agent") || "").slice(0, 100) },
  });
  return json({ code });
}

async function getLog(code, env) {
  const obj = await env.FILES.get(`logs/${code}.txt`);
  if (!obj || Date.now() - obj.uploaded.getTime() > LOG_TTL_MS) throw new HttpError(404, "no such log");
  return new Response(obj.body, { headers: { "content-type": "text/plain; charset=utf-8" } });
}

// ---------- helpers ----------

function json(obj, status = 200) {
  return new Response(JSON.stringify(obj), {
    status,
    headers: { "content-type": "application/json" },
  });
}

function randomToken(bytes = 32) {
  const b = new Uint8Array(bytes);
  crypto.getRandomValues(b);
  return btoa(String.fromCharCode(...b)).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}

function randomCode(len = 6) {
  const b = new Uint8Array(len);
  crypto.getRandomValues(b);
  return Array.from(b, (x) => CODE_ALPHABET[x % CODE_ALPHABET.length]).join("");
}

async function sha256Hex(data) {
  const buf = typeof data === "string" ? new TextEncoder().encode(data) : data;
  const h = await crypto.subtle.digest("SHA-256", buf);
  return [...new Uint8Array(h)].map((x) => x.toString(16).padStart(2, "0")).join("");
}

async function issueToken(groupId, env) {
  const token = randomToken();
  await env.KV.put(`tok:${await sha256Hex(token)}`, groupId);
  return token;
}

async function authenticate(req, env) {
  const h = req.headers.get("authorization") || "";
  const token = h.startsWith("Bearer ") ? h.slice(7).trim() : "";
  if (!token) throw new HttpError(401, "missing token");
  const group = await env.KV.get(`tok:${await sha256Hex(token)}`);
  if (!group) throw new HttpError(401, "unknown device; pair it again");
  return group;
}

function checkName(kind, name) {
  if (!KINDS.has(kind)) throw new HttpError(400, "bad kind");
  if (!name || name.length > 200 || /[\/\\\x00-\x1f]/.test(name) || name === "." || name === "..")
    throw new HttpError(400, "bad file name");
}

const key = (group, kind, name) => `groups/${group}/${kind}/${name}`;

// ---------- pairing ----------

async function createGroup(env) {
  const groupId = randomToken(12);
  const token = await issueToken(groupId, env);
  return json({ groupId, token });
}

async function createPair(group, env) {
  for (let i = 0; i < 5; i++) {
    const code = randomCode();
    if (await env.KV.get(`pair:${code}`)) continue;
    await env.KV.put(`pair:${code}`, group, { expirationTtl: PAIR_TTL });
    return json({ code, expiresIn: PAIR_TTL });
  }
  throw new HttpError(503, "try again");
}

async function redeemPair(req, env) {
  await rateLimit(req, env, "rl", 20);  // slow down code guessing

  let body;
  try { body = await req.json(); } catch { throw new HttpError(400, "expected JSON"); }
  const code = String(body.code || "").toUpperCase().replace(/[^A-Z0-9]/g, "");
  const group = code && (await env.KV.get(`pair:${code}`));
  if (!group) throw new HttpError(404, "code not found or expired");
  await env.KV.delete(`pair:${code}`);
  const token = await issueToken(group, env);
  return json({ groupId: group, token });
}

// ---------- files ----------

async function listFiles(group, env) {
  const files = [];
  const prefix = `groups/${group}/`;
  let cursor;
  do {
    const res = await env.FILES.list({ prefix, cursor, include: ["customMetadata"] });
    for (const o of res.objects) {
      const [kind, ...rest] = o.key.slice(prefix.length).split("/");
      files.push({
        kind,
        name: rest.join("/"),
        size: o.size,
        sha256: o.customMetadata?.sha256 || "",
        updated: o.customMetadata?.updated || o.uploaded.toISOString(),
        device: o.customMetadata?.device || "",
      });
    }
    cursor = res.truncated ? res.cursor : undefined;
  } while (cursor);
  return json({ files });
}

async function getFile(group, kind, name, env) {
  const o = await env.FILES.get(key(group, kind, name));
  if (!o) throw new HttpError(404, "no such file");
  return new Response(o.body, {
    headers: {
      "content-type": "application/octet-stream",
      "x-sha256": o.customMetadata?.sha256 || "",
      "x-updated": o.customMetadata?.updated || "",
    },
  });
}

async function putFile(req, group, kind, name, env) {
  const base = req.headers.get("x-base-sha256") || "none";
  const device = (req.headers.get("x-device") || "").slice(0, 60);
  const data = new Uint8Array(await req.arrayBuffer());
  if (data.length > MAX_FILE) throw new HttpError(413, "file too large");

  const k = key(group, kind, name);
  const current = await env.FILES.head(k);
  const currentSha = current?.customMetadata?.sha256 || "none";
  const sha = await sha256Hex(data);
  if (currentSha === sha) return json({ sha256: sha, unchanged: true });
  // "force" lets a device overwrite after the user picked its copy in a conflict.
  if (base !== "force" && currentSha !== base) {
    return json({
      error: "conflict",
      current: {
        sha256: currentSha,
        updated: current?.customMetadata?.updated || "",
        device: current?.customMetadata?.device || "",
      },
    }, 409);
  }
  const updated = new Date().toISOString();
  await env.FILES.put(k, data, { customMetadata: { sha256: sha, updated, device } });
  return json({ sha256: sha, updated });
}

// ---------- updates ----------

// What a person downloads to install each platform the first time.
// The Brick gets a zip that unpacks to Apps/PocketLink on the SD card.
const DOWNLOADS = {
  "windows-x64": { file: "PocketLink-x64.exe", name: (v) => `PocketLink-${v}-x64.exe`, type: "application/vnd.microsoft.portable-executable" },
  "windows-arm64": { file: "PocketLink-arm64.exe", name: (v) => `PocketLink-${v}-arm64.exe`, type: "application/vnd.microsoft.portable-executable" },
  "android": { file: "PocketLink.apk", name: (v) => `PocketLink-${v}.apk`, type: "application/vnd.android.package-archive" },
  "ios": { file: "PocketLink.ipa", name: (v) => `PocketLink-${v}.ipa`, type: "application/octet-stream" },
  "trimui-brick": { file: "PocketLink-Brick.zip", name: (v) => `PocketLink-Brick-${v}.zip`, type: "application/zip" },
};

async function serveDownload(platform, method, env) {
  const d = DOWNLOADS[platform];
  if (!d) throw new HttpError(404, "unknown platform");
  const mo = await env.FILES.get("updates/manifest.json");
  if (!mo) throw new HttpError(404, "no release yet");
  const manifest = await mo.json();
  const key = `updates/${manifest.build}/${d.file}`;
  const o = method === "HEAD" ? await env.FILES.head(key) : await env.FILES.get(key);
  if (!o) throw new HttpError(404, "not found");
  return new Response(method === "HEAD" ? null : o.body, {
    headers: {
      "content-type": d.type,
      "content-length": String(o.size),
      "content-disposition": `attachment; filename="${d.name(manifest.version)}"`,
      "cache-control": "no-cache",
      "x-pocketlink-version": manifest.version,
    },
  });
}

async function serveUpdate(path, env) {
  if (!path || path.includes("..")) throw new HttpError(400, "bad path");
  const o = await env.FILES.get(`updates/${path}`);
  if (!o) throw new HttpError(404, "not found");
  const type = path.endsWith(".json") ? "application/json" : "application/octet-stream";
  return new Response(o.body, {
    headers: {
      "content-type": type,
      "cache-control": path.endsWith(".json") ? "no-cache" : "public, max-age=86400",
    },
  });
}

// At most `max` calls per IP per 10 minutes for this kind of request.
async function rateLimit(req, env, kind, max) {
  const ip = req.headers.get("cf-connecting-ip") || "local";
  const key = `${kind}:${ip}`;
  const n = parseInt((await env.KV.get(key)) || "0", 10);
  if (n >= max) throw new HttpError(429, "too many attempts, wait 10 minutes");
  await env.KV.put(key, String(n + 1), { expirationTtl: PAIR_TTL });
}

// ---------- link cable relay ----------

async function createRoom(req, env) {
  await rateLimit(req, env, "room", 30);
  let lan = null;
  if ((req.headers.get("content-type") || "").includes("json")) {
    const body = await req.json().catch(() => ({}));
    if (body && body.lan) lan = checkLan(body.lan, req);
  }
  for (let i = 0; i < 5; ++i) {
    const code = randomCode();
    const stub = env.ROOMS.get(env.ROOMS.idFromName(code));
    const r = await stub.fetch("https://room/init", { method: "POST", body: JSON.stringify({ lan }) });
    if (r.ok) {
      if (lan) await nearbyStub(lan.net, env).fetch("https://nearby/put", { method: "POST", body: JSON.stringify({ code, ...lan }) });
      return json({ code });
    }
  }
  throw new HttpError(503, "try again");
}

// ---------- same Wi-Fi rooms ----------

const NEARBY_TTL = 90 * 1000;  // hosts refresh every 30 s

// Devices behind one home router share a public IPv4 address; with IPv6 they share the /64 prefix.
function networkOf(req) {
  const ip = req.headers.get("cf-connecting-ip") || "local";
  if (!ip.includes(":")) return ip;
  const parts = ip.split("::")[0].split(":");
  return parts.slice(0, 4).join(":") + "::/64";
}

function checkLan(l, req) {
  const addr = String(l.addr || "");
  const port = parseInt(l.port, 10);
  // Only private addresses: this is a pointer into someone's home network, nothing else.
  // Tests against `wrangler dev` use this machine's own address.
  const devLoopback = ["localhost", "127.0.0.1"].includes(new URL(req.url).hostname) && addr === "127.0.0.1";
  if (!devLoopback && !/^(10\.|192\.168\.|172\.(1[6-9]|2\d|3[01])\.|169\.254\.|100\.(6[4-9]|[7-9]\d|1[01]\d|12[0-7])\.)\d{1,3}\.\d{1,3}(\.\d{1,3})?$/.test(addr) ||
      !(port > 0 && port < 65536)) {
    throw new HttpError(400, "bad LAN address");
  }
  return { addr, port, name: String(l.name || "Player").slice(0, 24), title: String(l.title || "").slice(0, 60),
           gba: !!l.gba, net: networkOf(req) };
}

function nearbyStub(net, env) {
  return env.NEARBY.get(env.NEARBY.idFromName(net));
}

async function lanRoom(req, code, env) {
  const room = env.ROOMS.get(env.ROOMS.idFromName(code));
  if (req.method === "GET") {
    const r = await room.fetch("https://room/lan");
    if (!r.ok) throw new HttpError(404, "not a Wi-Fi room");
    const lan = await r.json();
    return json({ addr: lan.addr, port: lan.port });
  }
  // Only the room's own network can refresh or remove its listing.
  const r = await room.fetch("https://room/lan");
  if (!r.ok) throw new HttpError(404, "not a Wi-Fi room");
  const lan = await r.json();
  if (lan.net !== networkOf(req)) throw new HttpError(403, "not your room");
  if (req.method === "DELETE") {
    await nearbyStub(lan.net, env).fetch("https://nearby/delete", { method: "POST", body: JSON.stringify({ code }) });
    return json({ ok: true });
  }
  if (req.method === "POST") {
    const body = await req.json().catch(() => ({}));
    const fresh = checkLan({ ...lan, ...body }, req);
    await room.fetch("https://room/lan", { method: "PUT", body: JSON.stringify(fresh) });
    await nearbyStub(lan.net, env).fetch("https://nearby/put", { method: "POST", body: JSON.stringify({ code, ...fresh }) });
    return json({ ok: true });
  }
  throw new HttpError(405, "method not allowed");
}

async function listNearby(req, env) {
  const r = await nearbyStub(networkOf(req), env).fetch("https://nearby/list");
  return json({ games: await r.json() });
}

// The same Wi-Fi games hosted from one network (one object per public address).
export class LinkNearby {
  constructor(state) {
    this.state = state;
  }

  async fetch(req) {
    const url = new URL(req.url);
    const now = Date.now();
    const games = (await this.state.storage.get("games")) || {};
    for (const [code, g] of Object.entries(games)) if (g.expires < now) delete games[code];
    if (url.pathname === "/list") {
      return json(Object.entries(games).map(([code, g]) => ({ code, name: g.name, title: g.title, gba: g.gba })));
    }
    const body = await req.json();
    if (url.pathname === "/put") {
      games[body.code] = { name: body.name, title: body.title, gba: body.gba, expires: now + NEARBY_TTL };
    } else if (url.pathname === "/delete") {
      delete games[body.code];
    }
    await this.state.storage.put("games", games);
    return json({ ok: true });
  }
}

const ROOM_TTL = 30 * 60 * 1000;
const MAX_PLAYERS = 4;

// One room per code. Uses WebSocket hibernation, so an idle room costs nothing.
export class LinkRoom {
  constructor(state, env) {
    this.state = state;
    this.env = env;
  }

  async fetch(req) {
    const url = new URL(req.url);
    if (url.pathname === "/lan") {
      const lan = await this.state.storage.get("lan");
      if (req.method === "PUT" && lan) {
        await this.state.storage.put("lan", await req.json());
        await this.state.storage.setAlarm(Date.now() + ROOM_TTL);
        return new Response("ok");
      }
      return lan ? json(lan) : new Response("no", { status: 404 });
    }
    if (url.pathname === "/init") {
      if (await this.state.storage.get("created")) return new Response("taken", { status: 409 });
      const init = await req.json().catch(() => ({}));
      await this.state.storage.put({ created: Date.now(), locked: false, lan: (init && init.lan) || null });
      await this.state.storage.setAlarm(Date.now() + ROOM_TTL);
      return new Response("ok");
    }
    if (req.headers.get("upgrade") !== "websocket") return json({ error: "expected a WebSocket" }, 426);

    const pair = new WebSocketPair();
    const [client, server] = Object.values(pair);
    this.state.acceptWebSocket(server);
    const fail = (message) => {
      server.send(JSON.stringify({ type: "error", message }));
      server.close(4000, message);
      return new Response(null, { status: 101, webSocket: client });
    };

    const created = await this.state.storage.get("created");
    if (!created) return fail("This code doesn't exist. Check it and try again.");
    if (await this.state.storage.get("locked")) return fail("That game has already started.");
    const name = (url.searchParams.get("name") || "Player").slice(0, 24);
    const build = parseInt(url.searchParams.get("build") || "0", 10);
    const others = this.players();
    if (others.length >= MAX_PLAYERS) return fail("This room is full (4 players).");
    const host = others.find((p) => p.slot === 0);
    if (host && host.build !== build) {
      return fail(`Everyone needs the same PocketLink version. The host has version 0.1.${host.build}, ` +
                  `you have 0.1.${build}. Update and try again.`);
    }
    const used = new Set(others.map((p) => p.slot));
    let slot = 0;
    while (used.has(slot)) ++slot;
    server.serializeAttachment({ slot, name, build });
    server.send(JSON.stringify({ type: "welcome", slot, players: [...others, { slot, name, build }] }));
    this.broadcastPlayers();
    return new Response(null, { status: 101, webSocket: client });
  }

  players() {
    // A socket that is closing still shows up here until it is gone.
    return this.state.getWebSockets()
      .filter((ws) => ws.readyState === WebSocket.OPEN)
      .map((ws) => ws.deserializeAttachment())
      .filter((a) => a && typeof a.slot === "number");
  }

  broadcastPlayers() {
    const msg = JSON.stringify({ type: "players", players: this.players() });
    for (const ws of this.state.getWebSockets()) {
      try { ws.send(msg); } catch {}
    }
  }

  async webSocketMessage(ws, msg) {
    const me = ws.deserializeAttachment();
    if (!me) return;
    if (typeof msg === "string") {
      let m;
      try { m = JSON.parse(msg); } catch { return; }
      if (m.type === "lock" && me.slot === 0) await this.state.storage.put("locked", true);
      return;
    }
    const data = new Uint8Array(msg);
    if (data.length < 1) return;
    const target = data[0];
    const out = new Uint8Array(data.length);
    out.set(data);
    out[0] = me.slot;
    for (const other of this.state.getWebSockets()) {
      if (other === ws) continue;
      const a = other.deserializeAttachment();
      if (!a || (target !== 255 && a.slot !== target)) continue;
      try { other.send(out); } catch {}
    }
  }

  async webSocketClose(ws) {
    try { ws.close(1000, "bye"); } catch {}
    this.broadcastPlayers();
    if (this.players().length === 0 && (await this.state.storage.get("locked"))) {
      await this.state.storage.deleteAll();  // game over: the code can't be reused
      await this.state.storage.put({ created: 0, locked: true });
    }
  }

  async webSocketError(ws) {
    await this.webSocketClose(ws);
  }

  async alarm() {
    if (this.players().length === 0) {
      await this.state.storage.deleteAll();
    } else {
      await this.state.storage.setAlarm(Date.now() + ROOM_TTL);
    }
  }
}
