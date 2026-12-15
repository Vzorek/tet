import assert from "node:assert/strict";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { adapterGame, adapterTables, tableText } from "../analysis/adapter-core.js";
import { readDeviceClasses } from "../analysis/device-class.js";
import { runGameDefinition } from "../analysis/game-build.js";
import type { GameModel } from "../analysis/game-model.js";
import { partialGameSource } from "../analysis/runtime-game.js";

// docs/sessions.md#lasting-events: a timeline event that lasts, its start and end, `.active`, the adapter's
// `game.lasting`, and what the build refuses (GAME1036).

const here = dirname(fileURLToPath(import.meta.url));
const authoring = join(here, "../../games/authoring.d.ts");

/** A partial-root game with a lasting storm declared by `storm`, a farm, `body`, and `options` for its package. */
function game(body: string, storm = `{ zone: event.u32(0, 1) }, { lasts: seconds(5) }`, options = "") {
  return `import { definePackage, defineGame, deviceClass, event, gameTime, number, seconds } from ${JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"))};
export const game = defineGame({ state: {} });
export const storm = game.timelineEvent("storm", ${storm});
export const farm = deviceClass({ name: "farm", state: { local: { grain: number({ min: 0, max: 100 }, 0), ends: number({ min: 0, max: 100 }, 0) } } });
${body}
export default definePackage({ root: "partial", classes: [farm]${options} });
`;
}

/** The device classes of `source` and the errors of its build. */
async function build(source: string): Promise<{ games?: GameModel[]; errors: { code: number; message: string }[] }> {
  const dir = await mkdtemp(join(tmpdir(), "tet-lasting-"));
  try {
    const file = join(dir, "game.ts");
    await writeFile(file, source);
    const program = ts.createProgram([file], { strict: true, noEmit: true, target: ts.ScriptTarget.ES2022,
      module: ts.ModuleKind.NodeNext, skipLibCheck: true });
    const diagnostics: ts.Diagnostic[] = [];
    try {
      const games = readDeviceClasses(await runGameDefinition(program, [authoring]), diagnostics);
      const errors = diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
        .map(item => ({ code: item.code, message: ts.flattenDiagnosticMessageText(item.messageText, "\n") }));
      return { games, errors };
    } catch (error) {
      // A definition the reader refuses outright: each refusal, with its code.
      const all = (error as { all?: { code?: number; message: string }[] }).all;
      if (!all) throw error;
      return { errors: all.map(item => ({ code: item.code ?? 0, message: item.message })) };
    }
  } finally { await rm(dir, { recursive: true, force: true }); }
}

async function built(source: string): Promise<GameModel[]> {
  const { games, errors } = await build(source);
  assert.deepEqual(errors, []);
  assert.ok(games);
  return games;
}

async function refused(source: string, message: RegExp) {
  const { errors } = await build(source);
  assert.ok(errors.some(item => item.code === 1036 && message.test(item.message)),
    `expected GAME1036 ${message}, got ${JSON.stringify(errors)}`);
}

const reactions = `farm.on(storm.start, farm.state.local.grain.set(0));
farm.on(storm.end, farm.state.local.ends.add(1));
farm.every(1000, farm.state.local.grain.add(1)).precondition(storm.inactive({ zone: 0 }));
game.on("storm", storm.send({ zone: 0 })).precondition(storm.inactive());
game.on("long", storm.send({ zone: 1, length: 60 }));`;

test("a lasting event: an end type of its own, a length in its data, start and end reactions, and active tests", async () => {
  const games = await built(game(reactions));
  const events = games[0].package?.timelineEvents ?? [];
  const storm = events.find(item => item.name === "storm"), end = events.find(item => item.name === "storm end");
  assert.equal(storm?.lasts, 5, "in seconds");
  assert.equal(storm?.end, end?.code);
  assert.equal(end?.ends, storm?.code);
  assert.notEqual(end?.code, storm?.code);

  const farm = games.find(item => item.classInfo?.name === "farm")!;
  const source = partialGameSource(farm, [], false, false);
  assert.match(source, new RegExp(`api\\.lasting\\(${storm?.code}, ${end?.code}, \\d+, 2\\)`), "the length, two bytes");
  assert.match(source, /n\.active\(/, "the farm's tick tests what is underway");
});

test("a lasting event's adapter reads game.lasting.<name>.active(where)", async () => {
  const games = await built(game(reactions));
  const farm = games.find(item => item.classInfo?.name === "farm")!;
  const tables = adapterTables(farm);
  assert.ok(tables.lasting.storm, "the table names the lasting event");
  const asked: [number, readonly number[]][] = [];
  const adapter = adapterGame(tableText(tables), { read: () => 0, gameTime: () => 0,
    active: (type, tests) => { asked.push([type, tests]); return tests.at(-1) === 1 ? 1 : 0; } });
  assert.equal(adapter.lasting.storm.active({ zone: 1 }), true);
  assert.equal(adapter.lasting.storm.active({ zone: 0 }), false);
  assert.deepEqual(asked[0], [tables.lasting.storm.type, [tables.lasting.storm.fields.zone[0], tables.lasting.storm.fields.zone[1], 1]]);
  assert.throws(() => adapter.lasting.storm.active({ nothing: 1 }), /No datum nothing/);
});

test("the schedule sends a lasting event prepared", async () => {
  await built(game(reactions, undefined, `, schedule: [{ send: storm.send({ zone: 1 }), at: gameTime(60), prepared: true }]`));
});

test("the schedule sends any timeline event prepared whose data a device can hold", async () => {
  await built(game(`farm.on(storm, farm.state.local.grain.set(0));`, `{ zone: event.u32(0, 1) }`,
    `, schedule: [{ send: storm.send({ zone: 1 }), at: gameTime(60), prepared: true }]`));
});

test("GAME1036: what a lasting event cannot be", async () => {
  await refused(game(reactions, `{ zone: event.u32(0, 1) }, { lasts: 1500 }`), /whole seconds/);
  await refused(game(`farm.on(storm.start, farm.state.local.grain.set(0));`, `{ length: event.u32(0, 1) }, { lasts: seconds(5) }`),
    /has its length already/);
  await refused(game(`farm.on(storm.start, farm.state.local.grain.set(0));`,
    `{ a: event.u32(0, 0xffffffff), b: event.u32(0, 0xffffffff), c: event.u32(0, 0xffffffff), d: event.u32(0, 0xffffffff) }, { lasts: seconds(5) }`),
    /16/);
  await refused(game(`farm.on(storm, farm.state.local.grain.set(0));`), /react to its start or its end/);
  await refused(game(`farm.on(storm.start, farm.state.local.grain.set(0));`, `{ zone: event.u32(0, 1) }`), /does not last, so it has no start/);
  await refused(game(`farm.on(storm, farm.state.local.grain.set(0));
farm.every(1000, farm.state.local.grain.add(1)).precondition(storm.active());`, `{ zone: event.u32(0, 1) }`), /never active/);
  await refused(game(`farm.on(storm.start, farm.state.local.grain.set(0));
farm.every(1000, farm.state.local.grain.add(1)).precondition(storm.active({ nothing: 1 } as any));`), /has no "nothing"/);
  await refused(game(`farm.on(storm, farm.state.local.grain.set(0));`,
    `{ a: event.u32(0, 0xffffffff), b: event.u32(0, 0xffffffff), c: event.u32(0, 0xffffffff), d: event.u32(0, 0xffffffff), e: event.u32(0, 1) }`,
    `, schedule: [{ send: storm.send({ a: 1, b: 1, c: 1, d: 1, e: 1 }), at: gameTime(60), prepared: true }]`),
    /A prepared timeline event's data takes at most 16 bytes/);
});
