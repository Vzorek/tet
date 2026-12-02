import assert from "node:assert/strict";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { compileProject, type CompileResult } from "../analysis/codegen.js";
import { buildNativeGame } from "../analysis/native-game.js";
import { formatDiagnostic } from "../analysis/project.js";

const framework = fileURLToPath(new URL("../../semantics.js", import.meta.url));
const runtime = fileURLToPath(new URL("../../replication/index.js", import.meta.url));
const authoring = fileURLToPath(new URL("../../native/authoring.js", import.meta.url));
const imports = `
import { arbitraryPredicate, defineOperation, ledgerEffect, submitStable } from ${JSON.stringify(framework)};
const raise = ledgerEffect("raise", {
  target: "factory", join: { kind: "flag" }, authorization: { kind: "unconditional" },
});
const owner = arbitraryPredicate("currentTerritoryOwner", () => true);
`;

async function project<T>(source: string, build: (project: string, output: string) => Promise<T>): Promise<T> {
  const directory = await mkdtemp(join(tmpdir(), "tet-review-proof-"));
  try {
    await writeFile(join(directory, "package.json"), '{"type":"module"}');
    await writeFile(join(directory, "tsconfig.json"), JSON.stringify({
      compilerOptions: { strict: true, target: "ES2022", module: "NodeNext", skipLibCheck: true, typeRoots: [fileURLToPath(new URL("../../node_modules/@types", import.meta.url))] },
      files: ["game.ts"],
    }));
    await writeFile(join(directory, "game.ts"), source);
    return await build(directory, join(directory, "generated"));
  } finally {
    await rm(directory, { recursive: true, force: true });
  }
}

function compile(source: string): Promise<CompileResult> {
  return project(imports + source, compileProject);
}

function diagnostics(result: Pick<CompileResult, "diagnostics">): string {
  return result.diagnostics.map(item => formatDiagnostic(item)).join("");
}

test("an indirect stable submission fails compilation when its factory cannot be resolved", async () => {
  const result = await compile(`
const operation = defineOperation({ name: "capture", predicate: owner, effect: raise });
declare const replica: Parameters<typeof submitStable>[0];
const submit = submitStable as (...args: unknown[]) => unknown;
submit.call(undefined, replica, operation, {}, 1);
`);
  assert.match(diagnostics(result), /error GAME100[13]/);
  assert.deepEqual(result.files, []);
});

test("conditional eligibility tracks the declaration behind a scalar alias", async () => {
  const result = await compile(`
const eligible = owner.test?.();
const use = eligible ? raise : raise;
defineOperation({ name: "use", effect: use, requiresStable: true });
`);
  assert.match(diagnostics(result), /error GAME1001: use -> currentTerritoryOwner/);
  assert.deepEqual(result.files, []);
});

test("an assertion does not make a property access refer to the template object's value", async () => {
  const result = await compile(`
const template = { effect: raise };
const data = {};
const values = data as typeof template;
defineOperation({ name: "use", effect: values.effect, requiresStable: true });
`);
  assert.match(diagnostics(result), /error GAME1003/);
  assert.deepEqual(result.files, []);
});

test("an input to stable submission cannot conceal a dependency in a scalar alias", async () => {
  const result = await compile(`
const operation = defineOperation({ name: "award", effect: raise });
declare const replica: Parameters<typeof submitStable>[0];
const eligible = owner.test?.() ?? false;
const payload = { eligible };
submitStable(replica, operation, payload, 1);
`);
  assert.match(diagnostics(result), /error GAME1001: submitStable\(award\) -> currentTerritoryOwner/);
  assert.deepEqual(result.files, []);
});

test("an unstable conditional effect embargoes the same descriptor from the compiled catalog", async () => {
  const result = await compile(`
import { BayouReplica } from ${JSON.stringify(runtime)};
defineOperation({ name: "unconditional", effect: raise });
const selected = owner.test?.() ? raise : raise;
defineOperation({ name: "conditional", effect: selected });
new BayouReplica(
  { epoch: "test", authority: "a", members: ["a"], stableTargets: { factory: "flag" } },
  "a",
  { initial: 0, apply: (state: number) => state },
);
`);
  assert.match(diagnostics(result), /warning GAME1001: conditional -> currentTerritoryOwner/);
  assert.ok(result.files.length);
  assert.equal(result.catalog, undefined);
});

test("native stable action resolution cannot borrow a value from a type assertion", async () => {
  const result = await project(`
import { DeviceClass, local, object, type StableAction } from ${JSON.stringify(authoring)};
const device = new DeviceClass("device", { state: object({ unlocked: local.Flag() }) });
const expected = { action: device.state.unlocked.raise() };
const empty = {};
const forged = empty as typeof expected;
const action: StableAction = forged.action;
device.registerEvent("unlock", action);
export default device;
`, buildNativeGame);
  assert.match(diagnostics(result), /error GAME1003/);
  assert.deepEqual(result.files, []);
});

test("the first match in a switch can gate a later stable declaration", async () => {
  const result = await compile(`
switch (true as boolean) {
  case owner.test?.():
    break;
  case true:
    defineOperation({ name: "capture", effect: raise, requiresStable: true });
    break;
}
`);
  assert.match(diagnostics(result), /error GAME1001: capture -> currentTerritoryOwner/);
  assert.deepEqual(result.files, []);
});

test("computed literal members on actual immutable objects remain resolvable", async () => {
  const result = await compile(`
const key = "effect";
const values = { [key]: raise };
defineOperation({ name: "use", effect: values[key], requiresStable: true });
`);
  assert.equal(diagnostics(result), "");
  assert.ok(result.files.length);
});

test("the compiler cannot attach an optimization catalog to a counterfeit constructor", async () => {
  const result = await compile(`
import * as runtime from ${JSON.stringify(runtime)};
defineOperation({ name: "unconditional", effect: raise });
const fake = {
  BayouReplica: class {
    constructor(...args: unknown[]) {}
  },
} as unknown as typeof runtime;
new fake.BayouReplica(
  { epoch: "test", authority: "a", members: ["a"], stableTargets: { factory: "flag" } },
  "a",
  { initial: 0, apply: (state: number) => state },
);
`);
  assert.equal(diagnostics(result), "");
  assert.ok(result.files.length);
  assert.equal(result.catalog, undefined);
});

test("selection of the submitting replica carries the influencing predicate", async () => {
  const result = await compile(`
const operation = defineOperation({ name: "award", effect: raise });
declare const left: Parameters<typeof submitStable>[0];
declare const right: Parameters<typeof submitStable>[0];
const chosenReplica = owner.test?.() ? left : right;
submitStable(chosenReplica, operation, {}, 1);
`);
  assert.match(diagnostics(result), /error GAME1001: submitStable\(award\) -> currentTerritoryOwner/);
  assert.deepEqual(result.files, []);
});

test("native code generation requires the actual framework game factory", async () => {
  const result = await project(`
import * as authoring from ${JSON.stringify(authoring)};
declare function opaqueFactory(): typeof authoring;
const counterfeit = opaqueFactory();
export default counterfeit.defineGame({
  fields: {},
  targets: { unlocked: "flag" },
  predicates: {},
  operations: { unlock: { contribution: { target: "unlocked", value: 1 }, requiresStable: true } },
});
`, buildNativeGame);
  assert.match(diagnostics(result), /error GAME1003/);
  assert.deepEqual(result.files, []);
});
