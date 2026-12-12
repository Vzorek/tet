import assert from "node:assert/strict";
import { test } from "node:test";
import { mkdtemp, writeFile, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { verifyScopedGame } from "../analysis/scoped-verification.js";
import { buildGame } from "../analysis/game-build.js";
import type { GameModel, Operation } from "../analysis/game-model.js";

function fixture(operations: Operation[]): GameModel {
  return { classInfo: { name: "player", code: 1, root: false },
    fields: [{ name: "fuel", section: "state", value: 10, min: 0, max: 10 },
      { name: "limit", section: "params", value: 2, min: 2, max: 2 }], targets: [],
    predicates: [{ name: "fuelEnough", source: "field", code: 1, value: 2 }], operations };
}
const spend: Operation = { name: "spend", predicate: 1, apply: [{ code: 1, kind: "subtract", value: 2 }],
  reconcile: [{ code: 1, kind: "subtractClamped", value: 2 }] };

test("scoped SMT separates monotonic predicates, unstable authorization and retained effects", async () => {
  const [result] = await verifyScopedGame(fixture([spend]));
  assert.equal(result.predicateMonotonicity.status, "proven");
  assert.equal(result.invariantPreservation.status, "proven");
  assert.equal(result.guaranteedEffectPreservation.status, "unknown");
  assert.equal(result.invariantConfluence.status, "unknown");
  assert.equal(result.predicateAlwaysTrue.status, "disproven");
});

test("scoped SMT treats arithmetic admission and immutable params separately from guard stability", async () => {
  const add: Operation = { name: "add", predicate: 1, apply: [{ code: 1, kind: "add", value: 1 }], reconcile: [] };
  const game = fixture([add]);
  game.predicates[0] = { name: "params", source: "field", code: 2, value: 2 };
  const [result] = await verifyScopedGame(game);
  assert.equal(result.predicateAlwaysTrue.status, "proven");
  assert.equal(result.predicateMonotonicity.status, "proven");
  assert.equal(result.invariantPreservation.status, "proven");
});

test("scoped SMT returns unknown for budgets and unsupported actions", async () => {
  const [timeout] = await verifyScopedGame(fixture([spend]), { resourceLimit: 0 });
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
});

test("scoped build elides only proven tautologies from the generated JS", async () => {
  const dir = await mkdtemp(join(tmpdir(), "tet-scoped-proof-"));
  const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));
  try {
    await writeFile(join(dir, "game.mts"), `import { deviceClass, definePackage, number } from ${JSON.stringify(authoring)};
const player = deviceClass({ name: "player", state: { local: { value: number({ min: 0, max: 10 }, 0) } } });
player.on("safe", player.state.local.value.set(1)).precondition(player.state.local.value.atLeast(0));
export default definePackage({root: "full", classes: [player]});`);
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: { strict: true, module: "NodeNext", target: "ES2022" }, files: ["game.mts"] }));
    const proven = await buildGame(join(dir, "tsconfig.json"), join(dir, "proven"));
    assert.equal(proven.diagnostics.filter(d => d.category === ts.DiagnosticCategory.Error).length, 0, proven.diagnostics.map(d => ts.flattenDiagnosticMessageText(d.messageText, "\n")).join("\n"));
    assert.equal(proven.verification?.[0].predicateElided, true);
    assert.match(await readFile(join(dir, "proven", "class-1.js"), "utf8"), /if \(phase === 0\) return true;/);
    const skipped = await buildGame(join(dir, "tsconfig.json"), join(dir, "skipped"), { resourceLimit: 0 });
    assert.equal(skipped.verification?.[0].predicateElided, false);
    assert.match(await readFile(join(dir, "skipped", "class-1.js"), "utf8"), /if \(phase === 0\) return n\.read\(0\) >= 0;/);
  } finally { await rm(dir, { recursive: true, force: true }); }
});

test("a proven seeded-capture tautology retains its operand validation in generated code", async () => {
  const dir = await mkdtemp(join(tmpdir(), "tet-scoped-seed-"));
  const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));
  try {
    await writeFile(join(dir, "game.mts"), `import { deviceClass, random, definePackage, number } from ${JSON.stringify(authoring)};
const player = deviceClass({ name: "player", state: { local: { value: number({ min: 0, max: 10 }, 0) } } });
const captures = random.capture({ zero: random.u32(0, 0) });
player.on("safe", player.state.local.value.set(1))
  .precondition(player.state.local.value.atLeast(captures.zero));
export default definePackage({root: "full", classes: [player]});`);
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: { strict: true, module: "NodeNext", target: "ES2022" }, files: ["game.mts"] }));
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "generated"));
    assert.equal(result.diagnostics.filter(d => d.category === ts.DiagnosticCategory.Error).length, 0);
    assert.equal(result.verification?.[0].predicateAlwaysTrue.status, "proven");
    assert.equal(result.verification?.[0].predicateElided, false);
    assert.match(await readFile(join(dir, "generated", "class-1.js"), "utf8"), /return n\.read\(0\) >= n\.capture\(1, 0\);/);
  } finally { await rm(dir, { recursive: true, force: true }); }
});

test("bounds-relative tautologies retain guards for direct callers with repairable invalid states", async () => {
  const dir = await mkdtemp(join(tmpdir(), "tet-scoped-bound-"));
  const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));
  try {
    await writeFile(join(dir, "game.mts"), `import { deviceClass, definePackage, number } from ${JSON.stringify(authoring)};
const player = deviceClass({ name: "player", state: { local: { value: number({ min: 2, max: 10 }, 2) } } });
player.on("repair", player.state.local.value.set(2)).precondition(player.state.local.value.atLeast(2));
export default definePackage({root: "full", classes: [player]});`);
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: { strict: true, module: "NodeNext", target: "ES2022" }, files: ["game.mts"] }));
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "generated"));
    assert.equal(result.diagnostics.filter(d => d.category === ts.DiagnosticCategory.Error).length, 0);
    assert.equal(result.verification?.[0].predicateAlwaysTrue.status, "proven");
    assert.equal(result.verification?.[0].predicateTrueForAllU32Inputs.status, "disproven");
    assert.equal(result.verification?.[0].predicateElided, false);
    assert.match(await readFile(join(dir, "generated", "class-1.js"), "utf8"), /return n\.read\(0\) >= 2;/);
  } finally { await rm(dir, { recursive: true, force: true }); }
});
