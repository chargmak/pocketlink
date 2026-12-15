// Integration test against a running server:  BASE=http://localhost:8787 node --test test/
import { test } from "node:test";
import assert from "node:assert/strict";
import { createHash } from "node:crypto";

const BASE = process.env.BASE || "http://localhost:8787";
const sha = (b) => createHash("sha256").update(b).digest("hex");

async function call(path, { method = "GET", token, body, headers = {} } = {}) {
  const h = { ...headers };
  if (token) h.authorization = `Bearer ${token}`;
  if (body && !(body instanceof Uint8Array)) { h["content-type"] = "application/json"; body = JSON.stringify(body); }
  const r = await fetch(BASE + path, { method, headers: h, body });
  const ct = r.headers.get("content-type") || "";
  return { status: r.status, headers: r.headers,
           data: ct.includes("json") ? await r.json() : new Uint8Array(await r.arrayBuffer()) };
}

test("pairing, sync, conflicts and isolation", async () => {
  const a = await call("/v1/groups", { method: "POST" });
  assert.equal(a.status, 200);
  const tokA = a.data.token;

  assert.equal((await call("/v1/files")).status, 401);
  assert.equal((await call("/v1/files", { token: "nope" })).status, 401);

  // Pair a second device into group A
  const p = await call("/v1/pair", { method: "POST", token: tokA });
  assert.match(p.data.code, /^[A-Z2-9]{6}$/);
  const b = await call("/v1/pair/redeem", { method: "POST", body: { code: p.data.code.toLowerCase() } });
  assert.equal(b.status, 200);
  assert.equal(b.data.groupId, a.data.groupId);
  const tokB = b.data.token;
  // A code works once
  assert.equal((await call("/v1/pair/redeem", { method: "POST", body: { code: p.data.code } })).status, 404);

  // Device A uploads a new save
  const v1 = new Uint8Array([1, 2, 3, 4]);
  const put1 = await call("/v1/files/save/EMERALD-1F1C08FB.sav", { method: "PUT", token: tokA, body: v1,
    headers: { "x-base-sha256": "none", "x-device": "PC" } });
  assert.equal(put1.status, 200);
  assert.equal(put1.data.sha256, sha(v1));

  // Device B sees and downloads it
  const list = await call("/v1/files", { token: tokB });
  assert.equal(list.data.files.length, 1);
  assert.equal(list.data.files[0].device, "PC");
  const got = await call("/v1/files/save/EMERALD-1F1C08FB.sav", { token: tokB });
  assert.deepEqual([...got.data], [...v1]);

  // B updates on top of v1: ok. A, still on v1, then pushes: conflict.
  const v2 = new Uint8Array([9, 9]);
  assert.equal((await call("/v1/files/save/EMERALD-1F1C08FB.sav", { method: "PUT", token: tokB, body: v2,
    headers: { "x-base-sha256": sha(v1), "x-device": "Phone" } })).status, 200);
  const v3 = new Uint8Array([7]);
  const conflict = await call("/v1/files/save/EMERALD-1F1C08FB.sav", { method: "PUT", token: tokA, body: v3,
    headers: { "x-base-sha256": sha(v1) } });
  assert.equal(conflict.status, 409);
  assert.equal(conflict.data.current.device, "Phone");
  // User picks A's copy: force
  assert.equal((await call("/v1/files/save/EMERALD-1F1C08FB.sav", { method: "PUT", token: tokA, body: v3,
    headers: { "x-base-sha256": "force" } })).status, 200);

  // Another group can't see group A's files
  const c = await call("/v1/groups", { method: "POST" });
  assert.equal((await call("/v1/files", { token: c.data.token })).data.files.length, 0);
  assert.equal((await call("/v1/files/save/EMERALD-1F1C08FB.sav", { token: c.data.token })).status, 404);

  // Bad names are refused
  assert.equal((await call("/v1/files/save/a%2Fb.sav", { token: tokA })).status, 400);
  assert.equal((await call("/v1/files/rom/x.gba", { token: tokA })).status, 400);
});

test("updates are public and 404 when missing", async () => {
  assert.equal((await call("/updates/manifest.json")).status, 404);
  assert.equal((await call("/updates/a%2F..%2Fx")).status, 400);
});

test("device logs", async () => {
  const text = new TextEncoder().encode("perf: 600 loops\n");
  const up = await call("/v1/logs", { method: "POST", body: text });
  assert.equal(up.status, 200);
  assert.match(up.data.code, /^[A-Z2-9]{6}$/);
  const got = await call(`/v1/logs/${up.data.code.toLowerCase()}`);
  assert.equal(got.status, 200);
  assert.equal(new TextDecoder().decode(got.data), "perf: 600 loops\n");
  assert.equal((await call("/v1/logs/ZZZZZZ")).status, 404);
  assert.equal((await call("/v1/logs", { method: "POST", body: new Uint8Array(0) })).status, 400);
});

test("website and downloads", async () => {
  const home = await fetch(BASE + "/");
  assert.equal(home.status, 200);
  assert.match(home.headers.get("content-type") || "", /text\/html/);
  assert.match(await home.text(), /PocketLink/);
  // API routes still reach the worker
  assert.equal((await call("/v1/health")).status, 200);
  assert.equal((await call("/download/playstation")).status, 404);
  // A known platform either downloads (a release is published) or says there's none yet
  const d = await fetch(BASE + "/download/android", { method: "HEAD" });
  assert.ok(d.status === 200 || d.status === 404);
  if (d.status === 200) assert.match(d.headers.get("content-disposition"), /PocketLink-.*\.apk/);
});
