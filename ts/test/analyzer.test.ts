import assert from "node:assert/strict";
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { analyzeProgram } from "../analysis/analyzer.js";
import { formatDiagnostic, loadProject } from "../analysis/project.js";

const framework = fileURLToPath(new URL("../../semantics.js", import.meta.url));
const imports = `
import {
  arbitraryPredicate, thresholdPredicate, allPredicates, ledgerEffect, defineOperation, submitStable,
} from ${JSON.stringify(framework)};
const raise = ledgerEffect("raise", {
  target: "factory", join: { kind: "flag" }, authorization: { kind: "unconditional" },
});
`;

async function analyze(
  source: string,
  { resourceLimit, extra = {} }: { resourceLimit?: number; extra?: Record<string, string> } = {},
): Promise<ts.DiagnosticWithLocation[]> {
  const directory = mkdtempSync(join(tmpdir(), "tet-analyzer-"));
  try {
    writeFileSync(join(directory, "package.json"), '{"type":"module"}');
    writeFileSync(join(directory, "tsconfig.json"), JSON.stringify({
      compilerOptions: { strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true },
      include: ["*.ts", "nested/*.ts"],
    }));
    mkdirSync(join(directory, "nested"));
    for (const [file, contents] of Object.entries(extra)) writeFileSync(join(directory, file), contents);
    writeFileSync(join(directory, "game.ts"), source);
    const { program, diagnostics } = loadProject(directory);
    assert.ok(program, diagnostics.map(diagnostic => formatDiagnostic(diagnostic)).join(""));
    return await analyzeProgram(program, { resourceLimit, frameworkFileName: framework.replace(/\.js$/, ".ts") });
  } finally {
    rmSync(directory, { recursive: true, force: true });
  }
}

function messages(diagnostics: readonly ts.Diagnostic[]): string {
  return diagnostics.map(diagnostic => formatDiagnostic(diagnostic)).join("");
}

test("reports source-located explicit and implicit chains through branch guards and helper callbacks", async () => {
  const diagnostics = await analyze(`${imports}
const currentTerritoryOwner = arbitraryPredicate("currentTerritoryOwner", () => true);
const capture = defineOperation({
  name: "captureTerritory", predicate: currentTerritoryOwner, effect: raise,
});
const captureAlias = capture;
function branch(flag: boolean) {
  if (flag) return captureAlias;
  return undefined;
}
const award = defineOperation({
  name: "awardResources", run: () => branch(false), effect: raise,
});
const unlock = defineOperation({
  name: "unlockFactory", dependencies: [award], effect: raise, requiresStable: true,
});
`);
  const chain = /unlockFactory -> awardResources -> captureTerritory -> currentTerritoryOwner: .*concurrent operation/;
  const diagnostic = diagnostics.find(item => chain.test(String(item.messageText)));
  assert.ok(diagnostic, messages(diagnostics));
  assert.equal(diagnostic.code, 1001);
  assert.equal(diagnostic.category, ts.DiagnosticCategory.Error);
  assert.match(formatDiagnostic(diagnostic), /game\.ts\(21,16\): error GAME1001/);
  assert.equal(diagnostic.relatedInformation?.[0]?.file?.fileName, diagnostic.file.fileName);
  assert.ok(diagnostics.some(item => item.category === ts.DiagnosticCategory.Warning &&
    String(item.messageText).startsWith("captureTerritory -> currentTerritoryOwner")));
});

test("accepts stable ledger thresholds and stable transitive declarations through user re-exports", async () => {
  const diagnostics = await analyze(`
import { thresholdPredicate, allPredicates, ledgerEffect } from ${JSON.stringify(framework)};
import { operation as alias } from "./nested/barrel.js";
const publish = alias;
const threshold = { target: "factory", threshold: { kind: "flag" } } as const;
const used = thresholdPredicate("used", threshold);
const guard = allPredicates("guard", used);
const raise = ledgerEffect("raise", {
  target: "factory", join: { kind: "flag" }, authorization: { kind: "unconditional" },
});
const first = publish({ name: "first", predicate: guard, effect: raise });
const deps = [first] as const;
publish({ name: "second", dependencies: [...deps], effect: raise, requiresStable: true });
`, {
    extra: { "nested/barrel.ts": `export { defineOperation as operation } from ${JSON.stringify(framework)};` },
  });
  assert.equal(diagnostics.length, 0, messages(diagnostics));
});

test("does not mistake an unrelated API for a framework export", async () => {
  const diagnostics = await analyze(`
import { arbitraryPredicate } from ${JSON.stringify(framework)};
function defineOperation(arg: unknown) { return arg; }
defineOperation({ name: "unrelated", predicate: arbitraryPredicate("p", () => true), requiresStable: true });
`);
  assert.equal(diagnostics.length, 0, messages(diagnostics));
});

test("diagnoses a dependency cycle and unmodeled callbacks as unknown", async () => {
  const diagnostics = await analyze(`${imports}
declare function external(): void;
const left: ReturnType<typeof defineOperation> = defineOperation({
  name: "left", dependencies: [right], effect: raise,
});
const right: ReturnType<typeof defineOperation> = defineOperation({
  name: "right", dependencies: [left], effect: raise, run: () => external(), requiresStable: true,
});
`);
  const output = messages(diagnostics);
  assert.match(output, /error GAME1003: right -> left -> right: .*cycle/);
  assert.match(output, /error GAME1003: right: An opaque call/);
});

test("a dynamic ledger declaration cannot establish stability", async () => {
  const diagnostics = await analyze(`${imports}
declare const dynamicTarget: string;
const opaque = thresholdPredicate("opaque", { target: dynamicTarget, threshold: { kind: "flag" } });
defineOperation({ name: "use", effect: raise, predicate: opaque, requiresStable: true });
`);
  assert.match(messages(diagnostics), /error GAME1003: use -> opaque.*monotone threshold/);
});

test("disproved verification and solver timeout receive different diagnostic codes", async () => {
  const source = `${imports}
const x = { kind: "field", name: "x" } as const;
const zero = { kind: "int", value: 0n } as const;
const model = {
  fields: { x: "int" },
  invariant: { kind: "ge", left: x, right: zero },
  transitions: { violate: { assignments: { x: { kind: "int", value: -1n } } } },
} as const;
const verification = [{ model, property: "invariant-preservation", operation: "violate" }] as const;
defineOperation({ name: "violate", effect: raise, requiresStable: true, verification });
`;
  assert.match(messages(await analyze(source)), /error GAME1002: violate: .*Counterexample/);
  assert.match(messages(await analyze(source, { resourceLimit: 0 })), /error GAME1003: violate: .*resource limit is zero/);
});

test("uses ambient guards as implicit dependencies of conditional ledger effects", async () => {
  const diagnostics = await analyze(`${imports}
const owner = arbitraryPredicate("currentTerritoryOwner", () => true);
if (owner.test?.()) {
  defineOperation({ name: "capture", effect: raise, requiresStable: true });
}
const conditional = owner.test?.() ? raise : raise;
defineOperation({ name: "award", effect: conditional, requiresStable: true });
`);
  const output = messages(diagnostics);
  assert.match(output, /error GAME1001: capture -> currentTerritoryOwner/);
  assert.match(output, /error GAME1001: award -> currentTerritoryOwner/);
});

test("opaque operation specs cannot hide an explicit stability requirement", async () => {
  const diagnostics = await analyze(`${imports}
declare function getSpec(): { effect: typeof raise; name: string; requiresStable: true; };
defineOperation({ ...getSpec(), requiresStable: true });
`);
  assert.match(messages(diagnostics), /error GAME1003: defineOperation: The operation declaration cannot be resolved/);
});

test("a proven model property cannot make an arbitrary callback stable", async () => {
  const diagnostics = await analyze(`${imports}
defineOperation({
  name: "conditionallyRaise", effect: raise, run: () => ({}), requiresStable: true,
  verification: {
    model: {
      fields: { x: "int" }, invariant: { kind: "bool", value: true },
      transitions: { identity: { assignments: {} } },
    },
    property: "invariant-preservation", operation: "identity",
  },
});
`);
  assert.deepEqual(diagnostics.map(diagnostic => diagnostic.code), [1001], messages(diagnostics));
});

test("uses known spec spreads and rejects dependency arrays with writes", async () => {
  const diagnostics = await analyze(`${imports}
const owner = arbitraryPredicate("currentTerritoryOwner", () => true);
const dependencies = [];
const alias = dependencies;
alias.push(owner);
const base = { name: "capture", effect: raise, dependencies };
defineOperation({ ...base, requiresStable: true });
`);
  assert.match(messages(diagnostics), /error GAME1003: capture: The dependency list cannot be resolved/);
});

test("an operation spec write makes its initial literal insufficient", async () => {
  const diagnostics = await analyze(`${imports}
const spec = { name: "mutable", effect: raise, requiresStable: true };
Object.assign(spec, { run: () => true });
defineOperation(spec);
`);
  assert.match(messages(diagnostics), /error GAME1003: defineOperation: The operation declaration cannot be resolved/);
});

test("factory signatures identify mutable and destructured aliases conservatively", async () => {
  const diagnostics = await analyze(`${imports}
let alias = defineOperation;
alias({ name: "mutableFactoryAlias", effect: raise, requiresStable: true });
const { op } = { op: defineOperation };
op({ name: "destructuredFactoryAlias", effect: raise, requiresStable: true });
`);
  const output = messages(diagnostics);
  assert.match(output, /error GAME1003: mutableFactoryAlias: A callable typed as a framework factory/);
  assert.match(output, /error GAME1003: destructuredFactoryAlias: A callable typed as a framework factory/);
});

test("early exits and callback parameter defaults add control-flow dependencies", async () => {
  const diagnostics = await analyze(`${imports}
const owner = arbitraryPredicate("currentTerritoryOwner", () => true);
function guarded() {
  if (!owner.test?.()) return;
  return defineOperation({ name: "guarded", effect: raise, requiresStable: true });
}
const inner = defineOperation({ name: "inner", effect: raise, predicate: owner });
function fromDefault(capture = inner) { return; }
defineOperation({ name: "outer", effect: raise, run: fromDefault, requiresStable: true });
`);
  const output = messages(diagnostics);
  assert.match(output, /error GAME1001: guarded -> currentTerritoryOwner/);
  assert.match(output, /error GAME1001: outer -> inner -> currentTerritoryOwner/);
});

test("data passed through an opaque helper cannot supply stability evidence", async () => {
  const diagnostics = await analyze(`${imports}
declare function mutate(value: object): void;
const spec = { name: "escape", effect: raise, requiresStable: true };
mutate({ spec });
defineOperation(spec);
`);
  assert.match(messages(diagnostics), /error GAME1003: defineOperation: The operation declaration cannot be resolved/);
});

test("stable submission cannot be gated by a retractable predicate", async () => {
  const diagnostics = await analyze(`${imports}
declare const replica: Parameters<typeof submitStable>[0];
const owner = arbitraryPredicate("currentTerritoryOwner", () => true);
const unlock = defineOperation({ name: "unlockFactory", effect: raise });
const submit = submitStable;
if (owner.test?.()) {
  submit(replica, unlock, {}, 0);
}
`);
  const diagnostic = diagnostics.find(item =>
    /submitStable\(unlockFactory\) -> currentTerritoryOwner.*concurrent operation/.test(String(item.messageText)));
  assert.ok(diagnostic, messages(diagnostics));
  assert.equal(diagnostic.category, ts.DiagnosticCategory.Error);
  const position = diagnostic.file.getLineAndCharacterOfPosition(diagnostic.start);
  assert.match(diagnostic.file.text.split("\n")[position.line], /submit\(replica, unlock/);
});

test("stable submission in an opaque invocation context requires proof", async () => {
  const diagnostics = await analyze(`${imports}
declare const replica: Parameters<typeof submitStable>[0];
const unlock = defineOperation({ name: "unlockFactory", effect: raise });
function submit() {
  submitStable(replica, unlock, {}, 0);
}
const owner = arbitraryPredicate("currentTerritoryOwner", () => true);
if (owner.test?.()) submit();
`);
  assert.match(messages(diagnostics), /error GAME1003: submitStable\(unlockFactory\): .*calling context/);
});

test("unconditional direct stable submission accepts dynamic replayable payload", async () => {
  const diagnostics = await analyze(`${imports}
declare const replica: Parameters<typeof submitStable>[0];
declare const payload: { count: number };
declare const now: number;
const unlock = defineOperation({ name: "unlockFactory", effect: raise });
submitStable(replica, unlock, payload, now);
`);
  assert.equal(diagnostics.length, 0, messages(diagnostics));
});
