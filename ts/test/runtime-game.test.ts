import assert from "node:assert/strict";
import { mkdtemp, readFile, readdir, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { test } from "node:test";
import { runInNewContext } from "node:vm";
import { buildNativeGame } from "../analysis/native-game.js";
import { runtimeGameSource } from "../analysis/runtime-game.js";
import type { NativeGame } from "../analysis/native-model.js";

const model: NativeGame = {
  fields: [{ name: "health", value: 100 }, { name: "damage", value: 5 }],
  targets: [],
  predicates: [{ name: "alive", source: "field", code: 1, value: 1 }],
  operations: [{ name: "hit", predicate: 1,
    apply: [{ kind: "subtract", code: 1, value: 0, valueField: 2 }],
    reconcile: [{ kind: "set", code: 1, value: 0 }],
  }],
};

test("runtime output contains executable guards/actions with no rule tables", () => {
  let handler: (code: number, phase: number) => boolean = () => { throw Error("not installed"); };
  const state = [100, 5];
  const native = {
    configure() {}, field() {}, event() {},
    install(callback: typeof handler) { handler = callback; },
    read(index: number) { return state[index]; },
    subtract(index: number, value: number) { state[index] -= value; },
    set(index: number, value: number) { state[index] = value; },
  };
  const code = runtimeGameSource(model);
  assert.doesNotMatch(code, /operations:|predicates:|apply:|reconcile:/);
  runInNewContext(code, { __mjaculusModules: { "tet-bayou": native } });
  assert.equal(handler(1, 0), true);
  assert.equal(handler(1, 1), true);
  assert.deepEqual(state, [95, 5]);
  handler(1, 2);
  assert.equal(handler(1, 0), false);
  assert.equal(handler(2, 0), false);
});

test("field definitions carry the declared scope, local when none is declared, then a width and an offset", () => {
  const fields: unknown[][] = [];
  const targets: unknown[][] = [];
  const native = {
    configure() {}, event() {}, install() {},
    field(data: unknown[]) { fields.push(data); },
    target(data: unknown[]) { targets.push(data); },
  };
  const scoped: NativeGame = {
    ...model,
    fields: [{ name: "health", value: 100 }, { name: "damage", value: 5, scope: "neighborhood" }],
    targets: [{ name: "score", kind: "counter", scope: "global" }, { name: "alarm", kind: "flag", scope: "environment" }],
  };
  runInNewContext(runtimeGameSource(scoped), { __mjaculusModules: { "tet-bayou": native } });
  assert.deepEqual(fields.map(data => [...data.slice(9)]), [[1, 4, 0], [2, 4, 4]], "no range: a u32 each");
  assert.deepEqual(targets.map(data => [...data.slice(9)]), [[3, 0, 0], [4, 0, 0]], "a full root keeps them in its ledger");
});

test("runtime build uses existing analysis and emits no game-specific C++", async () => {
  const output = await mkdtemp(join(tmpdir(), "tet-runtime-build-"));
  try {
    const project = fileURLToPath(new URL("../../native/partitioned-combat/tsconfig.json", import.meta.url));
    const result = await buildNativeGame(project, output, { backend: "runtime" });
    assert.deepEqual(await readdir(output), ["game.js", "package.bin"]);
    assert.equal(result.files.length, 2);
    const code = await readFile(result.files[0], "utf8");
    assert.match(code, /n\.subtract\(1, 100\)/);
    assert.match(code, /return n\.read\(0\) >= 1/);
    assert.ok(result.diagnostics.some(d => d.code === 1001));
  } finally {
    await rm(output, { recursive: true, force: true });
  }
});

test("device adapter changes to module properties cannot alter generated replay bindings", () => {
  let handler: (code: number, phase: number) => boolean = () => false;
  const state = [100, 5];
  const native = {
    configure() {}, field() {}, event() {},
    install(callback: typeof handler) { handler = callback; },
    read(index: number) { return state[index]; },
    subtract(index: number, value: number) { state[index] -= value; },
    set(index: number, value: number) { state[index] = value; },
  };
  runInNewContext(runtimeGameSource(model), { __mjaculusModules: { "tet-bayou": native } });
  native.read = () => 0;
  native.subtract = () => { throw Error("device adapter replaced export"); };
  assert.equal(handler(1, 0), true);
  handler(1, 1);
  assert.equal(state[0], 95);
});

test("SMT guard elision changes executable runtime JS; unknown keeps the guard", async () => {
  const output = await mkdtemp(join(tmpdir(), "tet-runtime-proof-"));
  const project = fileURLToPath(new URL("../../native/scoped-setup/tsconfig.json", import.meta.url));
  try {
    const proven = await buildNativeGame(project, join(output, "proven"), { backend: "runtime", timeoutMs: 2000 });
    const unknown = await buildNativeGame(project, join(output, "unknown"), { backend: "runtime", timeoutMs: 0 });
    assert.equal(proven.verification?.find(p => p.operation === "storm")?.predicateElided, true);
    assert.equal(unknown.verification?.find(p => p.operation === "storm")?.predicateElided, false);
    const optimized = await readFile(join(output, "proven", "class-2.js"), "utf8");
    const conservative = await readFile(join(output, "unknown", "class-2.js"), "utf8");
    assert.doesNotMatch(optimized, /return n\.read\(\d+\) >= 0/);
    assert.match(conservative, /return n\.read\(\d+\) >= 0/);
  } finally {
    await rm(output, { recursive: true, force: true });
  }
});
