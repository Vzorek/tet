// Agents in the app (docs/tet.md#agents-in-the-app): the tet MCP server's simulator tools act on an agent session of the project, which
// it starts, with a simulated game of its own in Node; its real tools on the root of the person's tet studio. A page of the app that
// watches a session is played here by its requests.
import test from "node:test";
import assert from "node:assert/strict";
import { cp, mkdir, mkdtemp, readFile, readdir, readlink, realpath, rm, writeFile } from "node:fs/promises";
import ts from "typescript";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StdioClientTransport } from "@modelcontextprotocol/sdk/client/stdio.js";
import { Workspace, initProject } from "../src/workspace.mjs";
import { runProject } from "../src/operations.mjs";
import { serve } from "../src/server.mjs";
import { PageChannel, sessionName, sessionsOf, studioOf } from "../src/agent.mjs";
import { SimulatedSession } from "../src/session.mjs";
import { Board, serial } from "./boards.mjs";
import { SimulatedGame, buttonsOf } from "../../studio/simulator/game.js";
import { simulatorAgent } from "../../studio/simulator/agent.js";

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

/// The person's page of the app: takes what their tet studio passes on, and answers it from a simulated game, as studio/src/main.ts
/// does (`agentAnswer`), until `stop`, which closes it. Its `target` is that of the page: a run with real devices is refused unless the
/// agent may switch it (`switchTarget`). `served` counts the requests it answered.
function page(host, workspace, { target = "simulated" } = {}) {
  const headers = { Authorization: "Bearer " + host.token, "Content-Type": "application/json" };
  const id = Math.random().toString(36).slice(2), closed = new AbortController();
  let game, view, speed = 1, agent, stopped = false, served = 0;
  // As studio/simulator/worker.js.
  const methods = {
    play: (seconds) => { if (!game.frozen) game.play(seconds); return game.view(); },
    step: () => { game.play(1); return game.view(); },
    ask: (form) => game.ask(form),
    takeOver: (i, taken) => { game.takeOver(i, taken); return game.view(); },
    move: (i, x, y) => {
      const { width = 80, height = 60 } = game.scenario.field ?? {};
      game.move(i, x * width, y * height);
      return game.view();
    },
    hold: (i, button, on) => game.hold(i, button, on),
    press: (i, button) => game.press(i, button),
    power: (i, on) => { game.power(i, on); return game.view(); },
    present: (i, card, station, input) => {
      const presented = game.present(i, game.frame.cards[card].name, station, input);
      return { ...game.view(), presented };
    },
    withdraw: (card) => { game.withdraw(card); return game.view(); },
    log: (since, limit, trace) => game.log(since, limit, trace),
  };
  async function run() {
    const { project } = await workspace.read();
    const built = await runProject(project);
    if (!built.ok) return { ok: false, diagnostics: built.diagnostics };
    const { default: create } = await import("../dist/web/wasm/tet_simulator.js");
    const module = await create({ print: () => {}, printErr: () => {} });
    const code = ts.transpileModule(project.files["players.ts"], { compilerOptions: { module: ts.ModuleKind.ESNext, target: ts.ScriptTarget.ES2022 } }).outputText;
    const players = (await import("data:text/javascript," + encodeURIComponent(code))).default;
    const scenario = JSON.parse(project.files["scenario.json"]);
    game?.dispose();
    game = new SimulatedGame(module, { hex: Buffer.from(built.packageBytes).toString("hex"), names: "", name: "game", scenario, players,
      buttons: buttonsOf(project.files) });
    game.prepare();
    game.start();
    view = game.view();
    agent = simulatorAgent({ call: async (method, ...args) => methods[method](...args), view: () => view, show: (next) => { view = next; },
      field: scenario.field, speed: (next) => (next === undefined ? speed : (speed = next)) });
    return agent.state({});
  }
  const answer = async (method, args) => {
    if (method === "run") {
      if (target === "real" && args.switchTarget !== true) throw Error("The person's page shows real devices, where a game may be live");
      target = "simulated";
      return run();
    }
    if (!agent) throw Error("No simulation runs: run one first (simulator_run)");
    return agent[method](args);
  };
  (async () => {
    while (!stopped) {
      const reply = await fetch(host.origin + "/api/tet/agent/next", { method: "POST", headers, body: JSON.stringify({ page: id }), signal: closed.signal })
        .catch(() => null);
      if (stopped) break;
      if (!reply) await new Promise((done) => setTimeout(done, 200));
      const request = await reply?.json().catch(() => null);
      if (!request?.id) continue;
      let body;
      try {
        body = { id: request.id, result: (await answer(request.method, request.args)) ?? null };
      } catch (e) {
        body = { id: request.id, error: e.message };
      }
      ++served;
      // tet studio may have stopped meanwhile, at the end of a test.
      await fetch(host.origin + "/api/tet/agent/answer", { method: "POST", headers, body: JSON.stringify(body) }).catch(() => null);
    }
  })();
  return {
    target: () => target,
    stop: () => { stopped = true; closed.abort(); game?.dispose(); game = null; },
    served: () => served,
  };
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
  // What it says goes to its log, which outlives the MCP server, not to a pipe that would end with it.
  const log = await realpath(join(root, ".tet/sessions/agent/log"));
  assert.match(await readFile(log, "utf8"), /^http:\S+$/m);
  if (process.platform === "linux")
    for (const fd of [1, 2]) assert.equal(await readlink(`/proc/${found.pid}/fd/${fd}`), log);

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

  const loaded = await call("simulator_present_card", { device: "Ann", card: "Truck 1", station: "North" });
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
  const play = (kept, setups) => {
    const game = new SimulatedGame(module, { setups, hex: Buffer.from(built.packageBytes).toString("hex"), names: "", name: "game", scenario,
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
  // The game's own setups stand beside the scenario's, which gives way to their numbers, and stays the one made ready.
  const named = () => state.setups.map((s) => `${s.number} ${s.name}`);
  const own = (number, name) => ({ number, name, game: kept.base.game, values: "", devices: "", cards: "" });
  assert.deepEqual(named(), ["1 Scenario"]);
  ({ kept, state } = play(kept, [own(1, "Saturday")]));
  assert.deepEqual(named(), ["2 Scenario", "1 Saturday"]);
  ({ kept, state } = play(kept, [own(1, "Sunday"), own(2, "Monday")]));
  assert.deepEqual(named(), ["3 Scenario", "1 Sunday", "2 Monday"]);
  ({ kept, state } = play(kept, [own(2, "Monday")]));
  assert.deepEqual(named(), ["3 Scenario", "2 Monday"]);
  assert.equal(kept.setup, setup);
  assert.deepEqual(state.sessions.map((s) => s.setup.id), [setup]);
  // As many as a workspace holds leave no room for one of them, and the game is made ready all the same.
  ({ kept, state } = play(null, Array.from({ length: 16 }, (_, i) => own(i + 1, "Own " + (i + 1)))));
  assert.equal(state.setups.length, 16);
  assert.equal(state.sessions[0].setup.id, kept.setup);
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

  // The person's session is as it was: its studio.json and lock, its workspace, its root. No page of theirs was needed.
  assert.equal(await readFile(join(root, ".tet/studio.json"), "utf8"), before.studio);
  assert.equal(await readFile(join(root, ".tet/admin/tet.lock"), "utf8"), before.lock);
  assert.deepEqual((await admin("/api/workspace", { op: "list" })).state, before.workspace);
  assert.equal(board.heard.length, before.heard);
  // The real tools still read the person's root.
  assert.equal((await call("real_state")).value.observed.mac, "0a0000000009");

  // Sessions by name or port: the agent's own by its port, another by its name; never the person's.
  assert.equal((await call("simulator_state", { session: Number(new URL(found.origin).port) })).value.time, stepped.value.time);
  // Its port as digits in a text is the same, never a new session's name.
  assert.equal((await call("simulator_state", { session: new URL(found.origin).port })).value.time, stepped.value.time);
  assert.equal(sessionName(new URL(found.origin).port), false);
  // The person's port is the person's session, whose page is not open here.
  assert.match((await call("simulator_state", { session: Number(new URL(host.origin).port) })).value, /No page of the app is open/);
  assert.match((await call("simulator_state", { session: "person" })).value, /No page of the app is open/);
  assert.match((await call("simulator_state", { session: "Other one" })).value, /small letters/);
  assert.equal(sessionName("person"), false);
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

test("told to, an agent plays in the person's own page, and switches it from real devices only when it may", async (t) => {
  const board = new Board("0a0000000009", { root: 1, capability: "full", session: "0000beef" });
  const { host, root, workspace, call } = await studio(t, { "/simulated/r": board });
  // The person's page shows the real game: a run there is refused, unless the agent may switch it.
  const app = page(host, workspace, { target: "real" });
  t.after(() => app.stop());
  await new Promise((done) => setTimeout(done, 200));
  const refused = await call("simulator_run", { session: "person" });
  assert.equal(refused.isError, true);
  assert.match(refused.value, /real devices/);
  assert.equal(app.target(), "real");

  const ran = await call("simulator_run", { session: "person", switchTarget: true });
  assert.equal(ran.isError, false, JSON.stringify(ran.value));
  assert.equal(app.target(), "simulated");
  assert.deepEqual(ran.value.session, { name: "person", address: host.url });
  assert.deepEqual(ran.value.devices.map((d) => d.name), ["Root", "Red player", "Blue player"]);
  // By its port too, and each tool acts there.
  const port = Number(new URL(host.origin).port);
  assert.equal((await call("simulator_move", { session: port, device: 2, x: 40, y: 45 })).value.x, 40);
  assert.equal((await call("simulator_state", { session: "person" })).value.devices[2].x, 40);

  // Without a session, the agent's own, which the person's page knows nothing of.
  const served = app.served();
  const own = await call("simulator_state");
  assert.match(own.value, /No simulation runs/);
  assert.equal(app.served(), served);
  assert.ok((await sessionOf(root)).origin !== host.origin);
});

test("of two pages of the person's session, the first takes an agent's requests until it closes", async (t) => {
  const { host, workspace, call } = await studio(t);
  const first = page(host, workspace);
  await new Promise((done) => setTimeout(done, 200));
  const second = page(host, workspace);
  t.after(() => { first.stop(); second.stop(); });
  await new Promise((done) => setTimeout(done, 200));
  // Each asks without a simulation: the first answers every one, the second none.
  for (let i = 0; i < 6; ++i) assert.match((await call("simulator_state", { session: "person" })).value, /No simulation runs/);
  assert.deepEqual([first.served(), second.served()], [6, 0]);
  // Closed, the first gives way to the second, which keeps them.
  first.stop();
  const ran = await call("simulator_run", { session: "person" });
  assert.equal(ran.isError, false, JSON.stringify(ran.value));
  assert.equal((await call("simulator_state", { session: "person" })).value.devices.length, 3);
  assert.deepEqual([first.served(), second.served()], [6, 2]);
});

test("a page that reloads while it holds an agent's request gives it back at once", async () => {
  const channel = new PageChannel();
  const early = () => new Promise((done) => setTimeout(done, 20));
  // The page takes the request, and reloads: the app asks again under a new name, and gets it.
  const first = channel.next(null, 1000, "a");
  const asked = channel.ask("state", {}, 5000);
  assert.equal((await first).method, "state");
  const again = await channel.next(null, 1000, "b");
  assert.equal(again.method, "state");
  assert.equal(channel.answer(again.id, { result: 7 }), true);
  assert.equal(await asked, 7);

  // Under the same name, as a page that keeps it: what it took and did not answer, it gets again.
  const taken = channel.next(null, 1000, "b");
  const second = channel.ask("run", {}, 5000);
  const request = await taken;
  assert.equal((await channel.next(null, 1000, "b")).id, request.id);
  channel.answer(request.id, { result: "ran" });
  assert.equal(await second, "ran");

  // A second page that was open all along waits, while the first works on a request: it takes nothing of it.
  const busy = channel.next(null, 1000, "b");
  const open = channel.next(null, 100, "c");
  const third = channel.ask("build", {}, 5000);
  const working = await busy;
  assert.equal(working.method, "build");
  assert.equal(await open, null);
  await early();
  assert.equal(await channel.next(null, 50, "c"), null);
  channel.answer(working.id, { result: "built" });
  assert.equal(await third, "built");
  channel.close();
});

/// A new project in a folder of its own, which goes after `t`, with `players` as its players.ts if given.
async function project(t, players = null) {
  const base = await mkdtemp(join(tmpdir(), "tet-agent-"));
  t.after(() => rm(base, { recursive: true, force: true }));
  const root = join(base, "game");
  await initProject(root);
  if (players) await writeFile(join(root, "players.ts"), players((await readFile(join(root, "players.ts"), "utf8"))));
  return root;
}

test("a studio.json left from before acts on no other project's tet at its port", async (t) => {
  const mine = await project(t), other = await project(t);
  const board = new Board("0a0000000009", { root: 1, capability: "full", session: "0000beef" });
  const host = await serve(new Workspace(other), { serial: serial({ "/simulated/r": board }), studio: false });
  t.after(() => host.close());
  await fetch(host.origin + "/api/host", {
    method: "POST", headers: { "Content-Type": "application/x-www-form-urlencoded", "X-Bricks-Admin": "1" }, body: "op=device",
  });
  assert.equal((await studioOf(other).root("op=status")).observed.mac, "0a0000000009");
  // This project's tet root stopped without a word, and the other project's took its port.
  await mkdir(join(mine, ".tet"), { recursive: true });
  await writeFile(join(mine, ".tet/studio.json"), JSON.stringify({ origin: host.origin, token: null, pid: process.pid }));
  await assert.rejects(studioOf(mine).root("op=status"), /another project/);
  const heard = board.heard.length;
  await assert.rejects(studioOf(mine).root("op=correct&device=0a0000000001&values=3-7"), /another project/);
  assert.equal(board.heard.length, heard);
  // One whose process is gone says that it does not run.
  const gone = (await import("node:child_process")).spawn(process.execPath, ["-e", ""]);
  await new Promise((done) => gone.once("exit", done));
  await writeFile(join(mine, ".tet/studio.json"), JSON.stringify({ origin: host.origin, token: null, pid: gone.pid }));
  await assert.rejects(studioOf(mine).root("op=status"), /tet studio does not run for this project/);
});

test("two MCP servers that start the same agent session at once share it", async (t) => {
  const root = await project(t);
  const first = sessionsOf(root), second = sessionsOf(root);
  t.after(async () => {
    const found = await sessionOf(root).catch(() => null);
    first.close();
    second.close();
    if (found) process.kill(found.pid);
    for (let i = 0; i < 100 && found && running(found.pid); ++i) await new Promise((done) => setTimeout(done, 100));
  });
  const [one, two] = await Promise.all([first.session("both"), second.session("both")]);
  assert.equal(one.pid, two.pid);
  assert.equal(one.origin, two.origin);
});

test("an agent session keeps what Prepare made across games and restarts, and plays the same build again", async (t) => {
  const root = await project(t);
  const workspace = new Workspace(root);
  const folder = join(root, ".tet/sessions/kept");
  const kept = () => readFile(join(folder, "kept.json"), "utf8").then(JSON.parse);
  const host = await serve(workspace, { session: "kept" });
  t.after(() => host.close());
  const found = { origin: host.origin, token: host.token };
  assert.match((await pageAsks(found, "/api/tet/session/run", { again: true })).body.error, /No simulation ran yet/);
  const ran = await pageAsks(found, "/api/tet/agent", { method: "run" });
  assert.equal(ran.status, 200, JSON.stringify(ran.body));
  const first = await kept();
  assert.ok(first.setup && first.session, JSON.stringify(first).slice(0, 200));

  // Play it again from the start: the same build, a new simulation, which takes up the same setup.
  const again = await pageAsks(found, "/api/tet/session/run", { again: true });
  assert.equal(again.status, 200, JSON.stringify(again.body));
  assert.equal(again.body.run, 2);
  assert.equal(again.body.game.name, "game");
  const second = await kept();
  assert.equal(second.setup, first.setup);
  assert.notEqual(second.session, first.session);

  // The session stops, and starts again: its next game takes up what the folder kept.
  await host.close();
  const next = new SimulatedSession(workspace, folder);
  t.after(() => next.close());
  await next.answer("run");
  assert.equal((await kept()).setup, first.setup);
});

test("an agent session stops a step that takes over 10 seconds, and says why", async (t) => {
  // A player that, once at a place, loops without an end.
  const root = await project(t, (text) => text.replace('player.press("discover");', 'while (Date.now()); player.press("discover");'));
  const session = new SimulatedSession(new Workspace(root), join(root, ".tet/sessions/endless"));
  t.after(() => session.close());
  await session.answer("run");
  await session.answer("speed", { speed: 20 });
  let why = null;
  for (const end = Date.now() + 90000; !why && Date.now() < end; await new Promise((done) => setTimeout(done, 500)))
    why = await session.answer("state").then(() => null, (e) => e.message);
  assert.match(why, /The simulation was stopped: for 10 seconds it did not answer/);
  assert.equal(session.watch().ended, why);
});

test("an engine that stops while a session's game loads says so", async (t) => {
  // Its process ends as it takes up players.ts; the build's, which reads it too, goes on. The build's own globals shadow
  // `process` (docs/compiler.md#running-the-definition); code made of a string reaches the real one.
  const root = await project(t, (text) => 'const real = Function("return globalThis")() as any;\n' +
    'if (real.process.argv[1].endsWith("session-engine.mjs")) real.process.exit(3);\n' + text);
  const session = new SimulatedSession(new Workspace(root), join(root, ".tet/sessions/crash"));
  t.after(() => session.close());
  await assert.rejects(session.answer("run"), /The simulation's engine stopped while it loaded the game/);
});
