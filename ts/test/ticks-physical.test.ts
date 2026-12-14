import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { test } from "node:test";
import { runInNewContext } from "node:vm";
import { adapterGame } from "../analysis/adapter-core.js";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildGame, runGameDefinition } from "../analysis/game-build.js";
import { readDeviceClasses } from "../analysis/device-class.js";
import { partialGameSource } from "../analysis/runtime-game.js";
import { frameProblems } from "../analysis/partial-frames.js";
import { probeAdapter } from "../analysis/adapter-bundle.js";
import { pollIsolation } from "../analysis/adapter-core.js";
import type { GameModel } from "../analysis/game-model.js";
import { tickCostWarnings } from "../analysis/tick-cost.js";

// docs/rules.md: ticks, physical state and the poll function.

const here = dirname(fileURLToPath(import.meta.url));
const authoring = join(here, "../../games/authoring.d.ts");
const packs = join(here, "../../games/partial-packs");

/** A game of a charger and a pack with a trigger and a battery around `body`. */
function game(body: string, options = ""): string {
  return `import { definePackage, defineGame, deviceClass, physical, event, absent, all, sequence, seconds, Sum, number, runtime } from ${JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"))};
export const charger = deviceClass({ name: "charger", state: { neighborhood: {
  open: number({ min: 0, max: 1 }, 1),
} } });
export const pack = deviceClass({
  name: "pack",
  physical: { trigger: physical.Flag(), battery: physical.number({ min: 0, max: 100 }) },
  state: { local: { charge: number({ min: 0, max: 360 }, 60), cell: number({ min: 0, max: 100 }, 0) } },
});
${body}
export default definePackage({ classes: [charger, pack]${options} });
`;
}

/** The device classes of `source`, or the build's error messages (never the diagnostics themselves). */
async function read(source: string): Promise<{ games?: GameModel[]; errors: string[] }> {
  const dir = await mkdtemp(join(tmpdir(), "tet-ticks-"));
  try {
    const file = join(dir, "game.ts");
    await writeFile(file, source);
    const program = ts.createProgram([file], { strict: true, noEmit: true, target: ts.ScriptTarget.ES2022,
      module: ts.ModuleKind.NodeNext, skipLibCheck: true });
    const types = ts.getPreEmitDiagnostics(program).map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n"));
    if (types.length) return { errors: types };
    const diagnostics: ts.Diagnostic[] = [];
    try {
      const games = readDeviceClasses(await runGameDefinition(program, [authoring]), diagnostics);
      const errors = diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
        .map(item => `${item.code} ${ts.flattenDiagnosticMessageText(item.messageText, "\n")}`);
      return { games, errors };
    } catch (error) {
      return { errors: [(error as Error).message] };
    }
  } finally { await rm(dir, { recursive: true, force: true }); }
}

async function refused(body: string, options = ""): Promise<string> {
  const { errors } = await read(game(body, options));
  assert.ok(errors.length, "the build refuses it");
  return errors.join("\n");
}

const pack = (games: GameModel[]) => games.find(item => item.classInfo?.name === "pack")!;
const operation = (games: GameModel[], name: string) => pack(games).operations.find(item => (item.key ?? item.name) === name)!;
const reads = (games: GameModel[], name: string) => (operation(games, name).captures ?? [])
  .map(({ name, min, max, observe }) => ({ name, min, max, observe }));

test("a tick that only contributes still ticks", async () => {
  const { games, errors } = await read(game(`
export const game = defineGame({ state: { global: { shots: Sum() } } });
pack.every(seconds(1), game.state.global.shots.add(1));`));
  assert.deepEqual(errors, []);
  assert.deepEqual(pack(games!).operations.map(item => [item.tick?.period, !!item.contribution]), [[1000, false]]);
});

test("physical fields are recorded reads with their ranges, in name order", async () => {
  const { games, errors } = await read(game(`
pack.on("check", pack.state.local.cell.set(pack.physical.battery)).precondition(pack.state.local.cell.atMost(100));
pack.on("fire", pack.state.local.charge.subtractClamped(5))
  .precondition(all(pack.physical.trigger.atLeast(1), pack.physical.battery.atMost(90)));`));
  assert.deepEqual(errors, []);
  assert.deepEqual(pack(games!).physical, [
    { name: "battery", codecKind: "number", min: 0, max: 100 },
    { name: "trigger", codecKind: "flag", min: 0, max: 1 },
  ]);
  assert.deepEqual(reads(games!, "check"), [{ name: "physical.battery", min: 0, max: 100, observe: { kind: "physical", code: 0 } }]);
  assert.deepEqual(reads(games!, "fire").map(item => item.observe), [{ kind: "physical", code: 1 }, { kind: "physical", code: 0 }]);
  const source = partialGameSource(pack(games!), []);
  assert.match(source, /api\.physical\(0, 0, 100\);\n\s*api\.physical\(1, 0, 1\);/);
  assert.match(source, /api\.observe\(\d+, \d+, 0, 100, 7, 0, 0, 0\)/, "a physical read is observation kind 7");
  assert.match(source, /capture\(\d+, 0\) <= 90/, "atMost on a physical read");
});

test("a tick fires every period, binds the nearest neighbor at each firing, and records no device input", async () => {
  const { games, errors } = await read(game(`
pack.every(seconds(1), pack.state.local.charge.subtractClamped(1)).precondition(pack.state.local.charge.atLeast(1));
const dock = charger.near.where(charger.state.neighborhood.open.atLeast(1));
pack.every(seconds(2), pack.state.local.charge.add(10), { maxMerge: seconds(4) })
  .precondition(all(dock, pack.state.local.charge.atMost(350)));
pack.every(seconds(1), pack.state.local.charge.subtractClamped(5)).precondition(pack.physical.trigger.atLeast(1));`));
  assert.deepEqual(errors, []);
  assert.deepEqual(operation(games!, "every~001").tick, { period: 1000, maxMerge: 10_000 });
  assert.deepEqual(operation(games!, "every~002").tick, { period: 2000, maxMerge: 4000 });
  assert.deepEqual(reads(games!, "every~002").map(item => item.observe?.kind), ["neighbor"]);
  assert.deepEqual(reads(games!, "every~003").map(item => item.observe), [{ kind: "physical", code: 1 }]);
  const source = partialGameSource(pack(games!), []);
  assert.match(source, /api\.tick\(\d+, 1000, 10000\);[\s\S]*api\.tick\(\d+, 2000, 4000\);[\s\S]*api\.tick\(\d+, 1000, 10000\);/);
});

test("a tick's period is a number fixed in the game, at least 100 ms", async () => {
  const { games, errors } = await read(game(`pack.every(100, pack.state.local.charge.subtractClamped(1));`));
  assert.deepEqual(errors, []);
  assert.deepEqual(operation(games!, "every~001").tick, { period: 100, maxMerge: 10_000 });
  assert.match(await refused(`pack.every(99, pack.state.local.charge.subtractClamped(1));`), /A tick's period must be at least 100 ms/);
  const param = game(`pack.every(pack.params.rate as unknown as number, pack.state.local.charge.subtractClamped(1));`)
    .replace("deviceClass({\n  name: \"pack\",", `deviceClass({\n  name: "pack",\n  params: { rate: runtime.number({ min: 100, max: 20_000 }, 1000) },`);
  assert.match((await read(param)).errors.join("\n"), /A tick's period is a number fixed in the game, not a field or param/);
});

test("a tick under a second apart warns of its journal records, and of radio when others hear what it changes", async () => {
  const { games } = await read(game(`pack.every(250, pack.state.local.charge.subtractClamped(1));
pack.every(seconds(1), pack.state.neighborhood.cell.add(1));`).replace("cell: number", "beam: number({ min: 0, max: 1 }, 0) }, neighborhood: { cell: number"));
  const warnings = tickCostWarnings(games!, 8);
  assert.equal(warnings.length, 1);
  // A record of 9 bytes four times a second: 126.6 KB an hour, 4.55 h of 576 KB.
  assert.equal(warnings[0].message, "A tick every 250 ms writes up to one journal record of about 9 B a firing, 127 KB an hour: " +
    "a 576 KB journal holds about 4.6 h of them, under the session's expected 8 h.");
  const loud = await read(game(`export const game = defineGame({ state: { global: { shots: Sum() } } });
pack.every(100, game.state.global.shots.add(1));`));
  assert.match(tickCostWarnings(loud.games!, 1)[0].message, /about 1\.8 h of them\. Each firing also changes a value other devices hear/);
});

test("the build refuses what a tick or physical state cannot mean", async () => {
  assert.match(await refused(`pack.every(50, pack.state.local.charge.subtractClamped(1)).precondition(pack.state.local.charge.atLeast(1));`),
    /A tick's period must be at least 100 ms/);
  assert.match(await refused(`pack.every(seconds(1), pack.state.local.charge.subtractClamped(1), { maxMerge: seconds(20) })
    .precondition(pack.state.local.charge.atLeast(1));`), /maxMerge must be from its period \(1000 ms\) through 10000 ms/);
  assert.match(await refused(`const c = pack.input("c", { n: event.u32(0, 3) });
pack.on(c, pack.state.local.charge.add(c.n));
pack.every(seconds(1), pack.state.local.charge.add(c.n)).precondition(pack.state.local.charge.atLeast(1));`), /The operand must be a value of this event/);
  assert.match(await refused(`pack.every(seconds(1), pack.state.local.charge.subtractClamped(1)).precondition(pack.state.local.charge.atLeast(1), pack.state.local.charge.set(0));`),
    /A merge is not built for ticks/);
  assert.match(await refused(`charger.on("peek", charger.state.neighborhood.open.set(pack.physical.trigger)).precondition(charger.state.neighborhood.open.atLeast(1));`),
    /A class reads only its own physical state/);
  const guest = await read(game(`export const card = deviceClass({
  name: "card", guest: true,
  physical: { f: physical.Flag() }, state: { local: { n: number({ min: 0, max: 9 }, 0) } } });
card.onEnter(charger, () => []);`).replace("classes: [charger, pack]", "classes: [card, charger, pack]"));
  assert.match(guest.errors.join("\n"), /declares no physical state/);
  const root = await read(game(`export const game = defineGame({ state: { local: { n: number({ min: 0, max: 9 }, 0) } } });
export const ping = game.timelineEvent("ping", { n: event.u32(0, 1) });
game.every(seconds(1), game.state.local.n.add(1)).precondition(game.state.local.n.atMost(8));`)
    .replace("classes: [charger, pack]", "classes: [charger, pack], root: \"partial\""));
  // The game's ticks run on the root.
  assert.deepEqual(root.errors, []);
  assert.deepEqual(root.games!.find(item => item.classInfo?.root)!.operations.map(item => item.tick),
    [{ period: 1000, maxMerge: 10_000 }]);
});

test("a reaction records the physical values it reads after the timeline event's data", async () => {
  const { games, errors } = await read(game(`
export const game = defineGame({ state: { local: { n: number({ min: 0, max: 9 }, 0) } } });
export const storm = game.timelineEvent("storm", { level: event.u32(0, 10) });
export const warn = game.request("warn", { level: event.u32(0, 10) });
game.on(warn, sequence(game.state.local.n.add(1), storm.send({ level: warn.data.level })))
  .precondition(game.state.local.n.atMost(8));
pack.on(storm, pack.state.local.cell.set(pack.physical.battery)).precondition(pack.physical.battery.atLeast(20));`)
    .replace("classes: [charger, pack]", "classes: [charger, pack], root: \"partial\""));
  assert.deepEqual(errors, []);
  const reaction = pack(games!).reactions![0]!;
  assert.deepEqual(reaction.physical!.map(item => item.observe), [{ kind: "physical", code: 0 }]);
  assert.match(partialGameSource(pack(games!), []), /api\.on\(\d+, \d+\);[\s\S]*api\.observe\(\d+, \d+, 0, 100, 7, 0, 0, 0\)/);
  assert.deepEqual(frameProblems(games!, "partial"), []);
});

/** esbuild's bundle shape: the shim's `defineAdapter` and `definePoll` and the adapter's modules in one iife. */
const bundle = (body: string) => `"use strict";
(() => {
  function defineAdapter(factory) { api.adapter(factory); }
  function definePoll(poll) { api.poller(poll); }
  ${body}
})();
`;

test("the poll function may share no mutable module variable with on or render", () => {
  assert.deepEqual(pollIsolation(bundle(`var limit = 3;
function scale(x) { return x * limit; }
defineAdapter(game => ({ on: { press() { return scale(1); } }, render() { return ""; } }));
definePoll((now, hardware) => ({ battery: scale(hardware.read("battery")) }));`)), { polls: true, problems: [] });
  assert.deepEqual(pollIsolation(bundle(`defineAdapter(game => ({ on: { press() {} }, render() { return ""; } }));`)),
    { polls: false, problems: [] });

  const shared = pollIsolation(bundle(`var seen = { last: 0 };
function remember(game) { seen.last = game.state.charge.get(); }
defineAdapter(game => ({ on: { press() { remember(game); } }, render() { return ""; } }));
definePoll(() => ({ battery: seen.last }));`));
  assert.match(shared.problems.join(), /shares mutable module variables with on or render: seen/);
  const counter = pollIsolation(bundle(`var count = 0;
defineAdapter(game => ({ on: { press() { count = game.state.charge.get(); } }, render() { return ""; } }));
definePoll(() => ({ battery: count }));`));
  assert.match(counter.problems.join(), /: count\./);
  assert.match(pollIsolation(bundle(`function setup() { definePoll(() => ({ battery: 1 })); }
setup();
defineAdapter(game => ({ on: { press() {} }, render() { return ""; } }));`)).problems.join(), /at the top level/);
  assert.match(pollIsolation(bundle(`definePoll(() => ({})); definePoll(() => ({}));`)).problems.join(), /more than once/);
});

test("the probe accepts one poll function", () => {
  const binding = `__mjaculusModules["tet-bayou"]`;
  assert.equal(probeAdapter(`${binding}.adapter(function () {}); ${binding}.poller(function () {}); ${binding}.renderer(function () {});`), undefined);
  assert.match(probeAdapter(`${binding}.adapter(function () {}); ${binding}.poller(function () {}); ${binding}.poller(function () {}); ${binding}.renderer(function () {});`) ?? "",
    /`poller` at most once/);
});

test("the partial-packs example builds; its ticks are out of the device adapter's reach and its poll gives its physical fields", async () => {
  const dir = await mkdtemp(join(tmpdir(), "tet-partial-packs-"));
  try {
    const result = await buildGame(join(packs, "tsconfig.json"), dir);
    const errors = result.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
      .map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n"));
    assert.deepEqual(errors, []);
    const adapter = await readFile(join(dir, "adapter-pack-generic.js"), "utf8");
    assert.match(adapter, /"events\\talarm\\t1\\nevents\\tbuy\\t2\\nevents\\tcheck\\t3\\nevents\\tsurvey\\t8\\nlocal\\t/);
    assert.doesNotMatch(adapter, /every~/);

    // Loaded against a stub: the poll function reads the hardware, and the runtime takes the physical fields by name.
    let poll: ((now: number, hardware: { read(name: string): number }) => Record<string, unknown>) | undefined;
    const readings: Record<string, number> = { button: 1, battery: 42 };
    const api: any = new Proxy({}, {
      get: (_, name) => name === "poller" ? (fn: typeof poll) => { poll = fn; }
        : name === "game" ? (text: string) => adapterGame(text, api) : () => undefined,
    });
    runInNewContext(adapter, { __mjaculusModules: { "tet-bayou": api } });
    assert.deepEqual({ ...poll!(0, { read: name => readings[name] }) }, { battery: 42, trigger: true });
    assert.match(adapter, /\\nphysical\\tbattery\\ttrigger"/);
  } finally { await rm(dir, { recursive: true, force: true }); }
});
