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
  // Slow down guessing: at most 20 attempts per IP per 10 minutes.
  const ip = req.headers.get("cf-connecting-ip") || "local";
  const rlKey = `rl:${ip}`;
  const attempts = parseInt((await env.KV.get(rlKey)) || "0", 10);
  if (attempts >= 20) throw new HttpError(429, "too many attempts, wait 10 minutes");
  await env.KV.put(rlKey, String(attempts + 1), { expirationTtl: PAIR_TTL });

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
