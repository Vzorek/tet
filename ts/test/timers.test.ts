import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { test } from "node:test";
import { runInNewContext } from "node:vm";
import { adapterGame } from "../analysis/adapter-core.js";
import ts from "typescript";
import { buildGame } from "../analysis/game-build.js";
import { partialGameSource } from "../analysis/runtime-game.js";
import { verifyScopedGame } from "../analysis/scoped-verification.js";
import type { GameModel, Operation } from "../analysis/game-model.js";

const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));
const errors = (diagnostics: readonly ts.Diagnostic[]) => diagnostics
  .filter(d => d.category === ts.DiagnosticCategory.Error)
  .map(d => ts.flattenDiagnosticMessageText(d.messageText, "\n"));

async function scratch<T>(source: string, body: (project: string, dir: string) => Promise<T>): Promise<T> {
  const dir = await mkdtemp(join(tmpdir(), "tet-timers-"));
  try {
    await writeFile(join(dir, "game.mts"), source.replaceAll("AUTHORING", JSON.stringify(authoring)));
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: { strict: true, module: "NodeNext", target: "ES2022" }, files: ["game.mts"] }));
    return await body(join(dir, "tsconfig.json"), dir);
  } finally { await rm(dir, { recursive: true, force: true }); }
}

function timed(predicates: GameModel["predicates"], operation: Operation): GameModel {
  return { classInfo: { name: "player", code: 1, root: false },
    fields: [{ name: "door", section: "state", value: 0, min: 0, max: 1 }, { name: "fuel", section: "state", value: 10, min: 0, max: 10 }],
    targets: [], predicates, operations: [operation] };
}

test("a timer on the recorded game time is monotonic; a tautological timer is elided", async () => {
  const open: Operation = { name: "open", predicate: 1, timed: true, apply: [{ code: 1, kind: "set", value: 1 }], reconcile: [] };
  const [result] = await verifyScopedGame(timed([{ name: "late", source: "time", code: 0, value: 10_000 }], open));
  assert.equal(result.predicateMonotonicity.status, "proven");
  assert.equal(result.predicateAlwaysTrue.status, "disproven");

  const [always] = await verifyScopedGame(timed([{ name: "now", source: "time", code: 0, value: 0 }], open));
  assert.equal(always.predicateTrueForAllU32Inputs.status, "proven");
});

test("generated logic records the time after the inputs and compares only the recorded word", () => {
  const game: GameModel = { ...timed([{ name: "late", source: "time", code: 0, value: 10_000 }],
    { name: "open", predicate: 1, timed: true, apply: [{ code: 1, kind: "set", value: 1 }], reconcile: [],
      captures: [{ name: "pin", code: 1, min: 0, max: 9, count: 1, payloadWord: 1 }] }) };
  const code = partialGameSource(game, []);
  assert.match(code, /api\.captureDefinition\(1, 1, 0, 9, 1, 1\);\n {2}api\.recordTime\(1\);/);
  let handler: (event: number, phase: number) => boolean = () => false;
  let recorded = 0;
  runInNewContext(code, { __mjaculusModules: { "tet-bayou": {
    configure() {}, field() {}, event() {}, captureDefinition() {}, recordTime() {},
    install(callback: typeof handler) { handler = callback; },
    eventTime: () => recorded,
    gameTime: () => { throw new Error("rules never read the live game time"); },
  } } });
  recorded = 9_999;
  assert.equal(handler(1, 0), false);
  recorded = 10_000;
  assert.equal(handler(1, 0), true);

  // Games without timers keep their former bytes.
  const untimed = partialGameSource({ ...game, predicates: [], operations: [{ ...game.operations[0], predicate: 0, timed: undefined }] }, []);
  assert.doesNotMatch(untimed, /eventTime|recordTime/);
});

test("the timers example builds with timers, and its device adapter gets the device clock and game time", async () => {
  const output = await mkdtemp(join(tmpdir(), "tet-timers-example-"));
  try {
    const project = fileURLToPath(new URL("../../games/timers/tsconfig.json", import.meta.url));
    const result = await buildGame(project, output, { resourceLimit: 10_000_000 });
    assert.deepEqual(errors(result.diagnostics), []);
    assert.equal(result.diagnostics.some(d => ts.flattenDiagnosticMessageText(d.messageText, "\n").startsWith("open ")), false);
    const logic = await readFile(join(output, "class-1.js"), "utf8");
    assert.match(logic, /return n\.eventTime\(\) >= 10000;/);
    assert.match(logic, /return n\.eventTime\(\) >= 60000 && n\.read\(0\) >= 1;/);

    let input: Record<string, (now: number, parameters: object, ctx: object) => number[]> = {};
    let render: (event: object, api: object, ctx: object, dt: number) => unknown = () => undefined;
    let ctx: object = {};
    let gameTime = 0;
    runInNewContext(await readFile(join(output, "adapter-player-generic.js"), "utf8"), { __mjaculusModules: { "tet-bayou": {
      adapter(on: typeof input) { input = on; },
      renderer(callback: typeof render, _self: object, context: object) { render = callback; ctx = context; },
      game: (text: string) => adapterGame(text, { read: () => 0, gameTime: () => gameTime, paused: () => true }),
    } } });
    // The render's context starts as a copy of what the adapter declares.
    assert.deepEqual({ ...ctx }, { presses: 0, since: 0, pressed: false });
    // An event's handler returns only the event code and inputs; native code appends the recorded time. It counts the
    // press in the context.
    assert.deepEqual(Array.from(input.score(1500, {}, ctx)), [2, 3]);
    gameTime = 61_000;
    let shown = "";
    const api = { text: (text: string) => { shown = text; } };
    // The press renders at once, then a frame a second adds the ms since it.
    assert.equal(render({ kind: "changed" }, api, ctx, 400), 1000);
    assert.equal(shown, "paused t=61000 presses=1 since=0 opened=0 score=0");
    assert.equal(render({ kind: "frame" }, api, ctx, 1000), 1000);
    assert.equal(shown, "paused t=61000 presses=1 since=1000 opened=0 score=0");
  } finally {
    await rm(output, { recursive: true, force: true });
  }
});

test("timer durations are build-time constants", async () => {
  const header = `import { deviceClass, event, elapsed, seconds, minutes, all, definePackage, number } from AUTHORING;
const player = deviceClass({ name: "player", state: { local: { door: number({ min: 0, max: 1 }, 0) } } });
const open = player.state.local.door.set(1);
`;
  const footer = `export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player] });\n`;
  await scratch(`${header}player.on("open", open).precondition(all(elapsed(minutes(2)), elapsed(seconds(3))));\n${footer}`,
    async (project, dir) => {
      const runtime = await buildGame(project, join(dir, "runtime"));
      assert.deepEqual(errors(runtime.diagnostics), []);
      assert.match(await readFile(join(dir, "runtime", "class-1.js"), "utf8"), /n\.eventTime\(\) >= 120000 && n\.eventTime\(\) >= 3000/);
    });
  await scratch(`${header}player.on("open", open).precondition(elapsed(1.5));\n${footer}`, async (project, dir) => {
    const result = await buildGame(project, join(dir, "out"));
    assert.match(errors(result.diagnostics).join("\n"), /timer duration in milliseconds must be a literal integer/);
  });
  await scratch(`${header}player.on("open", open).precondition(elapsed(minutes(71583)));\n${footer}`, async (project, dir) => {
    const result = await buildGame(project, join(dir, "out"));
    assert.match(errors(result.diagnostics).join("\n"), /timer duration in minutes must be a literal integer from 0 through 71582/);
  });
});
