// The admin's side of `tet studio` and `tet root` (docs/admin-internals.md#tet-studio-and-tet-root): the admin page, its
// workspace in the project, and the root the organizer picks, on simulated boards at simulated serial ports.
import test from "node:test";
import assert from "node:assert/strict";
import { mkdir, mkdtemp, readFile, rm, stat, writeFile } from "node:fs/promises";
import { execFile, spawn } from "node:child_process";
import { once } from "node:events";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { Workspace, initProject } from "../src/workspace.mjs";
import { serve } from "../src/server.mjs";
import { Board, serial } from "./boards.mjs";
import { holdFolder, serialLoader } from "../src/admin.mjs";

async function studio(t, boards, options = {}) {
  const base = await mkdtemp(join(tmpdir(), "tet-admin-"));
  const root = join(base, "game");
  await initProject(root);
  const host = await serve(new Workspace(root), { serial: serial(boards), ...options });
  t.after(async () => {
    await host.close();
    await rm(base, { recursive: true, force: true });
  });
  const post = async (path, fields) => {
    const response = await fetch(host.origin + path, {
      method: "POST",
      headers: { "Content-Type": "application/x-www-form-urlencoded", "X-Bricks-Admin": "1" },
      body: new URLSearchParams(fields),
    });
    return { status: response.status, body: await response.json() };
  };
  return { host, root, post };
}

/// Asks until `done` holds of the answer, for up to `ms`.
async function until(ask, done, ms = 8000) {
  const end = Date.now() + ms;
  for (;;) {
    const answer = await ask();
    if (done(answer)) return answer;
    if (Date.now() > end) assert.fail("Not in time: " + JSON.stringify(answer));
    await new Promise((resolve) => setTimeout(resolve, 100));
  }
}

test("tet studio serves the admin page, with its workspace in the project", async (t) => {
  const { host, root, post } = await studio(t, {});
  const page = await fetch(host.admin);
  assert.equal(page.status, 200);
  assert.match(await page.text(), /app\.js/);
  assert.equal((await fetch(host.origin + "/admin", { redirect: "manual" })).status, 301);
  assert.equal((await fetch(host.origin + "/admin/app.js")).status, 200);
  assert.equal(
    (await fetch(host.origin + "/api/workspace", { method: "POST", body: "op=list" })).status,
    403,
  );
  const listed = await post("/api/workspace", { op: "list" });
  assert.equal(listed.status, 200);
  assert.equal(listed.body.state.revision, 0);
  const saved = await post("/api/workspace", {
    op: "save-setup", revision: "0", id: "", name: "A", game: "demo", assignments: "",
  });
  assert.equal(saved.status, 200, JSON.stringify(saved.body));
  assert.equal(saved.body.snapshot, "");
  assert.ok((await stat(join(root, ".tet/admin/workspace.bin"))).size > 0);
  assert.equal((await post("/api/workspace", { op: "list" })).body.state.revision, 1);
  // No root is chosen: the root's proxy answers only what needs none.
  const none = await post("/api/root", { op: "status" });
  assert.equal(none.status, 503);
  assert.equal(none.body.error, "No root console configured");
});

test("the device at the USB is used as the root, then as this computer's gateway, and is replaced by the next", async (t) => {
  const boards = { "/simulated/a": new Board("0a0000000001") };
  const { root, post } = await studio(t, boards);
  const slot = await post("/api/host", { op: "device" });
  assert.equal(slot.status, 200);
  assert.deepEqual(slot.body, {
    device: { port: "/simulated/a", mac: "0a0000000001", root: false, gateway: false, plays: false, capability: "partial" },
    use: null,
    changeable: true,
  });

  // As the root: an ordinary device, until the organizer agrees to make it the root.
  assert.equal((await post("/api/host", { op: "use", as: "root" })).status, 200);
  const ordinary = await post("/api/root", { op: "status" });
  assert.equal(ordinary.status, 200, JSON.stringify(ordinary.body));
  assert.equal(ordinary.body.observed.root, false);
  const { mac, session, running } = ordinary.body.observed;
  const made = await post("/api/root", { op: "make-root", mac, session, running });
  assert.equal(made.body.observed?.root, true, JSON.stringify(made.body));
  assert.ok(boards["/simulated/a"].heard.includes("root 1 now"));
  const asRoot = (await post("/api/host", { op: "device" })).body;
  assert.equal(asRoot.use, "root");
  assert.equal(asRoot.device.root, true);
  assert.deepEqual(JSON.parse(await readFile(join(root, ".tet/admin/root.json"), "utf8")), {
    kind: "board", port: "/simulated/a", mac: "0a0000000001", serial: null, ready: false, plays: false,
  });

  // As the gateway: this computer is the root, once the organizer agrees.
  boards["/simulated/a"].root = 0;
  assert.equal((await post("/api/host", { op: "use", as: "gateway" })).status, 200);
  const asking = await until(() => post("/api/root", { op: "status" }), (r) => r.status === 200);
  assert.equal(asking.body.observed.root, false);
  assert.equal(asking.body.observed.computer, true);
  // The root on this computer: the board's MAC with the locally administered bit flipped.
  assert.equal(asking.body.observed.mac, "080000000001");
  const agreed = await post("/api/root", {
    op: "make-root", mac: asking.body.observed.mac, session: asking.body.observed.session, running: "0",
  });
  assert.equal(agreed.status, 200, JSON.stringify(agreed.body));
  const linked = await until(
    () => post("/api/root", { op: "status" }),
    (r) => r.body.observed?.root && r.body.observed.linked,
  );
  assert.equal(linked.body.observed.capability, "full");
  assert.ok(boards["/simulated/a"].heard.includes("gateway 1"));
  assert.ok(boards["/simulated/a"].gateway);
  assert.ok((await stat(join(root, ".tet/admin/full-root/journal"))).size > 0);
  const asGateway = (await post("/api/host", { op: "device" })).body;
  assert.equal(asGateway.use, "gateway");
  assert.equal(asGateway.device.gateway, true);
  assert.equal(asGateway.device.plays, false);
  assert.equal(asGateway.device.mac, "0a0000000001");

  // As a gateway that also plays: this computer's root tells the gateway its new mode, which restarts it.
  assert.equal((await post("/api/host", { op: "use", as: "gateway-play" })).status, 200);
  await until(() => Promise.resolve(boards["/simulated/a"].heard), (heard) => heard.includes("gateway 2"));
  const playing = await until(
    () => post("/api/host", { op: "device" }),
    (r) => r.body.device?.plays,
  );
  assert.equal(playing.body.use, "gateway-play");
  assert.equal(playing.body.device.gateway, true);
  assert.equal((await post("/api/root", { op: "status" })).body.observed.mac, "080000000001");
  assert.equal(JSON.parse(await readFile(join(root, ".tet/admin/root.json"), "utf8")).plays, true);

  // Back to the root: the gateway becomes an ordinary device first.
  assert.equal((await post("/api/host", { op: "use", as: "root" })).status, 200);
  assert.ok(boards["/simulated/a"].heard.includes("gateway 0"));
  assert.equal(boards["/simulated/a"].gateway, false);
  assert.equal((await post("/api/root", { op: "status" })).body.observed.root, false);

  // Unplugged, and another plugged in: the slot shows that one, and one that is the root already is used as the root.
  boards["/simulated/a"].port?.close();
  delete boards["/simulated/a"];
  boards["/simulated/b"] = new Board("0a0000000002", { root: 1, capability: "full" });
  const next = (await post("/api/host", { op: "device" })).body;
  assert.equal(next.device.mac, "0a0000000002");
  assert.equal(next.use, "root");
  assert.equal((await post("/api/root", { op: "status" })).body.observed.mac, "0a0000000002");
});

test("the root changes only before a game is made ready", async (t) => {
  const boards = { "/simulated/a": new Board("0a0000000001", { root: 1, session: "00000007" }) };
  const { post } = await studio(t, boards);
  const slot = (await post("/api/host", { op: "device" })).body;
  assert.equal(slot.use, "root");
  assert.equal((await post("/api/root", { op: "status" })).body.observed.loaded, true);
  assert.equal((await post("/api/host", { op: "device" })).body.changeable, false);
  const refused = await post("/api/host", { op: "use", as: "gateway" });
  assert.equal(refused.status, 409);
  assert.equal(refused.body.error, "The root changes only before a game is made ready");
  assert.equal((await post("/api/host", { op: "use", as: "phone" })).status, 400);
});

test("a root unplugged with a game made ready is waited for: another device is not taken, the same one is", async (t) => {
  const boards = { "/simulated/a": new Board("0a0000000001", { root: 1, session: "00000007" }) };
  const { root, post } = await studio(t, boards);
  assert.equal((await post("/api/host", { op: "device" })).body.use, "root");
  assert.equal((await post("/api/root", { op: "status" })).body.observed.loaded, true);
  const kept = () => readFile(join(root, ".tet/admin/root.json"), "utf8").then(JSON.parse);
  assert.equal((await kept()).ready, true);

  // Unplugged, and another root plugged in, at its port or another: it is not taken, and the host says which device it
  // waits for.
  boards["/simulated/a"].port?.close();
  const board = boards["/simulated/a"];
  boards["/simulated/a"] = new Board("0a0000000003", { root: 1, session: "00000009" });
  assert.equal((await post("/api/root", { op: "status" })).status, 503);
  assert.equal((await post("/api/host", { op: "device" })).body.missing.mac, "0a0000000001");
  delete boards["/simulated/a"];
  boards["/simulated/b"] = new Board("0a0000000002", { root: 1, capability: "full" });
  const waiting = (await post("/api/host", { op: "device" })).body;
  assert.deepEqual(waiting, {
    device: null,
    use: null,
    changeable: false,
    missing: { kind: "board", port: "/simulated/a", mac: "0a0000000001", serial: null },
  });
  assert.deepEqual(boards["/simulated/b"].heard, ["status"]);
  assert.equal((await post("/api/root", { op: "status" })).status, 503);
  assert.equal((await post("/api/host", { op: "use", as: "root" })).status, 409);
  assert.equal((await kept()).port, "/simulated/a");

  // The same board, back at another port: it is the root again.
  boards["/simulated/c"] = board;
  const back = (await post("/api/host", { op: "device" })).body;
  assert.equal(back.device.mac, "0a0000000001");
  assert.equal(back.device.port, "/simulated/c");
  assert.equal(back.use, "root");
  assert.equal(back.missing, undefined);
  assert.equal((await post("/api/root", { op: "status" })).body.observed.mac, "0a0000000001");
  assert.deepEqual(await kept(), { kind: "board", port: "/simulated/c", mac: "0a0000000001", serial: null, ready: true, plays: false });
  assert.ok(!boards["/simulated/b"].heard.some((line) => line !== "status"));
});

test("a root waited for is given up: the host forgets it, and takes up another root", async (t) => {
  const boards = { "/simulated/a": new Board("0a0000000001", { root: 1, session: "00000007" }) };
  const { root, post } = await studio(t, boards);
  assert.equal((await post("/api/host", { op: "device" })).body.use, "root");
  assert.equal((await post("/api/root", { op: "status" })).body.observed.loaded, true);
  // While the root answers, there is nothing to give up.
  assert.equal((await post("/api/host", { op: "forget" })).status, 409);
  const path = join(root, ".tet/admin/root.json");
  assert.equal(JSON.parse(await readFile(path, "utf8")).ready, true);

  // Unplugged, with another root plugged in: that one is not taken until the host stops waiting.
  const board = boards["/simulated/a"];
  board.port?.close();
  delete boards["/simulated/a"];
  boards["/simulated/b"] = new Board("0a0000000002", { root: 1 });
  assert.equal((await post("/api/host", { op: "device" })).body.missing.mac, "0a0000000001");
  assert.deepEqual(await post("/api/host", { op: "forget" }), { status: 200, body: { use: null } });
  await assert.rejects(readFile(path, "utf8"), { code: "ENOENT" });
  assert.equal((await post("/api/host", { op: "forget" })).status, 409);

  // The next root at the USB is taken up as usual, and can be changed: its root has no game made ready.
  const next = (await post("/api/host", { op: "device" })).body;
  assert.equal(next.missing, undefined);
  assert.equal(next.device.mac, "0a0000000002");
  assert.equal(next.use, "root");
  assert.equal(next.changeable, true);
  assert.equal((await post("/api/root", { op: "status" })).body.observed.mac, "0a0000000002");
  assert.deepEqual(JSON.parse(await readFile(path, "utf8")), {
    kind: "board", port: "/simulated/b", mac: "0a0000000002", serial: null, ready: false, plays: false,
  });
  // The board given up keeps its game.
  assert.equal(board.session, "00000007");
});

test("tet root serves the admin page and the root without Studio", async (t) => {
  const { host, post } = await studio(t, { "/simulated/a": new Board("0a0000000001", { root: 1 }) }, { studio: false });
  assert.equal((await fetch(host.origin + "/", { redirect: "manual" })).headers.get("location"), "/admin/");
  assert.equal((await fetch(host.origin + "/api/tet/project")).status, 404);
  assert.equal((await fetch(host.origin + "/index.html")).status, 404);
  assert.equal((await fetch(host.admin)).status, 200);
  assert.equal((await post("/api/host", { op: "device" })).body.use, "root");
  assert.equal((await post("/api/root", { op: "status" })).body.observed.root, true);
});

test("given a serial port, the root is the device there, though the system does not list it", async (t) => {
  const boards = { "/lease/root": new Board("0a0000000005", { root: 1 }), "/simulated/a": new Board("0a0000000001", { root: 1 }) };
  const ports = serial(boards, { unlisted: ["/lease/root"] });
  // Unsaid, the ports are looked for, and the unlisted one is not among them.
  const found = await studio(t, boards, { serial: ports });
  assert.equal((await found.post("/api/host", { op: "device" })).body.device.port, "/simulated/a");
  await found.host.close();
  const asked = boards["/simulated/a"].heard.length;
  const { root, post } = await studio(t, boards, { serial: ports, serialPort: "/lease/root", studio: false });
  const slot = await post("/api/host", { op: "device" });
  assert.equal(slot.status, 200);
  assert.deepEqual([slot.body.device.port, slot.body.device.mac, slot.body.use], ["/lease/root", "0a0000000005", "root"]);
  assert.equal((await post("/api/root", { op: "status" })).body.observed.mac, "0a0000000005");
  assert.equal(JSON.parse(await readFile(join(root, ".tet/admin/root.json"), "utf8")).port, "/lease/root");
  // The listed one is asked nothing.
  assert.equal(boards["/simulated/a"].heard.length, asked);
});

test("given a serial port, the root chosen at another is left alone, and one with a game made ready is waited for at the port given", async (t) => {
  // tet root of a project whose root.json names `pick`, with the device at `port`.
  const served = async (boards, pick, port) => {
    const base = await mkdtemp(join(tmpdir(), "tet-admin-"));
    const root = join(base, "game");
    await initProject(root);
    await mkdir(join(root, ".tet/admin"), { recursive: true });
    await writeFile(join(root, ".tet/admin/root.json"), JSON.stringify(pick));
    const host = await serve(new Workspace(root), { serial: serial(boards), serialPort: port, studio: false });
    t.after(async () => {
      await host.close();
      await rm(base, { recursive: true, force: true });
    });
    return (fields) =>
      fetch(host.origin + "/api/host", {
        method: "POST", headers: { "Content-Type": "application/x-www-form-urlencoded", "X-Bricks-Admin": "1" }, body: new URLSearchParams(fields),
      }).then((reply) => reply.json());
  };

  // Not made ready: the device at the port given is the root, and the one at the other port is asked nothing.
  const boards = { "/simulated/a": new Board("0a0000000001", { root: 1 }), "/simulated/b": new Board("0a0000000002", { root: 1 }) };
  const post = await served(boards, { kind: "board", port: "/simulated/a", mac: "0a0000000001", serial: null, ready: false }, "/simulated/b");
  const slot = await post({ op: "device" });
  assert.deepEqual([slot.device.port, slot.device.mac, slot.use], ["/simulated/b", "0a0000000002", "root"]);
  assert.deepEqual(boards["/simulated/a"].heard, []);

  // Made ready: only the same device, by its MAC, and only at the port given; another one there leaves it missing.
  const ready = { "/simulated/c": new Board("0a0000000003", { root: 1 }), "/simulated/d": new Board("0a0000000004", { root: 1 }) };
  const wait = await served(ready, { kind: "board", port: "/simulated/c", mac: "0a0000000003", serial: null, ready: true }, "/simulated/d");
  const missing = await wait({ op: "device" });
  assert.equal(missing.device, null);
  assert.deepEqual(missing.missing, { kind: "board", port: "/simulated/c", mac: "0a0000000003", serial: null });
  assert.deepEqual(ready["/simulated/c"].heard, []);
  // The same device comes to the port given.
  ready["/simulated/d"] = ready["/simulated/c"];
  delete ready["/simulated/c"];
  const back = await wait({ op: "device" });
  assert.deepEqual([back.device.port, back.device.mac, back.use], ["/simulated/d", "0a0000000003", "root"]);
});

test("of two that take over a lock left behind at once, one holds the folder", async (t) => {
  const base = await mkdtemp(join(tmpdir(), "tet-lock-"));
  t.after(() => rm(base, { recursive: true, force: true }));
  const gone = spawn(process.execPath, ["-e", ""]);
  await once(gone, "exit");
  for (let trial = 0; trial < 400; ++trial) {
    const folder = join(base, String(trial));
    await mkdir(folder);
    await writeFile(join(folder, "tet.lock"), JSON.stringify({ pid: gone.pid, command: "tet root" }));
    const held = await Promise.allSettled([holdFolder(folder, { command: "one" }), holdFolder(folder, { command: "two" })]);
    const won = held.filter((one) => one.status === "fulfilled");
    assert.equal(won.length, 1, `trial ${trial}: ${held.map((one) => one.reason?.message ?? "held").join("; ")}`);
    assert.match(held.find((one) => one.status === "rejected").reason.message, /uses this folder already/);
    const lock = JSON.parse(await readFile(join(folder, "tet.lock"), "utf8"));
    assert.equal(lock.pid, process.pid);
    await won[0].value.release();
  }
});

test("without the native serial port, the pages are served and only USB says what is missing", async (t) => {
  const missing = serialLoader(async () => {
    throw Error("No native build for this platform");
  });
  const { host, post } = await studio(t, {}, { serial: missing });
  assert.equal((await fetch(host.origin)).status, 200);
  assert.equal((await fetch(host.admin)).status, 200);
  assert.equal((await post("/api/workspace", { op: "list" })).status, 200);
  for (const fields of [{ op: "device" }, { op: "use", as: "root" }]) {
    const refused = await post("/api/host", fields);
    assert.equal(refused.status, 409);
    assert.match(refused.body.error, /native part of the serialport package.*No native build/);
  }
});

test("one tet at a time serves a folder: a second refuses, naming the first, and studio.json stays the first's", async (t) => {
  const { host, root, post } = await studio(t, {});
  const where = () => readFile(join(root, ".tet/studio.json"), "utf8").then(JSON.parse);
  for (const studio of [true, false])
    await assert.rejects(
      serve(new Workspace(root), { serial: serial({}), studio }),
      new RegExp(`^Error: tet studio \\(process ${process.pid}, at ${host.origin.replaceAll(".", "\\.")}\\) uses this folder already`),
    );
  assert.equal((await where()).origin, host.origin);
  assert.equal((await post("/api/workspace", { op: "list" })).status, 200);
  await host.close();
  await assert.rejects(stat(join(root, ".tet/admin/tet.lock")), { code: "ENOENT" });
  await assert.rejects(stat(join(root, ".tet/studio.json")), { code: "ENOENT" });

  // One whose process is gone holds it no more.
  const gone = spawn(process.execPath, ["-e", ""]);
  await once(gone, "exit");
  await writeFile(join(root, ".tet/admin/tet.lock"), JSON.stringify({ pid: gone.pid, command: "tet root" }));
  const next = await serve(new Workspace(root), { serial: serial({}), studio: false });
  assert.equal((await where()).origin, next.origin);
  assert.equal(JSON.parse(await readFile(join(root, ".tet/admin/tet.lock"), "utf8")).command, "tet root");

  // Another process: tet studio on the folder that tet root serves.
  const cli = new URL("../src/cli.mjs", import.meta.url).pathname;
  const second = await new Promise((resolve) =>
    execFile(process.execPath, [cli, "studio", root, "--no-open"], (error, stdout, stderr) => resolve({ error, stderr })),
  );
  assert.equal(second.error?.code, 1);
  assert.match(second.stderr, new RegExp(`^tet root \\(process ${process.pid}, at ${next.origin.replaceAll(".", "\\.")}\\) uses this folder already\\.`));
  assert.equal((await where()).origin, next.origin);
  await next.close();
});
