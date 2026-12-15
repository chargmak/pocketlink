// Link relay test against a running server:  BASE=http://localhost:8787 node --test test/
import { test } from "node:test";
import assert from "node:assert/strict";

const BASE = process.env.BASE || "http://localhost:8787";
const WS = BASE.replace(/^http/, "ws");

function connect(code, name, build) {
  const ws = new WebSocket(`${WS}/v1/link/rooms/${code}/ws?name=${name}&build=${build}`);
  ws.binaryType = "arraybuffer";
  const queue = [];
  const waiters = [];
  ws.onmessage = (e) => {
    const m = typeof e.data === "string" ? JSON.parse(e.data) : new Uint8Array(e.data);
    const w = waiters.shift();
    if (w) w(m); else queue.push(m);
  };
  const next = () => new Promise((resolve, reject) => {
    if (queue.length) return resolve(queue.shift());
    const t = setTimeout(() => reject(new Error("timeout")), 5000);
    waiters.push((m) => { clearTimeout(t); resolve(m); });
  });
  const open = new Promise((r) => (ws.onopen = r));
  return { ws, next, open };
}

async function nextOf(c, pred) {
  for (;;) {
    const m = await c.next();
    if (pred(m)) return m;
  }
}

test("rooms relay messages between up to 4 players", async () => {
  const r = await fetch(`${BASE}/v1/link/rooms`, { method: "POST" });
  assert.equal(r.status, 200);
  const { code } = await r.json();
  assert.match(code, /^[A-Z2-9]{6}$/);

  const host = connect(code, "Dimitrios", 20);
  await host.open;
  const w0 = await nextOf(host, (m) => m.type === "welcome");
  assert.equal(w0.slot, 0);

  const guest = connect(code.toLowerCase(), "Brother", 20);
  await guest.open;
  const w1 = await nextOf(guest, (m) => m.type === "welcome");
  assert.equal(w1.slot, 1);
  assert.equal(w1.players.length, 2);

  // Wrong version is refused with a clear message
  const old = connect(code, "Old", 19);
  await old.open;
  const e = await nextOf(old, (m) => m.type === "error");
  assert.match(e.message, /same PocketLink version/);

  // Broadcast from host: guest sees sender slot 0 and the payload
  host.ws.send(new Uint8Array([255, 7, 8, 9]));
  const b = await nextOf(guest, (m) => m instanceof Uint8Array);
  assert.deepEqual([...b], [0, 7, 8, 9]);
  // Directed message from guest to host
  guest.ws.send(new Uint8Array([0, 42]));
  const d = await nextOf(host, (m) => m instanceof Uint8Array);
  assert.deepEqual([...d], [1, 42]);

  // Once the host locks the room, nobody else can join
  host.ws.send(JSON.stringify({ type: "lock" }));
  await new Promise((r) => setTimeout(r, 200));
  const late = connect(code, "Late", 20);
  await late.open;
  const e2 = await nextOf(late, (m) => m.type === "error");
  assert.match(e2.message, /already started/);

  // Unknown code
  const bad = connect("ZZZZZZ", "X", 20);
  await bad.open;
  const e3 = await nextOf(bad, (m) => m.type === "error");
  assert.match(e3.message, /doesn't exist/);

  for (const c of [host, guest, old, late, bad]) c.ws.close();
});
