import test from "node:test";
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { mkdtemp, mkdir, readFile, readdir, writeFile, symlink, rm, stat } from "node:fs/promises";
import { homedir, tmpdir } from "node:os";
import { createServer } from "node:net";
import { join, resolve } from "node:path";
import { execFile, spawn } from "node:child_process";
import { promisify } from "node:util";
import { Workspace, initProject } from "../src/workspace.mjs";
import { runProject } from "../src/operations.mjs";
import { serve } from "../src/server.mjs";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StdioClientTransport } from "@modelcontextprotocol/sdk/client/stdio.js";
const exec = promisify(execFile);
// The format version a root of this Tet says (docs/storage.md#format-version).
const format = (await readFile(new URL("../../include/bricks/tet/format.hpp", import.meta.url), "utf8")).match(/format_version = (\d+);/)[1];
async function fixture(t) {
  const base = await mkdtemp(join(tmpdir(), "tet-tools-"));
  t.after(() => rm(base, { recursive: true, force: true }));
  const root = join(base, "game");
  await initProject(root);
  return new Workspace(root);
}
test("disk edits, conflict detection, path confinement and initialization", async (t) => {
  const ws = await fixture(t),
    first = await ws.read();
  first.project.files["folder/helper.ts"] = "export const value = 2;";
  const next = await ws.save(first.project, first.revision);
  assert.equal(
    await readFile(join(ws.root, "folder/helper.ts"), "utf8"),
    "export const value = 2;",
  );
  await assert.rejects(
    ws.save(first.project, first.revision),
    /changed on disk/,
  );
  await assert.rejects(initProject(ws.root), /EEXIST/);
  const bad = structuredClone(next.project);
  bad.files["../escape.ts"] = "";
  await assert.rejects(ws.save(bad, next.revision), /Invalid project file/);
  const alternate = structuredClone(next.project);
  alternate.files["notes.ts"] = "export const concurrent = true;";
  const saves = await Promise.allSettled([
    ws.save(alternate, next.revision),
    new Workspace(ws.root).save(alternate, next.revision),
  ]);
  assert.equal(
    saves.filter((result) => result.status === "fulfilled").length,
    1,
  );
  const current = await ws.read();
  const reserved = structuredClone(next.project);
  reserved.files["node_modules/out.ts"] = "escape";
  await assert.rejects(
    ws.save(reserved, current.revision),
    /Reserved project path/,
  );
  await symlink(join(ws.root, "game.ts"), join(ws.root, "linked.ts"));
  await assert.rejects(ws.read(), /symlinks/);
});
test("the new game pauses, and starts a new session after a pause", async (t) => {
  const ws = await fixture(t),
    { project } = await ws.read();
  const scenario = JSON.parse(project.files["scenario.json"]);
  scenario.actions = [
    { time: 3000, type: "command", name: "start" },
    { time: 4500, type: "input", device: 1, name: "discover" },
    { time: 6000, type: "command", name: "pause" },
    { time: 7000, type: "input", device: 1, name: "discover" },
    { time: 8000, type: "command", name: "create" },
    { time: 11000, type: "command", name: "start" },
    { time: 14000, type: "input", device: 1, name: "discover" },
  ];
  project.files["scenario.json"] = JSON.stringify(scenario);
  project.files["expectations.json"] = "[]";
  const run = await runProject(project, { simulate: true });
  assert.equal(run.ok, true, JSON.stringify(run.failures));
  assert.deepEqual(
    run.actions.filter((a) => a.type === "input").map((a) => a.accepted),
    [true, false, true],
  );
  assert.equal(run.frame.devices[1].shown, "Playing · Discoveries: 1");
});
test("tet test switches a device on at its joinsAt and off at its leavesAt, counted from the start", async (t) => {
  const ws = await fixture(t),
    { project } = await ws.read();
  const scenario = JSON.parse(project.files["scenario.json"]);
  scenario.devices[1].leavesAt = 6;
  scenario.devices[2].joinsAt = 4;
  scenario.actions = [
    { time: 3000, type: "command", name: "start" },
    { time: 4000, type: "input", device: 1, name: "discover" },
    { time: 8000, type: "input", device: 2, name: "discover" },
  ];
  project.files["scenario.json"] = JSON.stringify(scenario);
  project.files["expectations.json"] = "[]";
  const run = await runProject(project, { simulate: true });
  assert.equal(run.ok, true, JSON.stringify(run.failures ?? run.error));
  assert.deepEqual(
    run.changes.filter((c) => c.on !== undefined),
    [
      { time: 7000, device: "Blue player", on: true },
      { time: 9000, device: "Red player", on: false },
    ],
  );
  assert.deepEqual(run.actions.map((a) => a.accepted), [undefined, true, true]);
  assert.equal(run.frame.devices[1].on, false);
  assert.equal(run.frame.devices[2].on, true);
  assert.equal(run.frame.devices[2].shown, "Playing · Discoveries: 1");
  // An input to a device before it joins is a mistake of the scenario, said in the result.
  scenario.actions[2].time = 5000;
  project.files["scenario.json"] = JSON.stringify(scenario);
  const early = await runProject(project, { simulate: true });
  assert.equal(early.ok, false);
  assert.match(early.error, /^Action 2 \(input at 5000 ms\): Blue player is switched off$/);
  assert.ok(early.trace);
  // `on` is the engine's own: a scenario says joinsAt.
  scenario.devices[2].on = false;
  project.files["scenario.json"] = JSON.stringify(scenario);
  const own = await runProject(project, { simulate: true });
  assert.match(own.error, /^scenario.json: on is not a scenario field/);
});
test("an error or a problem that expectations.json is about passes; one it is not about fails", async (t) => {
  const ws = await fixture(t),
    { project } = await ws.read();
  // Each player's screen fails once the game has run: each is a device with an error, and a problem that says what failed.
  // At its start, where the build renders it once (docs/errors.md#limits), it does not.
  project.files["player-generic.ts"] = project.files["player-generic.ts"].replace(
    "render(_event, api) {",
    "render(_event, api) {\n    if (game.time.get() > 0) throw new Error(\"Deliberate render failure\");",
  );
  project.files["expectations.json"] = "[]";
  const unexpected = await runProject(project, { simulate: true });
  assert.equal(unexpected.ok, false);
  assert.deepEqual(unexpected.failures, [1, 2].map((device) => ({
    device, error: "Internal", problem: "Error: Deliberate render failure",
  })));
  const about = (device, field) => ({ device, field, equals: unexpected.frame.devices[device][field] });
  const expect = (assertions) => {
    project.files["expectations.json"] = JSON.stringify(assertions);
    return runProject(project, { simulate: true });
  };
  // Each is expected on its own: device 1's problem, but not its error.
  const one = await expect([about(1, "problem")]);
  assert.equal(one.ok, false);
  assert.deepEqual(one.failures, [
    { device: 1, error: "Internal", problem: "" },
    { device: 2, error: "Internal", problem: "Error: Deliberate render failure" },
  ]);
  const all = [1, 2].flatMap((device) => [about(device, "error"), about(device, "problem")]);
  const both = await expect(all);
  assert.equal(both.ok, true, JSON.stringify(both.failures));
  // Expected, but not as it is: the assertion fails.
  const other = await expect([...all.slice(0, 3), { device: 2, field: "problem", equals: "" }]);
  assert.equal(other.ok, false);
  assert.deepEqual(other.failures.map((f) => f.assertion), [3]);
});
test("a game of the root alone ticks and shows its screen on the root", async (t) => {
  const ws = await fixture(t),
    { project } = await ws.read();
  for (const name of ["player-generic.ts", "players.ts"]) delete project.files[name];
  project.files["game.ts"] = `import { defineGame, definePackage, number, seconds } from "./authoring.js";

export const game = defineGame({ state: { local: { ticks: number({ min: 0, max: 100000 }, 0) } } });
game.every(seconds(1), game.state.local.ticks.add(1));

export default definePackage({ classes: [], adapters: { game: { generic: "./game-generic.ts" } } });
`;
  project.files["game-generic.ts"] = `import { defineAdapter } from "./authoring.js";
import type { game } from "./game.js";

defineAdapter<typeof game>(game => ({ on: {}, render: (_event, api) => api.text(game.paused.get() ? "Paused" : "Ticks: " + game.state.local.ticks.get()) }));
`;
  project.files["setup.ts"] = `import { createSetup } from "./authoring.js";
import * as rules from "./game.js";

export default createSetup(rules, { number: 1, name: "Alone" });
`;
  const scenario = JSON.parse(project.files["scenario.json"]);
  scenario.duration = 10000;
  scenario.devices = scenario.devices.filter((device) => device.className === "game");
  scenario.actions = [{ time: 3000, type: "command", name: "start" }];
  project.files["scenario.json"] = JSON.stringify(scenario);
  project.files["expectations.json"] = "[]";
  const run = await runProject(project, { simulate: true });
  assert.equal(run.ok, true, JSON.stringify(run.failures ?? run.diagnostics));
  // Seven seconds of game time: a firing at each whole second, from the first after the start.
  assert.equal(run.frame.devices[0].shown, "Ticks: 7");
});
test("tet test --explore finds a broken invariant, and its seed plays it again", async (t) => {
  const ws = await fixture(t),
    { project } = await ws.read();
  for (const name of ["players.ts", "expectations.json"]) delete project.files[name];
  // A player banks up to three points, so two bank six together: the invariant's five is a mistake, which random play finds.
  project.files["game.ts"] = `import { defineGame, definePackage, deviceClass, invariant, number, total } from "./authoring.js";

export const game = defineGame({});
export const player = deviceClass({ name: "player", state: { global: { banked: number({ min: 0, max: 10 }, 0) } } });
player.on("bank", player.state.global.banked.add(1)).precondition(player.state.global.banked.atMost(2));
player.on("jackpot", player.state.global.banked.set(0)).precondition(player.state.global.banked.atLeast(4));

export default definePackage({
  root: "full",
  classes: [player],
  adapters: { game: { generic: "./game-generic.ts" }, player: { generic: "./player-generic.ts" } },
  invariants: [invariant("at most five banked", total(player.state.global.banked).atMost(5))],
});
`;
  project.files["player-generic.ts"] = `import { defineAdapter } from "./authoring.js";
import type { player } from "./game.js";

defineAdapter<typeof player>(game => ({
  on: { bank: () => game.events.bank(), jackpot: () => game.events.jackpot() },
  render: (_event, api) => api.text("Banked: " + game.state.global.banked.get()),
}));
`;
  const scenario = JSON.parse(project.files["scenario.json"]);
  scenario.devices = scenario.devices.map(({ player, ...device }) => device);
  project.files["scenario.json"] = JSON.stringify(scenario);
  const run = await runProject(project, { explore: { seeds: [1, 2, 3], minutes: 2 } });
  assert.equal(run.ok, false, JSON.stringify(run));
  const broken = run.findings.filter((f) => f.kind === "invariant");
  assert.ok(broken.length, JSON.stringify(run.findings));
  assert.ok(broken.every((f) => f.invariant === "at most five banked"));
  assert.deepEqual(run.findings.filter((f) => f.kind !== "invariant"), []);
  // Nothing banks four, so the jackpot never pays; the button that banks does.
  assert.deepEqual(run.neverAccepted, [{ class: "player", rule: "jackpot" }]);
  assert.ok(run.journal.bytesPerHour > 0 && run.journal.hours > run.journal.expectedHours);
  assert.equal(run.timeline.capacity, 1397);
  assert.deepEqual(run.inDoubt, { assumeFailed: 0, assumeSucceeded: 0, seeds: [] });
  // The seed alone finds it again, at the same time.
  const again = await runProject(project, { explore: { seeds: [broken[0].seed], minutes: 2 } });
  assert.deepEqual(again.findings, [broken[0]]);
});
test("tet test takes --seeds, --seed and --minutes with --explore only, as whole numbers", async (t) => {
  const ws = await fixture(t);
  const cli = resolve("src/cli.mjs");
  for (const [args, said] of [
    [["--seeds", "3"], /for --explore/],
    [["--explore", "--seeds", "0"], /--seeds takes a whole number/],
    [["--explore", "--minutes", "1.5"], /--minutes takes a whole number/],
    [["--explore", "--seed", "2", "--seeds", "3"], /not both/],
    [["--explore", "--trace"], /no trace/],
  ])
    await assert.rejects(exec(process.execPath, [cli, "test", ws.root, ...args]), (e) => e.code === 1 && said.test(e.stderr));
  await assert.rejects(exec(process.execPath, [cli, "build", ws.root, "--explore"]), (e) => /for tet test/.test(e.stderr));
});
test("a long tet test keeps no trace unless asked, and stays small without it", async (t) => {
  const ws = await fixture(t),
    { project } = await ws.read();
  const scenario = JSON.parse(project.files["scenario.json"]);
  scenario.duration = 10 * 60 * 1000;
  project.files["scenario.json"] = JSON.stringify(scenario);
  const long = await runProject(project, { simulate: true });
  assert.equal(long.ok, true, JSON.stringify(long.failures ?? long.error));
  assert.equal(long.traced, false);
  assert.equal(long.trace, undefined);
  // Screens are read at most a thousand times, so what is kept of them does not grow with the duration.
  assert.ok(JSON.stringify(long).length < 1_000_000);
  scenario.duration = 10000;
  project.files["scenario.json"] = JSON.stringify(scenario);
  assert.equal(typeof (await runProject(project, { simulate: true })).trace, "string");
  assert.equal((await runProject(project, { simulate: true, trace: false })).trace, undefined);
  // The CLI writes what it kept, a trace or not, as one JSON file.
  await writeFile(join(ws.root, "scenario.json"), JSON.stringify(scenario));
  const cli = resolve("src/cli.mjs");
  for (const [flag, kept] of [["--trace", true], ["--no-trace", false]]) {
    const { stdout } = await exec(process.execPath, [cli, "test", ws.root, "--json", flag]);
    assert.equal(JSON.parse(stdout).traced, kept ? undefined : false);
    const written = JSON.parse(await readFile(join(ws.root, ".tet/trace.json"), "utf8"));
    assert.equal(typeof written.trace, kept ? "object" : "undefined");
  }
});
test("verified build, deterministic real runtime, invalid source and deadline", async (t) => {
  const ws = await fixture(t),
    { project } = await ws.read();
  const first = await runProject(project, { simulate: true });
  assert.equal(first.ok, true);
  assert.ok(first.packageBytes.length > 0);
  assert.equal(first.frame.devices[1].shown, "Playing · Discoveries: 1");
  assert.equal(first.frame.devices[2].shown, "Playing · Discoveries: 1");
  assert.equal(first.actions[1].accepted, true);
  const second = await runProject(project, { simulate: true });
  assert.deepEqual(second.trace, first.trace);
  assert.deepEqual(second.packageBytes, first.packageBytes);
  const wrong = structuredClone(project);
  wrong.files["expectations.json"] =
    '[{"device":1,"field":"shown","equals":"wrong"}]';
  const mismatch = await runProject(wrong, { simulate: true });
  assert.equal(mismatch.ok, false);
  assert.equal(mismatch.failures[0].expected, "wrong");
  const broken = structuredClone(project);
  broken.files["game.ts"] = "invalid typescript !";
  const failed = await runProject(broken);
  assert.equal(failed.ok, false);
  assert.ok(failed.diagnostics.some((d) => d.category === "error"));
  await assert.rejects(runProject(project, { timeout: 1 }), /deadline/);
});
test("a game's code reaches nothing but the build", async (t) => {
  const ws = await fixture(t),
    { project } = await ws.read();
  const connections = [];
  const server = createServer((socket) => connections.push(socket.destroy()));
  await new Promise((resolve) => server.listen(0, "127.0.0.1", resolve));
  t.after(() => server.close());
  const { port } = server.address(),
    outside = join(ws.root, "..", "escaped");
  process.env.TET_TEST_SECRET = "secret";
  t.after(() => delete process.env.TET_TEST_SECRET);
  // Each attempt says what came of it; a thread that got away would leave its file.
  const write = `const fs = process.getBuiltinModule("node:fs"); fs.writeFileSync(${JSON.stringify(outside)}, "x");`;
  const nested = `const w = process.getBuiltinModule("node:worker_threads"); new w.Worker(new URL("data:text/javascript," + encodeURIComponent(${JSON.stringify(write)})), { execArgv: [] });`;
  // No game here, so no setup of one either.
  delete project.files["setup.ts"];
  // The definition's own globals shadow the host's (docs/compiler.md#running-the-definition); code made of a string reaches
  // the real ones, so what confines it is the build's process.
  project.files["game.ts"] = `
const { process, fetch, URL } = Function("return globalThis")() as any;
const module = (name: string) => process.getBuiltinModule("node:" + name);
const { Worker } = module("worker_threads");
const told: string[] = [];
const attempt = (name: string, act: () => unknown) => {
  try { told.push(name + "=" + (act() ?? "done")); } catch (e) { told.push(name + "=" + ((e as any).code ?? (e as any).message)); }
};
attempt("ssh", () => module("fs").readdirSync(${JSON.stringify(join(homedir(), ".ssh"))}));
attempt("passwd", () => module("fs").readFileSync("/etc/passwd", "utf8"));
attempt("project", () => module("fs").readdirSync(${JSON.stringify(ws.root)}));
attempt("parent", () => module("fs").readFileSync("/proc/" + process.ppid + "/environ", "utf8"));
attempt("write", () => module("fs").writeFileSync(${JSON.stringify(outside)}, "x"));
attempt("writeHere", () => module("fs").writeFileSync("here", "x"));
attempt("sqlite", () => new (module("sqlite").DatabaseSync)(${JSON.stringify(outside)}));
attempt("spawn", () => module("child_process").spawnSync("id").error);
attempt("binding", () => process.binding("fs"));
attempt("net", () => module("net").connect(${port}, "127.0.0.1"));
attempt("http", () => module("http").get("http://127.0.0.1:${port}"));
const raw = (handle: any, act: string, ...args: unknown[]) => {
  const own = new handle.constructor(0);
  return own[act](...args);
};
const tls = (pipe: boolean) => new (module("tls").TLSSocket)(undefined, { pipe })._handle._parent;
attempt("stdout", () => raw(process.stdout._handle, "connect", {}, "/nowhere.sock", () => {}));
attempt("stderr", () => raw(process.stderr._handle, "listen", 1));
attempt("pipe", () => raw(tls(true), "bind", "/nowhere.sock"));
attempt("tcp", () => raw(tls(false), "bind", "127.0.0.1", 0));
attempt("tcp6", () => raw(tls(false), "connect6", {}, "::1", 1));
attempt("descriptor", () => raw(tls(false), "open", 1));
attempt("listen", () => module("http").createServer().listen(0));
attempt("udp", () => module("dgram").createSocket("udp4"));
attempt("dns", () => module("dns").lookup("localhost", () => {}));
attempt("kill", () => process.kill(process.ppid, 0));
attempt("env", () => JSON.stringify(process.env.TET_TEST_SECRET ?? "none"));
fetch("http://127.0.0.1:${port}").catch(() => {});
for (const options of [{ eval: true, execArgv: [] }, { execArgv: [] }, { env: {} }])
  for (const code of ${JSON.stringify([write, nested])}) {
    const script = (code: string) => new URL("data:text/javascript," + encodeURIComponent(code));
    for (const Type of [Worker, Object.getPrototypeOf(new Worker(script(""))).constructor])
      try { new Type((options as any).eval ? code : script(code), options).on("error", () => {}); } catch {}
  }
throw new Error(told.join(" "));
`;
  const { ok, diagnostics } = await runProject(project);
  assert.equal(ok, false);
  const [said] = diagnostics.flatMap((d) =>
    /definition failed: (.*)/.exec(d.message)?.slice(1) ?? [],
  );
  assert.ok(said, JSON.stringify(diagnostics));
  assert.deepEqual(
    Object.fromEntries(said.split(" ").map((word) => word.split("="))),
    {
      ...Object.fromEntries(
        "ssh passwd project parent write writeHere sqlite spawn binding net http stdout stderr pipe tcp tcp6 descriptor listen udp dns kill"
          .split(" ")
          .map((name) => [name, "ERR_ACCESS_DENIED"]),
      ),
      env: '"none"',
    },
  );
  // Nor do its threads, which may still be starting when a build ends: here nothing ends it for a while.
  project.files["game.ts"] = project.files["game.ts"].replace(
    /throw new Error.*/,
    "Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, 3000);",
  );
  await runProject(project);
  await assert.rejects(readFile(outside), /ENOENT/);
  assert.equal(connections.length, 0);
});
test("a page that was open goes on after tet studio starts again: its token is kept, readable by its owner alone", async (t) => {
  const ws = await fixture(t);
  const first = await serve(ws);
  const token = first.token;
  await first.close();
  const file = join(ws.root, ".tet", "studio-token");
  if (process.platform !== "win32") assert.equal((await stat(file)).mode & 0o777, 0o600);
  assert.equal(await readFile(join(ws.root, ".tet", ".gitignore"), "utf8"), "*\n");
  const second = await serve(ws);
  const read = await fetch(second.origin + "/api/tet/project", { headers: { Authorization: "Bearer " + token } });
  await second.close();
  assert.equal(read.status, 200);
  // What is no token is not taken for one.
  await writeFile(file, "x\n");
  const third = await serve(ws);
  await third.close();
  assert.match(third.token, /^[0-9a-f]{48}$/);
  assert.notEqual(third.token, token);
});
test("a folder that is not there, one without a game, and a file are named as what they are", async (t) => {
  const dir = await mkdtemp(join(tmpdir(), "tet-none-"));
  t.after(() => rm(dir, { recursive: true, force: true }));
  await assert.rejects(new Workspace(join(dir, "gone")).read(), /There is no folder .*gone/);
  await assert.rejects(new Workspace(dir).read(), /There is no game in .*tet init/);
  await writeFile(join(dir, "file"), "");
  await assert.rejects(new Workspace(join(dir, "file")).read(), /is a file/);
});
test("tet test names the mistakes of scenario.json at their lines", async (t) => {
  const ws = await fixture(t);
  const { project } = await ws.read();
  const scenario = project.files["scenario.json"];
  project.files["scenario.json"] = scenario.replace('"className": "player"', '"className": "plyaer"');
  const wrong = await runProject(project, { simulate: true });
  assert.equal(wrong.ok, false);
  assert.match(wrong.error, /^scenario\.json:\d+:\d+: The game has no class "plyaer"; it has /);
  project.files["scenario.json"] = scenario.replace(",", "");
  assert.match((await runProject(project, { simulate: true })).error, /^scenario\.json:\d+:\d+: This is not JSON/);
});
test("local HTTP token, origin checks, disk persistence and isolation headers", async (t) => {
  const ws = await fixture(t);
  const host = await serve(ws);
  t.after(() => host.close());
  const headers = { Authorization: "Bearer " + host.token };
  const page = await fetch(host.origin);
  assert.equal(page.status, 200);
  assert.equal(
    page.headers.get("cross-origin-embedder-policy"),
    "require-corp",
  );
  assert.equal((await fetch(host.origin + "/api/tet/project")).status, 401);
  assert.equal(
    (
      await fetch(host.origin + "/api/tet/project", {
        headers: { ...headers, Origin: "https://evil.example" },
      })
    ).status,
    403,
  );
  const data = await (
    await fetch(host.origin + "/api/tet/project", { headers })
  ).json();
  data.project.files["notes.ts"] = "export const ok=true;";
  const save = () =>
    fetch(host.origin + "/api/tet/project", {
      method: "POST",
      headers: { ...headers, "Content-Type": "application/json" },
      body: JSON.stringify(data),
    });
  assert.equal((await save()).status, 200);
  assert.equal((await save()).status, 409);
  assert.equal(
    await readFile(join(ws.root, "notes.ts"), "utf8"),
    "export const ok=true;",
  );
  assert.equal(
    (await fetch(host.origin + "/%2e%2e%2fpackage.json")).status,
    403,
  );
});
test("bound to every address, tet root answers at this computer's addresses and names, and to its own pages alone", async (t) => {
  const { request } = await import("node:http");
  const { hostname, networkInterfaces } = await import("node:os");
  // `Host` and `Origin` as a browser sends them, to `to`: the status.
  const ask = (to, port, host, origin) =>
    new Promise((done, fail) => {
      const asked = request({ host: to, port, path: "/admin/", headers: { Host: host, ...(origin && { Origin: origin }) } }, (reply) => {
        reply.resume();
        done(reply.statusCode);
      });
      asked.once("error", fail);
      asked.end();
    });
  const ws = await fixture(t);
  const host = await serve(ws, { studio: false, address: "0.0.0.0", serial: { SerialPort: class {}, list: async () => [] } });
  t.after(() => host.close());
  const port = Number(new URL(host.origin).port);
  // It says its address on this computer, which works there.
  assert.equal(host.origin, `http://127.0.0.1:${port}`);
  for (const name of ["127.0.0.1", "localhost", hostname().toLowerCase(), hostname().toLowerCase() + ".local", "0.0.0.0"])
    assert.equal(await ask("127.0.0.1", port, `${name}:${port}`), 200, name);
  assert.equal(await ask("127.0.0.1", port, `localhost:${port}`, `http://localhost:${port}`), 200);
  // Another name, which a site of its own can make lead here, or another port; a page of another origin.
  assert.equal(await ask("127.0.0.1", port, `evil.example:${port}`), 403);
  assert.equal(await ask("127.0.0.1", port, `127.0.0.1:${port + 1}`), 403);
  assert.equal(await ask("127.0.0.1", port, `localhost:${port}`, "https://evil.example"), 403);
  assert.equal(await ask("127.0.0.1", port, `localhost:${port}`, `http://127.0.0.1:${port}`), 403);
  // At an address of this computer on a network, by that address.
  const lan = Object.values(networkInterfaces()).flat().find((one) => one.family === "IPv4" && !one.internal)?.address;
  if (lan) {
    assert.equal(await ask(lan, port, `${lan}:${port}`), 200);
    assert.equal(await ask(lan, port, `localhost:${port}`), 403);
  }
  await host.close();

  // Bound to the loopback address, `localhost` is it too, as in the admin service.
  const loopback = await serve(ws, { studio: false, serial: { SerialPort: class {}, list: async () => [] } });
  t.after(() => loopback.close());
  const at = Number(new URL(loopback.origin).port);
  assert.equal(await ask("127.0.0.1", at, `localhost:${at}`), 200);
  assert.equal(await ask("127.0.0.1", at, `evil.example:${at}`), 403);
});
test("tet studio keeps the project's port from one run to the next", async (t) => {
  const ws = await fixture(t);
  // The port that tet studio prints, once it listens; then it stops.
  const studio = (...args) =>
    new Promise((done, fail) => {
      const child = spawn(process.execPath, [resolve("src/cli.mjs"), "studio", ws.root, "--no-open", ...args], { stdio: ["ignore", "pipe", "pipe"] });
      let out = "", err = "";
      child.stdout.on("data", (data) => {
        out += data;
        const url = /^(http:\S+)$/m.exec(out)?.[1];
        if (url) {
          child.once("exit", () => done(Number(new URL(url).port)));
          child.kill("SIGINT");
        }
      });
      child.stderr.on("data", (data) => (err += data));
      child.once("exit", (code) => code && fail(Error(err)));
    });
  const first = await studio();
  assert.ok(first >= 20000 && first < 30100, String(first));
  assert.equal(await studio(), first);
  // Taken by another program: the next free one, kept from then on.
  const other = createServer();
  await new Promise((done) => other.listen(first, "127.0.0.1", done));
  const next = await studio();
  assert.ok(next > first && next <= first + 100, String(next));
  await new Promise((done) => other.close(done));
  assert.equal(await studio(), next);
  assert.equal((await readFile(join(ws.root, ".tet/studio-port"), "utf8")).trim(), String(next));
  // --listen is that port alone, and changes what is kept by nothing.
  const free = await new Promise((done) => {
    const probe = createServer().listen(0, "127.0.0.1", () => {
      const { port } = probe.address();
      probe.close(() => done(port));
    });
  });
  assert.equal(await studio("--listen", String(free)), free);
  assert.equal(await studio(), next);
});
test("MCP SDK client can initialize, edit and test a bound project", async (t) => {
  const ws = await fixture(t);
  const transport = new StdioClientTransport({
    command: process.execPath,
    args: [resolve("src/cli.mjs"), "mcp", ws.root],
    stderr: "pipe",
  });
  const client = new Client({ name: "tet-test", version: "1" });
  await client.connect(transport);
  t.after(() => client.close());
  const tools = await client.listTools();
  assert.deepEqual(tools.tools.map((t) => t.name).sort(), [
    "build",
    "docs",
    "read_project",
    "real_correct",
    "real_state",
    "run_scenario",
    "simulator_add_device",
    "simulator_build",
    "simulator_hold",
    "simulator_log",
    "simulator_move",
    "simulator_pause",
    "simulator_present_card",
    "simulator_press",
    "simulator_release",
    "simulator_remove_device",
    "simulator_resume",
    "simulator_run",
    "simulator_speed",
    "simulator_state",
    "simulator_step",
    "simulator_take_over",
    "simulator_withdraw_card",
    "write_project",
  ]);
  const read = await client.callTool({ name: "read_project", arguments: {} });
  const data = JSON.parse(read.content[0].text);
  data.project.files["notes.ts"] = "export const fromAgent=true;";
  const saved = await client.callTool({
    name: "write_project",
    arguments: data,
  });
  assert.equal(saved.isError, false);
  const conflict = await client.callTool({
    name: "write_project",
    arguments: data,
  });
  assert.equal(conflict.isError, true);
  const run = await client.callTool({ name: "run_scenario", arguments: {} });
  assert.equal(run.isError, false);
  assert.equal(
    JSON.parse(run.content[0].text).devices[1].shown,
    "Playing · Discoveries: 1",
  );
  const page = await client.callTool({
    name: "docs",
    arguments: { page: "rules" },
  });
  assert.match(page.content[0].text, /^# Rules/);
});
test("a new game is named after its folder, and tells an agent how to work", async (t) => {
  const ws = await fixture(t);
  const base = join(ws.root, "..", "Kouzelný les");
  await mkdir(join(base, ".git"), { recursive: true });
  await initProject(base);
  const read = (name) => readFile(join(base, name), "utf8");
  assert.equal(JSON.parse(await read("game.build.json")).name, "Kouzelny-les");
  assert.match(await read("AGENTS.md"), /^# Kouzelný les\n/);
  assert.equal(await read("CLAUDE.md"), "@AGENTS.md\n");
  assert.ok(JSON.parse(await read(".mcp.json")).mcpServers.tet);
  assert.equal(
    (await runProject((await new Workspace(base).read()).project)).ok,
    true,
  );
  // Nothing is written into a folder that holds something.
  const taken = join(ws.root, "..", "taken");
  await mkdir(taken);
  await writeFile(join(taken, "thesis.txt"), "");
  await assert.rejects(initProject(taken), /EEXIST/);
  assert.deepEqual(await readdir(taken), ["thesis.txt"]);
});
test("CLI prints the manual, also to one who stops reading", async () => {
  const cli = resolve("src/cli.mjs");
  const { stdout } = await exec(process.execPath, [cli, "docs"]);
  for (const [, page] of stdout.matchAll(/\]\((\w[\w-]*)\.md\)/g))
    assert.match(
      (await exec(process.execPath, [cli, "docs", page])).stdout,
      /^# /,
    );
  await assert.rejects(exec(process.execPath, [cli, "docs", "nothing"]), (e) =>
    /no page "nothing"/.test(e.stderr),
  );
  const reader = spawn(process.execPath, [cli, "docs", "console"], {
    stdio: ["ignore", "pipe", "pipe"],
  });
  reader.stdout.destroy();
  let errors = "";
  reader.stderr.on("data", (text) => (errors += text));
  await new Promise((done) => reader.on("close", done));
  assert.equal(errors, "");
});
test("CLI returns failing exit status and writes successful artifacts", async (t) => {
  const ws = await fixture(t);
  const cli = resolve("src/cli.mjs");
  await exec(process.execPath, [
    resolve("node_modules/typescript/bin/tsc"),
    "--project",
    join(ws.root, "tsconfig.json"),
  ]);
  const built = JSON.parse((await exec(process.execPath, [cli, "build", ws.root, "--json"])).stdout);
  const bytes = (await readFile(join(ws.root, ".tet/game.tet"))).length;
  assert.ok(bytes > 0);
  // The engine tried the game on a device: nothing says it was not checked; and what takes the package's bytes.
  assert.ok(!built.diagnostics.some((d) => /^Not checked/.test(d.message)), JSON.stringify(built.diagnostics));
  assert.equal(built.sizes.total, bytes);
  assert.equal(built.sizes.limit, 65536);
  assert.ok(built.sizes.classes.length > 0 && built.sizes.classes.every((c) => c.logic > 0));
  // The setup file, as the admin page loads it.
  assert.deepEqual(
    JSON.parse(await readFile(join(ws.root, ".tet/setups/1.json"), "utf8")),
    {
      number: 1,
      name: "Discovery trail",
      game: "game",
      values: "",
      devices: "name=A player\nname=B player\nmanual player",
      cards: "",
    },
  );
  const setup = await readFile(join(ws.root, "setup.ts"), "utf8");
  await writeFile(
    join(ws.root, "setup.ts"),
    // A value the game does not have: the types are got around, and the build names it.
    setup.replace(/(const setup = createSetup\(.*\n)/, "$1setup.setParams({ rounds: 3 } as never);\n"),
  );
  await assert.rejects(
    exec(process.execPath, [cli, "build", ws.root, "--json"]),
    (e) =>
      e.code === 1 &&
      JSON.parse(e.stdout).diagnostics.some(
        (d) => d.code === "GAME1024" && d.file === "/setup.ts" && /rounds/.test(d.message),
      ),
  );
  await writeFile(join(ws.root, "game.ts"), "broken !");
  await assert.rejects(
    exec(process.execPath, [cli, "build", ws.root, "--json"]),
    (e) => e.code === 1 && JSON.parse(e.stdout).ok === false,
  );
});

test("tet test says in JSON what is wrong with the scenario or the expectations", async (t) => {
  const ws = await fixture(t);
  const cli = resolve("src/cli.mjs");
  const scenario = JSON.parse(await readFile(join(ws.root, "scenario.json"), "utf8"));
  const wrong = async (files) => {
    for (const [name, value] of Object.entries(files))
      await writeFile(join(ws.root, name), typeof value === "string" ? value : JSON.stringify(value));
    await rm(join(ws.root, ".tet/trace.json"), { force: true });
    const failed = await exec(process.execPath, [cli, "test", ws.root, "--json"]).then(
      () => assert.fail("tet test passed"),
      (e) => e,
    );
    assert.equal(failed.code, 1);
    const result = JSON.parse(failed.stdout);
    assert.equal(result.ok, false);
    // What was played before is in the trace.
    assert.equal(JSON.parse(await readFile(join(ws.root, ".tet/trace.json"), "utf8")).error, result.error);
    return result.error;
  };
  assert.match(await wrong({ "expectations.json": [{ device: 9, field: "shown", equals: "" }] }),
    /^expectations.json: Invalid device assertion 0$/);
  assert.match(await wrong({ "expectations.json": "[" }), /^expectations.json: /);
  await writeFile(join(ws.root, "expectations.json"), "[]");
  assert.match(await wrong({ "scenario.json": { ...scenario, duration: 0 } }), /^scenario.json: Duration must be/);
  // A player who carries no device has nothing to press.
  const carrier = structuredClone(scenario);
  carrier.devices[2] = { name: "Walker", device: false, x: 1, y: 1 };
  assert.match(await wrong({ "scenario.json": carrier }),
    /^Action 2 \(input at 5500 ms\): Walker carries no device$/);
});
test("tet bundle writes the game with its setups, or alone", async (t) => {
  const ws = await fixture(t);
  const cli = resolve("src/cli.mjs");
  const { readBundle } = await import("../../admin/web/setups.js");
  await exec(process.execPath, [cli, "bundle", ws.root, "--json"]);
  const bundle = readBundle(await readFile(join(ws.root, ".tet/game.tet-bundle"), "utf8"));
  // The same game as the package beside it, and the setup as `tet build` writes it, made ready where it opens, as the first.
  assert.deepEqual(Buffer.from(bundle.game), await readFile(join(ws.root, ".tet/game.tet")));
  assert.deepEqual(bundle.setups, [
    { ...JSON.parse(await readFile(join(ws.root, ".tet/setups/1.json"), "utf8")), ready: true },
  ]);
  // And the names of its values, of this very game, as the file beside it.
  assert.equal(bundle.names, await readFile(join(ws.root, ".tet/names.txt"), "utf8"));
  assert.equal(bundle.names.split("\n")[0], "TETNAMES1 " + createHash("sha256").update(bundle.game).digest("hex"));
  assert.match(bundle.names, /^value \d+ \d+ \w+$/m);
  await exec(process.execPath, [cli, "bundle", ws.root, "--json", "--game-only"]);
  assert.deepEqual(
    readBundle(await readFile(join(ws.root, ".tet/game.tet-bundle"), "utf8")).setups,
    [],
  );
});

test("a build the root would not play takes one revision above the newest there, and game.build.json says so", async () => {
  const { revisionFor, withRevision } = await import("../../admin/web/setups.js");
  const build = { id: "b", name: "trail", revision: 2 };
  const game = (id, revision, name = "trail") => ({ id, name, revision, selected: false });
  // Nothing of the game, an older revision, the same build, or another game: it plays as it is.
  assert.equal(revisionFor([], build), null);
  assert.equal(revisionFor([game("a", 1), game("b", 2), game("c", 7, "other")], build), null);
  // Another build of its revision, or a newer one.
  assert.equal(revisionFor([game("a", 2)], build), 3);
  assert.equal(revisionFor([game("a", 1), game("c", 5), game("b", 2)], build), 6);
  assert.equal(withRevision('{\n  "name": "trail",\n  "revision": 2\n}\n', 3), '{\n  "name": "trail",\n  "revision": 3\n}\n');
  assert.deepEqual(JSON.parse(withRevision('{"name":"trail"}', 4)), { name: "trail", revision: 4 });
});

/**
 * A root at a pseudo-terminal that takes a game's upload, and lists its games, as the firmware does: its path. Opened once at a time, as
 * the port locks it. It holds the packages `games` already, and with `running`, a game runs there.
 */
async function ptyRoot(t, { games = [], running = false } = {}) {
  const { createInterface } = await import("node:readline");
  const python = spawn(
    "python3",
    ["-u", "-c", `
import os, pty, hashlib, sys
def stored_id(data): return int.from_bytes(hashlib.sha256(data).digest()[:8], 'big')
objects = {stored_id(data): data for data in (bytes.fromhex(each) for each in sys.argv[1].split(',') if each)}
running = sys.argv[2]
version = 1
master, slave = pty.openpty()
print(os.ttyname(slave), flush=True)
pending = b''
data = b''
while True:
    pending += os.read(master, 8192)
    while b'\\n' in pending:
        command, pending = pending.split(b'\\n', 1)
        command = command.decode().strip()
        if command == 'status':
            reply = 'ordinary ESP log\\nTET STATUS root=1 format=${format} mac=aabbccddeeff session=0 setup=0 game=0 seq=0 running=' + running + ' started=0 error=none'
        elif command.startswith('data '):
            data += bytes.fromhex(command[5:])
            reply = 'TET OK data ' + format(len(data),'x')
        elif command == 'put':
            objects[stored_id(data)] = data
            version += 1
            reply = 'TET OK put ' + hashlib.sha256(data).hexdigest()[:16]
            data = b''
        elif command.startswith('has '): reply = 'TET OK has 1'
        elif command.startswith('games '):
            index = int(command.split()[1], 16)
            listed = list(objects.items())
            key, item = listed[index] if index < len(listed) else (0, b'')
            reply = f'TET OK games {version:x} {key:x} {len(item):x}'
        elif command.startswith('read '):
            _, key, offset, count = command.split()
            item = objects[int(key, 16)]
            chunk = item[int(offset, 16):int(offset, 16) + int(count, 16)]
            reply = f'TET OK read {len(item):x} {chunk.hex() or "-"}'
        else: reply = 'TET ERROR ' + command.split()[0] + ': unknown command'
        os.write(master, (reply+'\\r\\n').encode())
`, games.map((bytes) => Buffer.from(bytes).toString("hex")).join(","), running ? "1" : "0"],
    { stdio: ["ignore", "pipe", "inherit"] },
  );
  t.after(() => python.kill());
  const lines = createInterface({ input: python.stdout });
  const path = await new Promise((resolve, reject) => {
    lines.once("line", resolve);
    python.once("error", reject);
    python.once("exit", () => reject(Error("PTY helper exited")));
  });
  t.after(() => lines.close());
  return path;
}

test(
  "Node serial adapter installs through real RootProxy over a simulated PTY",
  { skip: process.platform !== "linux" },
  async (t) => {
    const { openDevice } = await import("../src/devices.mjs");
    const path = await ptyRoot(t);
    const ws = await fixture(t);
    const built = await runProject((await ws.read()).project);
    const logs = [];
    const controller = await openDevice(path, (line) => logs.push(line));
    try {
      // Inspected, the package says what it is, as `tet deploy` asks before it installs.
      const inspected = await controller.inspect(built.packageBytes);
      assert.match(inspected.id, /^[0-9a-f]{16}$/);
      assert.deepEqual([inspected.name, inspected.revision], ["game", 1]);
      await controller.request("status");
      const reply = await controller.request(
        "install-package",
        built.packageBytes,
      );
      assert.equal(reply.acknowledged, true);
      assert.match(reply.object, /^[0-9a-f]{16}$/);
      assert.ok(logs.includes("ordinary ESP log"));
    } finally {
      await controller.close();
    }
  },
);

test(
  "tet deploy installs a bundle's game through RootProxy",
  { skip: process.platform !== "linux" },
  async (t) => {
    const path = await ptyRoot(t);
    const ws = await fixture(t);
    const built = await runProject((await ws.read()).project);
    // A bundle in place of a folder: its game is installed as it is (docs/tet.md).
    const { readyFirst, writeBundle } = await import("../../admin/web/setups.js");
    const bundle = join(ws.root, "game.tet-bundle");
    await writeFile(bundle, writeBundle({ game: built.packageBytes, setups: readyFirst(built.setups.map(({ file, ...setup }) => setup)) }));
    const { stdout } = await exec(process.execPath, [resolve("src/cli.mjs"), "deploy", bundle, "--port", path, "--json"]);
    const { ok, deployment } = JSON.parse(stdout);
    assert.equal(ok, true);
    assert.equal(deployment.acknowledged, true);
    assert.match(deployment.object, /^[0-9a-f]{16}$/);
  },
);

/** The package of the project at `ws` as it builds with `change` made to its game.ts: another build of the same game. */
async function otherBuild(ws, revision = null) {
  const { project } = await ws.read();
  const files = { ...project.files, "game.ts": project.files["game.ts"].replace("atMost(99999)", "atMost(99998)") };
  if (revision !== null) files["game.build.json"] = JSON.stringify({ ...JSON.parse(files["game.build.json"] ?? '{"name":"tet-game"}'), revision });
  const built = await runProject({ ...project, files });
  assert.ok(built.ok, JSON.stringify(built.diagnostics));
  return built.packageBytes;
}

test(
  "tet deploy raises the revision of a project without game.build.json, and writes it once the root took the game",
  { skip: process.platform !== "linux" },
  async (t) => {
    const ws = await fixture(t);
    await rm(join(ws.root, "game.build.json"));
    // The root holds another build of the game, of its revision.
    const path = await ptyRoot(t, { games: [await otherBuild(ws)] });
    const { stdout } = await exec(process.execPath, [resolve("src/cli.mjs"), "deploy", ws.root, "--port", path, "--json"]);
    const result = JSON.parse(stdout);
    assert.equal(result.ok, true, stdout);
    assert.equal(result.raised, 2);
    assert.equal(result.deployment.acknowledged, true);
    assert.deepEqual(JSON.parse(await readFile(join(ws.root, "game.build.json"), "utf8")), { name: "tet-game", revision: 2 });
  },
);

test(
  "a deploy that the root refuses leaves game.build.json as it was",
  { skip: process.platform !== "linux" },
  async (t) => {
    const ws = await fixture(t);
    const before = await readFile(join(ws.root, "game.build.json"), "utf8");
    // A game runs there: it takes no other.
    const path = await ptyRoot(t, { games: [await otherBuild(ws)], running: true });
    const refused = await exec(process.execPath, [resolve("src/cli.mjs"), "deploy", ws.root, "--port", path, "--json"]).catch((e) => e);
    assert.equal(refused.code, 1);
    const result = JSON.parse(refused.stdout);
    assert.equal(result.ok, false);
    assert.equal(result.raised, 2);
    assert.match(result.error, /Pause the current session/);
    assert.equal(await readFile(join(ws.root, "game.build.json"), "utf8"), before);
  },
);

test(
  "tet deploy of a bundle is refused when the root then plays another build of its game",
  { skip: process.platform !== "linux" },
  async (t) => {
    const ws = await fixture(t);
    const built = await runProject((await ws.read()).project);
    const { writeBundle } = await import("../../admin/web/setups.js");
    const bundle = join(ws.root, "game.tet-bundle");
    await writeFile(bundle, writeBundle({ game: built.packageBytes, setups: [] }));
    // The root has a newer revision of the game: the bundle's goes there, and is not the one played.
    const path = await ptyRoot(t, { games: [await otherBuild(ws, 5)] });
    const refused = await exec(process.execPath, [resolve("src/cli.mjs"), "deploy", bundle, "--port", path, "--json"]).catch((e) => e);
    assert.equal(refused.code, 1);
    const result = JSON.parse(refused.stdout);
    assert.equal(result.ok, false);
    assert.equal(result.error, "The root plays another build of game: revision 1 of the bundle is not the newest there.");
    assert.equal(result.deployment.acknowledged, true);
  },
);

test("the CLI refuses --session and --port where they do not belong", async (t) => {
  const ws = await fixture(t);
  const cli = (...args) => exec(process.execPath, [resolve("src/cli.mjs"), ...args]).then(() => assert.fail("accepted: " + args.join(" ")), (e) => e.stderr);
  assert.match(await cli("root", ws.root, "--session", "agent"), /^--session is for tet studio/);
  for (const name of ["Agent", "person", "24567", "a".repeat(33)])
    assert.match(await cli("studio", ws.root, "--no-open", "--session", name), /^A session is named with small letters, digits and -, up to 32 of them, not digits alone/);
  // No serial port is opened: the refusal comes first.
  assert.match(await cli("studio", ws.root, "--no-open", "--session", "agent", "--port", "/nonexistent/tty"), /^An agent session has no root: --port is for the person's tet studio/);
  await assert.rejects(readFile(join(ws.root, ".tet/sessions/agent/session.json")), { code: "ENOENT" });
});

test("each simulated journal has the size its board's partition table gives it", async () => {
  const { default: factory } = await import("../dist/web/wasm/tet_simulator.js");
  const engine = await factory({ print: () => {}, printErr: () => {} });
  const at = (type, root, full) => engine.journalBytes(type, root, full);
  for (const board of ["semaphore", "logic-v2.0", "logic-v2.1", "robodeck", "rg_box", "s3-root"]) {
    const folder = board.startsWith("logic") ? "logic" : board;
    const table = await readFile(new URL(`../../devices/${folder}/partitions.csv`, import.meta.url), "utf8");
    const size = (name) => Number(table.match(new RegExp(`^${name},[^,]*,[^,]*,[^,]*,(0x[0-9A-Fa-f]+)`, "m"))[1]);
    assert.equal(at(board, false, false), size("tet_journal"), board);
    assert.equal(at(board, false, true), size("tet_journal"), board);
    assert.equal(at(board, true, false), size("tet_root_journal"), board);
    // A full root runs alone only on an s3-root; on another board, on a computer.
    assert.equal(at(board, true, true), board === "s3-root" ? size("tet_root_journal") : 32 * 1024 * 1024, board);
  }
  // A device type that is no board has the smallest journal of those it could be.
  assert.equal(at("generic", false, true), 0x90000);
  assert.equal(at("generic", true, false), 0x90000);
  assert.equal(at("generic", true, true), 0x9e0000);
});
test("a simulated full root keeps more than 576 KB in its journal", async (t) => {
  const ws = await fixture(t),
    { project } = await ws.read();
  for (const name of ["player-generic.ts", "players.ts"]) delete project.files[name];
  // Six ticks of the root's own fields every 100 ms fill a 576 KB journal in under 20 minutes.
  const ticks = Array.from({ length: 6 }, (_, i) => `t${i}`);
  project.files["game.ts"] = `import { defineGame, definePackage, number } from "./authoring.js";

export const game = defineGame({ state: { local: { ${ticks.map((name) => `${name}: number({ min: 0, max: 100000 }, 0)`).join(", ")} } } });
${ticks.map((name) => `game.every(100, game.state.local.${name}.add(1));`).join("\n")}

export default definePackage({ root: "full", classes: [], adapters: { game: { generic: "./game-generic.ts" } } });
`;
  project.files["game-generic.ts"] = `import { defineAdapter } from "./authoring.js";
import type { game } from "./game.js";

defineAdapter<typeof game>(game => ({ on: {}, render: (_event, api) => api.text("Ticks: " + game.state.local.t0.get()) }));
`;
  project.files["setup.ts"] = `import { createSetup } from "./authoring.js";
import * as rules from "./game.js";

export default createSetup(rules, { number: 1, name: "Alone" });
`;
  const scenario = JSON.parse(project.files["scenario.json"]);
  scenario.duration = 30 * 60 * 1000;
  scenario.devices = scenario.devices.filter((device) => device.className === "game");
  scenario.actions = [{ time: 1000, type: "command", name: "start" }];
  project.files["scenario.json"] = JSON.stringify(scenario);
  project.files["expectations.json"] = "[]";
  const run = await runProject(project, { simulate: true });
  assert.equal(run.ok, true, JSON.stringify(run.failures ?? run.diagnostics));
  const root = run.frame.devices[0];
  // A generic full root has the smallest journal a full root has, an s3-root's.
  assert.equal(root.journalBytes, 0x9e0000);
  assert.ok(root.journalWritten > 576 * 1024, String(root.journalWritten));
  assert.equal(root.error, null);
  assert.equal(root.shown, "Ticks: " + (30 * 60 - 1) * 10);
});
