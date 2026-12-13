// Agents in the app (docs/tet.md#agents-in-the-app): the tet MCP server's tools reach the simulation of the app's page through
// tet studio, and the root of tet studio. The page here is the simulator's own agent (studio/simulator/agent.js) over a simulated
// game in Node, answering as the app's page does (studio/src/agent.ts).
import test from "node:test";
import assert from "node:assert/strict";
import { cp, mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import ts from "typescript";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StdioClientTransport } from "@modelcontextprotocol/sdk/client/stdio.js";
import { Workspace, initProject } from "../src/workspace.mjs";
import { runProject } from "../src/operations.mjs";
import { serve } from "../src/server.mjs";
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
    await client.close();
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
  return { host, root, workspace, call };
}

/// The app's page: takes what tet studio passes on, and answers it from a simulated game, until `stop`, which closes it. `served` counts
/// the requests it answered.
function page(host, workspace) {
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
    if (method === "run") return run();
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
    stop: () => { stopped = true; closed.abort(); game?.dispose(); game = null; },
    served: () => served,
  };
}

test("an agent plays the simulation of the app's page through tet studio", async (t) => {
  const { host, root, workspace, call } = await studio(t);
  const where = JSON.parse(await readFile(join(root, ".tet/studio.json"), "utf8"));
  assert.equal(where.origin, host.origin);
  assert.equal(where.token, host.token);

  // No page is open.
  const none = await call("simulator_state");
  assert.equal(none.isError, true);
  assert.match(none.value, /No page of the app is open/);

  const app = page(host, workspace);
  t.after(() => app.stop());
  await new Promise((done) => setTimeout(done, 200));
  assert.match((await call("simulator_press", { device: 1, button: "discover" })).value, /No simulation runs/);

  const ran = await call("simulator_run");
  assert.equal(ran.isError, false, JSON.stringify(ran.value));
  assert.deepEqual(ran.value.devices.map((d) => d.name), ["Root", "Red player", "Blue player"]);
  assert.equal(ran.value.paused, false);
  assert.deepEqual([ran.value.devices[2].x, ran.value.devices[2].y], [25, 25]);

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
  const { host, workspace, call } = await studio(t, {}, resolve("../ts/games/card-trucks"));
  const app = page(host, workspace);
  t.after(() => app.stop());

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

test("of two pages of the app, the first takes an agent's requests until it closes", async (t) => {
  const { host, workspace, call } = await studio(t);
  const first = page(host, workspace);
  await new Promise((done) => setTimeout(done, 200));
  const second = page(host, workspace);
  t.after(() => { first.stop(); second.stop(); });
  await new Promise((done) => setTimeout(done, 200));
  // Each asks without a simulation: the first answers every one, the second none.
  for (let i = 0; i < 6; ++i) assert.match((await call("simulator_state")).value, /No simulation runs/);
  assert.deepEqual([first.served(), second.served()], [6, 0]);
  // Closed, the first gives way to the second, which keeps them.
  first.stop();
  const ran = await call("simulator_run");
  assert.equal(ran.isError, false, JSON.stringify(ran.value));
  assert.equal((await call("simulator_state")).value.devices.length, 3);
  assert.deepEqual([first.served(), second.served()], [6, 2]);
});
