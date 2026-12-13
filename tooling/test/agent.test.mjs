// Agents in the app (docs/tet.md#agents-in-the-app): the tet MCP server's simulator tools act on an agent session of the project, which
// it starts, with a simulated game of its own in Node; its real tools on the root of the person's tet studio. A page of the app that
// watches a session is played here by its requests.
import test from "node:test";
import assert from "node:assert/strict";
import { cp, mkdtemp, readFile, readdir, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StdioClientTransport } from "@modelcontextprotocol/sdk/client/stdio.js";
import { Workspace, initProject } from "../src/workspace.mjs";
import { runProject } from "../src/operations.mjs";
import { serve } from "../src/server.mjs";
import { Board, serial } from "./boards.mjs";
import { SimulatedGame, buttonsOf } from "../../studio/simulator/game.js";

/// `tet studio` and `tet mcp` for a new project, or for a copy of the game folder `from`.
async function studio(t, boards = {}, from = null) {
  const base = await mkdtemp(join(tmpdir(), "tet-agent-"));
  const root = join(base, "game");
  if (from) await cp(from, root, { recursive: true });
  else await initProject(root);
  const workspace = new Workspace(root);
  const host = await serve(workspace, { serial: serial(boards) });
  const client = new Client({ name: "tet-test", version: "1" });
  await client.connect(new StdioClientTransport({ command: process.execPath, args: [resolve("src/cli.mjs"), "mcp", root], stderr: "pipe" }));
  t.after(async () => {
    // The sessions that the MCP server started stop with it, before their folder goes.
    const pids = [];
    for (const name of await readdir(join(root, ".tet/sessions")).catch(() => []))
      pids.push(await sessionOf(root, name).then((found) => found.pid, () => 0));
    await client.close();
    for (let i = 0; i < 100 && pids.some(running); ++i) await new Promise((done) => setTimeout(done, 100));
    await host.close();
    await rm(base, { recursive: true, force: true });
  });
  const call = async (name, args = {}) => {
    const { content, isError } = await client.callTool({ name, arguments: args }, undefined, { timeout: 300000 });
    const text = content[0].text;
    let value = text;
    try {
      value = JSON.parse(text);
    } catch {
      /* A refusal's text. */
    }
    return { value, isError: !!isError };
  };
  return { host, root, workspace, call, client };
}

/// Whether process `pid` runs.
function running(pid) {
  try {
    process.kill(pid, 0);
    return true;
  } catch {
    return false;
  }
}

/// A request of a page of the app to the session at `found` (`origin`, `token`): `{ status, body }`.
async function pageAsks(found, path, body = {}) {
  const reply = await fetch(found.origin + path, {
    method: "POST", headers: { Authorization: "Bearer " + found.token, "Content-Type": "application/json" }, body: JSON.stringify(body),
  });
  return { status: reply.status, body: await reply.json() };
}

/// What `session.json` of agent session `name` says.
const sessionOf = (root, name = "agent") => readFile(join(root, ".tet/sessions", name, "session.json"), "utf8").then(JSON.parse);

test("an agent plays the game of its own session, which a page of the app watches", async (t) => {
  const { host, root, call } = await studio(t);
  const person = await readFile(join(root, ".tet/studio.json"), "utf8");

  // Its session starts on first use, before a simulation runs.
  const none = await call("simulator_press", { device: 1, button: "discover" });
  assert.match(none.value, /No simulation runs/);
  const found = await sessionOf(root);
  assert.notEqual(found.origin, host.origin);
  assert.equal(found.session, "agent");
  assert.equal(await readFile(join(root, ".tet/studio.json"), "utf8"), person);
  const lock = JSON.parse(await readFile(join(root, ".tet/sessions/agent/tet.lock"), "utf8"));
  assert.deepEqual([lock.command, lock.pid, lock.origin], ["tet studio --session agent", found.pid, found.origin]);

  const ran = await call("simulator_run");
  assert.equal(ran.isError, false, JSON.stringify(ran.value));
  assert.deepEqual(ran.value.devices.map((d) => d.name), ["Root", "Red player", "Blue player"]);
  assert.equal(ran.value.paused, false);
  assert.deepEqual([ran.value.devices[2].x, ran.value.devices[2].y], [25, 25]);
  // Its address, for the person to open.
  assert.deepEqual(ran.value.session, { name: "agent", address: found.origin + "/#tet=" + found.token });

  // A page that opens the session watches the same game: time passes in the session, and what the page does, the agent sees.
  const watched = await pageAsks(found, "/api/tet/session/watch");
  assert.equal(watched.status, 200);
  assert.equal(watched.body.run, 1);
  assert.deepEqual(watched.body.game.scenario.devices.map((d) => d.name), ["Root", "Red player", "Blue player"]);
  const seen = await pageAsks(found, "/api/tet/session/call", { run: 1, method: "play", args: [0] });
  assert.equal(seen.status, 200, JSON.stringify(seen.body));
  await new Promise((done) => setTimeout(done, 600));
  const later = await pageAsks(found, "/api/tet/session/call", { run: 1, method: "play", args: [0] });
  assert.ok(later.body.result.time > seen.body.result.time, JSON.stringify([seen.body.result.time, later.body.result.time]));
  assert.equal((await pageAsks(found, "/api/tet/session/call", { run: 1, method: "takeOver", args: [2, true] })).status, 200);
  assert.equal((await call("simulator_state")).value.devices[2].taken, true);
  assert.equal((await pageAsks(found, "/api/tet/session/call", { run: 1, method: "takeOver", args: [2, false] })).status, 200);
  assert.match((await pageAsks(found, "/api/tet/session/call", { run: 7, method: "play", args: [0] })).body.error, /another simulation/);
  assert.match((await pageAsks(found, "/api/tet/session/call", { run: 1, method: "load", args: [] })).body.error, /cannot load/);
  // The session has simulated devices alone.
  assert.equal((await fetch(found.origin + "/admin/")).status, 404);
  assert.equal((await fetch(found.origin + "/api/root", { method: "POST" })).status, 404);

  // Pressing takes the player over.
  const pressed = await call("simulator_press", { device: "Red player", button: "discover" });
  assert.equal(pressed.isError, false, JSON.stringify(pressed.value));
  assert.equal(typeof pressed.value.accepted, "boolean");
  assert.equal((await call("simulator_hold", { device: 1, button: "discover" })).isError, false);
  assert.equal((await call("simulator_release", { device: 1, button: "discover" })).isError, false);

  assert.match((await call("simulator_step")).value, /pause it first/);
  const paused = await call("simulator_pause");
  assert.equal(paused.value.paused, true, JSON.stringify(paused.value));
  const stepped = await call("simulator_step", { seconds: 3 });
  assert.equal(stepped.value.time, paused.value.time + 3);
  assert.equal((await call("simulator_resume")).value.paused, false);

  const moved = await call("simulator_move", { device: 2, x: 40, y: 45 });
  assert.deepEqual([moved.value.x, moved.value.y, moved.value.taken], [40, 45, true]);
  assert.equal((await call("simulator_take_over", { device: 2, taken: false })).value.taken, false);
  assert.equal((await call("simulator_remove_device", { device: "Blue player" })).value.on, false);
  assert.match((await call("simulator_press", { device: 2, button: "discover" })).value, /switched off/);
  assert.equal((await call("simulator_add_device", { device: 2 })).value.on, true);
  assert.equal((await call("simulator_add_device", {})).isError, true);
  assert.equal((await call("simulator_speed", { speed: 5 })).value.speed, 5);
  assert.equal((await call("simulator_state")).value.speed, 5);
  assert.equal((await pageAsks(found, "/api/tet/session/call", { run: 1, method: "play", args: [0] })).body.speed, 5);
  assert.match((await call("simulator_present_card", { device: 1, card: "a" })).value, /has no card called "a"/);

  // The event logs: the god's, of what changed and who did what; the root's, of what it heard.
  const god = await call("simulator_log", { limit: 2000 });
  assert.ok(god.value.entries.some((e) => e.device === "Red player" && e.did === "presses discover"), JSON.stringify(god.value).slice(0, 2000));
  assert.ok(god.value.entries.some((e) => e.device === "Blue player" && e.did === "switched off"));
  assert.ok((await call("simulator_log", { limit: 5, trace: true })).value.entries.length <= 5);
  const heard = await call("simulator_log", { view: "root" });
  assert.equal(heard.value.observed.root, true, JSON.stringify(heard.value));
  assert.ok(heard.value.encounters || heard.value.refused?.live);
  const known = await call("simulator_state", { view: "root" });
  assert.equal(known.value.root.observed.root, true);
  assert.ok(known.value.root.devices || known.value.root.refused?.devices, JSON.stringify(known.value));
});

test("an agent reads a real game and corrects it only when confirmed", async (t) => {
  const board = new Board("0a0000000009", { root: 1, capability: "full", session: "0000beef" });
  const { host, call } = await studio(t, { "/simulated/r": board });
  // The page takes up the device at the USB that is the root, as the admin page does.
  await fetch(host.origin + "/api/host", {
    method: "POST", headers: { "Content-Type": "application/x-www-form-urlencoded", "X-Bricks-Admin": "1" }, body: "op=device",
  });

  const state = await call("real_state");
  assert.equal(state.isError, false, JSON.stringify(state.value));
  assert.equal(state.value.observed.mac, "0a0000000009");
  assert.equal(state.value.observed.session, "0000beef");

  const values = { kind: "values", device: "0a:00:00:00:00:01", values: { 3: 7, "4.2": 1 } };
  const unconfirmed = await call("real_correct", values);
  assert.equal(unconfirmed.isError, true);
  assert.ok(!board.heard.some((line) => line.startsWith("correct")));
  assert.equal((await call("real_correct", { ...values, confirm: true, values: undefined })).isError, true);

  const corrected = await call("real_correct", { ...values, confirm: true });
  assert.equal(corrected.isError, false, JSON.stringify(corrected.value));
  assert.ok(board.heard.includes("correct 0a0000000001 3 7 4:2 1"), board.heard.join("\n"));
  const shared = await call("real_correct", { kind: "shared", confirm: true, change: "add", slot: 1, amount: 2, after: "0000000000000000" });
  assert.equal(shared.isError, false, JSON.stringify(shared.value));
  const conflict = await call("real_correct", { kind: "conflict", confirm: true, answer: "dismiss", device: "0a0000000001", time: 5 });
  assert.equal(conflict.isError, false, JSON.stringify(conflict.value));
});

test("an agent holds a player's card to a station in card-trucks", async (t) => {
  const { call } = await studio(t, {}, resolve("../ts/games/card-trucks"));

  const ran = await call("simulator_run");
  assert.equal(ran.isError, false, JSON.stringify(ran.value));
  assert.deepEqual(ran.value.devices.map((d) => d.name), ["Office", "North", "South", "Ann", "Ben"]);
  assert.deepEqual(ran.value.devices[3].cards.map((c) => c.name), ["Truck 1"]);
  assert.equal((await call("simulator_pause")).value.paused, true);

  // Ann is far from North: the visit is refused until she stands there.
  assert.match((await call("simulator_present_card", { device: "Ann", card: "Truck 2" })).value, /has no card called "Truck 2"/);
  assert.match((await call("simulator_present_card", { device: "Ann", card: "Truck 1", station: "North" })).value, /not at touch distance/);
  assert.equal((await call("simulator_move", { device: "Ann", x: 21, y: 20 })).value.taken, true);
  assert.match((await call("simulator_present_card", { device: "Ann", card: "Truck 1", station: "Office" })).value, /no card reader/);

  const loaded = await call("simulator_present_card", { device: "Ann", card: "Truck 1", station: "North", input: "load" });
  assert.equal(loaded.isError, false, JSON.stringify(loaded.value));
  assert.equal(loaded.value.card.held, true, JSON.stringify(loaded.value));
  assert.equal(loaded.value.card.station, "North");
  assert.ok("outcome" in loaded.value, JSON.stringify(loaded.value));
  // Held at the station she touches, by default.
  const bought = await call("simulator_present_card", { device: "Ann", card: "Truck 1", input: "buy" });
  assert.equal(bought.isError, false, JSON.stringify(bought.value));

  const away = await call("simulator_withdraw_card", { card: "Truck 1" });
  assert.equal(away.isError, false, JSON.stringify(away.value));
  assert.equal(away.value.held, false);
  assert.equal((await call("simulator_withdraw_card", { card: "Truck 9" })).isError, true);

  const god = await call("simulator_log", { limit: 2000 });
  assert.ok(god.value.entries.some((e) => e.device === "Ann" && e.did === "holds card Truck 1 to North"), JSON.stringify(god.value).slice(0, 2000));
  assert.ok(god.value.entries.some((e) => e.device === "Ann" && e.did === "takes card Truck 1 away"));
});

test("the simulated root keeps its workspace and what Prepare made for the next game of the project", async (t) => {
  const base = await mkdtemp(join(tmpdir(), "tet-kept-"));
  t.after(() => rm(base, { recursive: true, force: true }));
  const root = join(base, "game");
  await initProject(root);
  const { project } = await new Workspace(root).read();
  const built = await runProject(project);
  assert.ok(built.ok, JSON.stringify(built.diagnostics));
  const { default: create } = await import("../dist/web/wasm/tet_simulator.js");
  const module = await create({ print: () => {}, printErr: () => {} });
  const scenario = JSON.parse(project.files["scenario.json"]);
  const play = (kept) => {
    const game = new SimulatedGame(module, { hex: Buffer.from(built.packageBytes).toString("hex"), names: "", name: "game", scenario,
      players: {}, buttons: buttonsOf(project.files), kept });
    try {
      game.prepare();
      return { kept: game.keep(), state: game.execute("op=list").state };
    } finally {
      game.dispose();
    }
  };
  // As the worker gives it to the page: what the next game takes up.
  let { kept, state } = play(null);
  assert.ok(kept.workspace && kept.setup && kept.base && kept.session, JSON.stringify(kept).slice(0, 200));
  assert.deepEqual(state.sessions.map((s) => s.id), [kept.session]);
  const setup = kept.setup;
  // The next games take up the same setup, and the session before goes: the workspace does not fill up.
  for (let i = 0; i < 3; ++i) {
    const before = kept.session;
    ({ kept, state } = play(kept));
    assert.equal(kept.setup, setup);
    assert.notEqual(kept.session, before);
    assert.deepEqual(state.sessions.map((s) => s.id), [kept.session]);
    assert.deepEqual(state.setups.map((s) => s.id), [setup]);
  }
});

test("an agent's simulation leaves the person's tet studio on real devices alone", async (t) => {
  const board = new Board("0a0000000009", { root: 1, capability: "full", session: "0000beef" });
  const { host, root, call, client } = await studio(t, { "/simulated/r": board });
  const admin = (path, fields) =>
    fetch(host.origin + path, {
      method: "POST", headers: { "Content-Type": "application/x-www-form-urlencoded", "X-Bricks-Admin": "1" }, body: new URLSearchParams(fields),
    }).then((reply) => reply.json());
  // The person's page takes up the root at the USB, and watches the real game.
  assert.equal((await admin("/api/host", { op: "device" })).use, "root");
  const before = {
    studio: await readFile(join(root, ".tet/studio.json"), "utf8"),
    lock: await readFile(join(root, ".tet/admin/tet.lock"), "utf8"),
    workspace: (await admin("/api/workspace", { op: "list" })).state,
    heard: board.heard.length,
  };

  const ran = await call("simulator_run");
  assert.equal(ran.isError, false, JSON.stringify(ran.value));
  const found = await sessionOf(root);
  assert.notEqual(new URL(found.origin).port, new URL(host.origin).port);
  assert.equal(ran.value.session.address, found.origin + "/#tet=" + found.token);

  // The agent's tools act on its session.
  assert.equal((await call("simulator_pause")).value.paused, true);
  const stepped = await call("simulator_step", { seconds: 2 });
  const there = await pageAsks(found, "/api/tet/session/call", { run: 1, method: "play", args: [0] });
  assert.equal(there.body.result.time, stepped.value.time);
  assert.equal(there.body.result.flowing, false);
  assert.equal((await call("simulator_state", { view: "root" })).value.root.observed.root, true);

  // The person's session is as it was: its studio.json and lock, its workspace, its root; and it takes no agent's requests.
  assert.equal(await readFile(join(root, ".tet/studio.json"), "utf8"), before.studio);
  assert.equal(await readFile(join(root, ".tet/admin/tet.lock"), "utf8"), before.lock);
  assert.deepEqual((await admin("/api/workspace", { op: "list" })).state, before.workspace);
  assert.equal(board.heard.length, before.heard);
  const asked = await fetch(host.origin + "/api/tet/agent", {
    method: "POST", headers: { Authorization: "Bearer " + host.token, "Content-Type": "application/json" }, body: JSON.stringify({ method: "state" }),
  });
  assert.equal(asked.status, 404);
  // The real tools still read the person's root.
  assert.equal((await call("real_state")).value.observed.mac, "0a0000000009");

  // Sessions by name or port: the agent's own by its port, another by its name; never the person's.
  assert.equal((await call("simulator_state", { session: Number(new URL(found.origin).port) })).value.time, stepped.value.time);
  assert.match((await call("simulator_state", { session: Number(new URL(host.origin).port) })).value, /person's own tet studio/);
  assert.match((await call("simulator_state", { session: "Other one" })).value, /small letters/);
  const other = await call("simulator_state", { session: "second" });
  assert.match(other.value, /No simulation runs/);
  const second = await sessionOf(root, "second");
  assert.notEqual(second.origin, found.origin);

  // The sessions that the MCP server started stop with it.
  await client.close();
  for (let i = 0; i < 100 && (running(found.pid) || running(second.pid)); ++i) await new Promise((done) => setTimeout(done, 100));
  assert.equal(running(found.pid), false);
  assert.equal(running(second.pid), false);
  await assert.rejects(sessionOf(root), { code: "ENOENT" });
});
