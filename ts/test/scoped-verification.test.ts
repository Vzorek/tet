import assert from "node:assert/strict";
import { test } from "node:test";
import { mkdtemp, writeFile, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { verifyScopedGame, scopedModel } from "../analysis/scoped-verification.js";
import { buildNativeGame } from "../analysis/native-game.js";
import type { NativeGame, Operation } from "../analysis/native-model.js";
import type { Expr } from "../verification/model.js";

function fixture(operations: Operation[]): NativeGame {
  return { classInfo: { name: "player", code: 1, singleton: false },
    fields: [{ name: "fuel", section: "state", value: 10, min: 0, max: 10 },
      { name: "limit", section: "info", value: 2, min: 2, max: 2 }], targets: [],
    predicates: [{ name: "fuelEnough", source: "field", code: 1, value: 2 }], operations };
}
const spend: Operation = { name: "spend", predicate: 1, apply: [{ code: 1, kind: "subtract", value: 2 }],
  reconcile: [{ code: 1, kind: "subtractClamped", value: 2 }] };

test("scoped SMT separates monotonic predicates, unstable authorization and retained effects", async () => {
  const [result] = await verifyScopedGame(fixture([spend]));
  assert.equal(result.predicateMonotonicity.status, "proven");
  assert.equal(result.preconditionStability.status, "disproven");
  assert.equal(result.invariantPreservation.status, "proven");
  assert.equal(result.guaranteedEffectPreservation.status, "unknown");
  assert.equal(result.invariantConfluence.status, "unknown");
  assert.equal(result.predicateAlwaysTrue.status, "disproven");
});

test("scoped SMT treats arithmetic admission and immutable info separately from guard stability", async () => {
  const add: Operation = { name: "add", predicate: 1, apply: [{ code: 1, kind: "add", value: 1 }], reconcile: [] };
  const game = fixture([add]);
  game.predicates[0] = { name: "info", source: "field", code: 2, value: 2 };
  const [result] = await verifyScopedGame(game);
  assert.equal(result.predicateAlwaysTrue.status, "proven");
  assert.equal(result.predicateMonotonicity.status, "proven");
  assert.equal(result.preconditionStability.status, "disproven");
  assert.equal(result.invariantPreservation.status, "proven");
});

test("scoped SMT returns unknown for budgets and unsupported native actions", async () => {
  const [timeout] = await verifyScopedGame(fixture([spend]), { timeoutMs: 0 });
  assert.equal(timeout.preconditionStability.status, "unknown");
  assert.equal(timeout.predicateAlwaysTrue.status, "unknown");
  const invalid = { ...spend, apply: [{ code: 1, kind: "multiply", value: 2 }] } as unknown as Operation;
  const [unsupported] = await verifyScopedGame(fixture([invalid]));
  assert.equal(unsupported.invariantPreservation.status, "unknown");
});

test("seeded draw counterexamples remain unknown until seed reachability is established", async () => {
  const game = fixture([{ ...spend, captures: [{ name: "cost", code: 1, min: 1, max: 3, count: 1 }],
    apply: [{ code: 1, kind: "subtract", value: 0, capture: 1 }] }]);
  const [result] = await verifyScopedGame(game);
  assert.equal(result.invariantPreservation.status, "proven");
  assert.equal(result.preconditionStability.status, "unknown");
  if (result.preconditionStability.status === "unknown") assert.ok(result.preconditionStability.candidateCounterexample);
});

function evaluate(expression: Expr, state: Record<string, number | boolean>): number | boolean {
  switch (expression.kind) {
    case "int": return Number(expression.value);
    case "bool": return expression.value;
    case "field": return state[expression.name];
    case "not": return !evaluate(expression.operand, state);
    case "and": return expression.operands.every(item => evaluate(item, state));
    case "or": return expression.operands.some(item => evaluate(item, state));
    case "ite": return evaluate(expression.condition, state) ? evaluate(expression.then, state) : evaluate(expression.else, state);
    default: {
      const a = Number(evaluate(expression.left, state));
      const b = Number(evaluate(expression.right, state));
      switch (expression.kind) {
        case "add": return a + b; case "sub": return a - b;
        case "eq": return a === b; case "lt": return a < b; case "le": return a <= b;
        case "gt": return a > b; case "ge": return a >= b;
      }
    }
  }
}

// Atomic events: the add's operand reads fuel before the event, not after the subtract.
test("symbolic replay matches atomic operands, transactional failure and the declared clamp floor", () => {
  const game = fixture([{ name: "sequence", predicate: 1,
    apply: [{ code: 1, kind: "subtract", value: 1 }, { code: 1, kind: "add", value: 0, valueField: 1 }],
    reconcile: [{ code: 1, kind: "subtractClamped", value: 7 }] }]);
  game.fields[0].min = 2;
  const { model } = scopedModel(game, game.operations[0]);
  for (let fuel = 2; fuel <= 10; ++fuel) {
    const afterSequence = fuel - 1 + fuel;
    const expected = afterSequence <= 10 ? afterSequence : Math.max(2, fuel - 7);
    assert.equal(evaluate(model.transitions.replay.assignments.s0, { s0: fuel, s1: 2, choice: 0 }), expected);
  }
  game.operations[0].reconcile = [{ code: 1, kind: "set", value: 99 }];
  const rejected = scopedModel(game, game.operations[0]);
  assert.equal(evaluate(rejected.model.transitions.replay.assignments.s0, { s0: 10, s1: 2, choice: 0 }), 10);
});

test("scoped build elides only proven tautologies directly in generated C++ and JavaScript", async () => {
  const dir = await mkdtemp(join(tmpdir(), "tet-scoped-proof-"));
  const authoring = fileURLToPath(new URL("../../native/authoring.js", import.meta.url));
  try {
    await writeFile(join(dir, "game.mts"), `import { DeviceClass, object, local, definePackage } from ${JSON.stringify(authoring)};
const player = new DeviceClass("player", { state: object({ value: local.number({ min: 0, max: 10 }, 0) }) });
player.registerEvent("safe", player.state.value.atLeast(0), player.state.value.set(1), player.state.value.set(0));
export default definePackage({root: "full", remoteReconciliation: "always", classes: [player]});`);
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: { strict: true, module: "NodeNext", target: "ES2022" }, files: ["game.mts"] }));
    const proven = await buildNativeGame(join(dir, "tsconfig.json"), join(dir, "proven"));
    assert.equal(proven.diagnostics.filter(d => d.category === ts.DiagnosticCategory.Error).length, 0, proven.diagnostics.map(d => ts.flattenDiagnosticMessageText(d.messageText, "\n")).join("\n"));
    assert.equal(proven.verification?.[0].predicateElided, true);
    const header = await readFile(join(dir, "proven", "game.hpp"), "utf8");
    assert.match(header, /array<Predicate, 0> predicate_1/);
    const skipped = await buildNativeGame(join(dir, "tsconfig.json"), join(dir, "skipped"), { timeoutMs: 0 });
    assert.equal(skipped.verification?.[0].predicateElided, false);
    const original = await readFile(join(dir, "skipped", "game.hpp"), "utf8");
    assert.match(original, /array<Predicate, 1> predicate_1/);
    assert.notEqual(await readFile(join(dir, "proven", "game.js"), "utf8"), await readFile(join(dir, "skipped", "game.js"), "utf8"));
    const diagnostic = skipped.diagnostics.find(d => d.code === 1003);
    assert.ok(diagnostic?.file?.fileName.endsWith("game.mts"));
    assert.ok(diagnostic?.start !== undefined);
  } finally { await rm(dir, { recursive: true, force: true }); }
});

test("a proven seeded-capture tautology retains its operand validation in generated code", async () => {
  const dir = await mkdtemp(join(tmpdir(), "tet-scoped-seed-"));
  const authoring = fileURLToPath(new URL("../../native/authoring.js", import.meta.url));
  try {
    await writeFile(join(dir, "game.mts"), `import { DeviceClass, object, local, random, definePackage } from ${JSON.stringify(authoring)};
const player = new DeviceClass("player", { state: object({ value: local.number({ min: 0, max: 10 }, 0) }) });
const captures = random.capture({ zero: random.u32(0, 0) });
player.registerEvent("safe", captures, player.state.value.atLeast(captures.zero), player.state.value.set(1), player.state.value.set(0));
export default definePackage({root: "full", remoteReconciliation: "always", classes: [player]});`);
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: { strict: true, module: "NodeNext", target: "ES2022" }, files: ["game.mts"] }));
    const result = await buildNativeGame(join(dir, "tsconfig.json"), join(dir, "generated"));
    assert.equal(result.diagnostics.filter(d => d.category === ts.DiagnosticCategory.Error).length, 0);
    assert.equal(result.verification?.[0].predicateAlwaysTrue.status, "proven");
    assert.equal(result.verification?.[0].predicateElided, false);
    const header = await readFile(join(dir, "generated", "game.hpp"), "utf8");
    assert.match(header, /array<Predicate, 1> predicate_1/);
    assert.match(header, /\.comparison = Compare::GreaterEqual, \.value = 0u, \.capture = 1u, \.element = 0u/);
    const javascript = await readFile(join(dir, "generated", "game.js"), "utf8");
    const data = (await import(`data:text/javascript,${encodeURIComponent(javascript)}`)).default;
    assert.equal(data.classes[0].operations[0][1], 1);
  } finally { await rm(dir, { recursive: true, force: true }); }
});

test("bounds-relative tautologies retain guards for direct callers with repairable invalid states", async () => {
  const dir = await mkdtemp(join(tmpdir(), "tet-scoped-bound-"));
  const authoring = fileURLToPath(new URL("../../native/authoring.js", import.meta.url));
  try {
    await writeFile(join(dir, "game.mts"), `import { DeviceClass, object, local, definePackage } from ${JSON.stringify(authoring)};
const player = new DeviceClass("player", { state: object({ value: local.number({ min: 2, max: 10 }, 2) }) });
player.registerEvent("repair", player.state.value.atLeast(2), player.state.value.set(2), player.state.value.set(2));
export default definePackage({root: "full", remoteReconciliation: "always", classes: [player]});`);
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: { strict: true, module: "NodeNext", target: "ES2022" }, files: ["game.mts"] }));
    const result = await buildNativeGame(join(dir, "tsconfig.json"), join(dir, "generated"));
    assert.equal(result.diagnostics.filter(d => d.category === ts.DiagnosticCategory.Error).length, 0);
    assert.equal(result.verification?.[0].predicateAlwaysTrue.status, "proven");
    assert.equal(result.verification?.[0].predicateTrueForAllU32Inputs.status, "disproven");
    assert.equal(result.verification?.[0].predicateElided, false);
    const header = await readFile(join(dir, "generated", "game.hpp"), "utf8");
    assert.match(header, /array<Predicate, 1> predicate_1/);
    assert.match(header, /\.comparison = Compare::GreaterEqual, \.value = 2u/);
    const javascript = await readFile(join(dir, "generated", "game.js"), "utf8");
    const data = (await import(`data:text/javascript,${encodeURIComponent(javascript)}`)).default;
    assert.equal(data.classes[0].operations[0][1], 1);
  } finally { await rm(dir, { recursive: true, force: true }); }
});
