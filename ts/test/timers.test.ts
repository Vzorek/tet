import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { test } from "node:test";
import { runInNewContext } from "node:vm";
import ts from "typescript";
import { buildNativeGame } from "../analysis/native-game.js";
import { runtimeGameSource } from "../analysis/runtime-game.js";
import { verifyScopedGame } from "../analysis/scoped-verification.js";
import type { NativeGame, Operation } from "../analysis/native-model.js";

const authoring = fileURLToPath(new URL("../../native/authoring.js", import.meta.url));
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

function timed(predicates: NativeGame["predicates"], operation: Operation): NativeGame {
  return { classInfo: { name: "player", code: 1, singleton: false },
    fields: [{ name: "door", section: "state", value: 0, min: 0, max: 1 }, { name: "fuel", section: "state", value: 10, min: 0, max: 10 }],
    targets: [], predicates, operations: [operation] };
}

test("a timer on the recorded game time is stable; a tautological timer is elided", async () => {
  const open: Operation = { name: "open", predicate: 1, timed: true, apply: [{ code: 1, kind: "set", value: 1 }], reconcile: [] };
  const [result] = await verifyScopedGame(timed([{ name: "late", source: "time", code: 0, value: 10_000 }], open));
  // The recorded time is fixed per event, so no concurrent event can change the guard.
  assert.equal(result.predicateMonotonicity.status, "proven");
  assert.equal(result.preconditionStability.status, "proven");
  assert.equal(result.commutativity.status, "proven");
  assert.equal(result.predicateAlwaysTrue.status, "disproven");

  const [always] = await verifyScopedGame(timed([{ name: "now", source: "time", code: 0, value: 0 }], open));
  assert.equal(always.predicateTrueForAllU32Inputs.status, "proven");

  // A timer conjoined with a mutable field guard is only as stable as that guard.
  const spend: Operation = { name: "spend", predicate: 1, predicates: [1, 2], timed: true,
    apply: [{ code: 2, kind: "subtract", value: 2 }], reconcile: [] };
  const [mixed] = await verifyScopedGame(timed([{ name: "late", source: "time", code: 0, value: 10_000 },
    { name: "fuel", source: "field", code: 2, value: 2 }], spend));
  assert.equal(mixed.preconditionStability.status, "disproven");

  // A timer on an event that records no time is not modeled: unknown, never proven.
  const [unsupported] = await verifyScopedGame(timed([{ name: "late", source: "time", code: 0, value: 1 }], { ...open, timed: false }));
  assert.equal(unsupported.preconditionStability.status, "unknown");
  assert.equal(unsupported.predicateAlwaysTrue.status, "unknown");
});

test("generated logic records the time after the inputs and compares only the recorded word", () => {
  const game: NativeGame = { ...timed([{ name: "late", source: "time", code: 0, value: 10_000 }],
    { name: "open", predicate: 1, timed: true, apply: [{ code: 1, kind: "set", value: 1 }], reconcile: [],
      captures: [{ name: "pin", code: 1, min: 0, max: 9, count: 1, payloadWord: 1 }] }) };
  const code = runtimeGameSource(game);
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
  const untimed = runtimeGameSource({ ...game, predicates: [], operations: [{ ...game.operations[0], predicate: 0, timed: undefined }] });
  assert.doesNotMatch(untimed, /eventTime|recordTime/);
});

test("the timers example builds with stable timers, and its device adapter gets the device clock and game time", async () => {
  const output = await mkdtemp(join(tmpdir(), "tet-timers-example-"));
  try {
    const project = fileURLToPath(new URL("../../native/timers/tsconfig.json", import.meta.url));
    const result = await buildNativeGame(project, output, { backend: "runtime", timeoutMs: 2000 });
    assert.deepEqual(errors(result.diagnostics), []);
    const open = result.verification?.find(item => item.operation === "open");
    assert.equal(open?.preconditionStability.status, "proven");
    assert.equal(result.diagnostics.some(d => ts.flattenDiagnosticMessageText(d.messageText, "\n").startsWith("open ")), false);
    const logic = await readFile(join(output, "class-1.js"), "utf8");
    assert.match(logic, /return n\.eventTime\(\) >= 10000;/);
    assert.match(logic, /return n\.eventTime\(\) >= 60000 && n\.read\(0\) >= 1;/);

    let input: (event: string, now: number) => number[] = () => [];
    let render: (paused: boolean, now: number) => string = () => "";
    let gameTime = 0;
    runInNewContext(await readFile(join(output, "adapter-player-generic.js"), "utf8"), { __mjaculusModules: { "tet-bayou": {
      adapter(callback: typeof input) { input = callback; },
      renderer(callback: typeof render) { render = callback; },
      read: () => 0,
      gameTime: () => gameTime,
    } } });
    // The event translation function (the `adapter` export) returns only the event code and inputs; native code
    // appends the recorded time.
    assert.deepEqual(Array.from(input("score", 1500)), [2, 3]);
    gameTime = 61_000;
    assert.equal(render(true, 1600), "paused t=61000 now=1600 presses=1 since=100 opened=0 score=0");
  } finally {
    await rm(output, { recursive: true, force: true });
  }
});

test("timer durations are build-time constants, take one payload word and need the runtime backend", async () => {
  const header = `import { DeviceClass, object, local, event, elapsed, seconds, minutes, all, definePackage } from AUTHORING;
const player = new DeviceClass("player", { state: object({ door: local.number({ min: 0, max: 1 }, 0) }) });
const open = player.state.door.set(1);
`;
  const footer = `export default definePackage({ root: "full", remoteReconciliation: "always", classes: [player] });\n`;
  await scratch(`${header}player.registerEvent("open", all(elapsed(minutes(2)), elapsed(seconds(3))), open, open);\n${footer}`,
    async (project, dir) => {
      const runtime = await buildNativeGame(project, join(dir, "runtime"), { backend: "runtime" });
      assert.deepEqual(errors(runtime.diagnostics), []);
      assert.match(await readFile(join(dir, "runtime", "class-1.js"), "utf8"), /n\.eventTime\(\) >= 120000 && n\.eventTime\(\) >= 3000/);
      const reference = await buildNativeGame(project, join(dir, "native"));
      assert.match(errors(reference.diagnostics).join("\n"), /open: timers require the runtime backend/);
    });
  await scratch(`${header}player.registerEvent("open", elapsed(1.5), open, open);\n${footer}`, async (project, dir) => {
    const result = await buildNativeGame(project, join(dir, "out"), { backend: "runtime" });
    assert.match(errors(result.diagnostics).join("\n"), /timer duration in milliseconds must be a literal integer/);
  });
  await scratch(`${header}player.registerEvent("open", elapsed(minutes(71583)), open, open);\n${footer}`, async (project, dir) => {
    const result = await buildNativeGame(project, join(dir, "out"), { backend: "runtime" });
    assert.match(errors(result.diagnostics).join("\n"), /timer duration in minutes must be a literal integer from 0 through 71582/);
  });
  await scratch(`${header}const inputs = event.capture({ pins: event.list(24, event.u32(0, 9)) });
player.registerEvent("open", inputs, elapsed(1), open, open);\n${footer}`, async (project, dir) => {
    const result = await buildNativeGame(project, join(dir, "out"), { backend: "runtime" });
    assert.match(errors(result.diagnostics).join("\n"), /records its game time in one payload word; at most 23 recorded input words remain/);
  });
});
