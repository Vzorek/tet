import assert from "node:assert/strict";
import { mkdir, mkdtemp, readFile, readdir, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";
import { buildNativeGame, type NativeBuildOptions, type NativeBuildResult } from "../analysis/native-game.js";
import { formatDiagnostic } from "../analysis/project.js";

const authoring = fileURLToPath(new URL("../../native/authoring.js", import.meta.url));
const use = `import { defineGame as define, definePackage, DeviceClass, object, local, global, random, sequence } from ${JSON.stringify(authoring)};\n`;
const params = `
  fields: { resources: 1, applied: 0 },
  targets: { visits: "counter", factory: "flag" },
  predicates: {
    stock: { source: "field", name: "resources", atLeast: 1 },
    visited: { source: "target", name: "visits", atLeast: 1 },
  },
`;
const proof = `verification: {
  model: { fields: { value: "int" }, transitions: { identity: { assignments: {} } } },
  property: "invariant-preservation", operation: "identity",
},`;

async function scenario(run: (build: (source: string, options?: NativeBuildOptions) => Promise<{
  result: NativeBuildResult; generated: string;
}>) => Promise<void>): Promise<void> {
  const temp = await mkdtemp(join(tmpdir(), "tet-native-game-"));
  try {
    await writeFile(join(temp, "package.json"), '{"type":"module"}');
    const config = join(temp, "tsconfig.json");
    await writeFile(config, JSON.stringify({
      compilerOptions: { strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true },
      include: ["game.ts"],
    }));
    let serial = 0;
    await run(async (source, options) => {
      await writeFile(join(temp, "game.ts"), use + source);
      const generated = join(temp, `generated-${++serial}`);
      await mkdir(generated);
      const result = await buildNativeGame(config, generated, options);
      return { result, generated };
    });
  } finally {
    await rm(temp, { recursive: true, force: true });
  }
}

function diagnostics(result: NativeBuildResult): string {
  return result.diagnostics.map(item => formatDiagnostic(item)).join("");
}

test("lowers TypeScript names to matching deterministic native and registration codes", async () => {
  await scenario(async build => {
    const spend = `spend: {
      predicate: "stock", apply: [{ field: "resources", kind: "subtract", value: 1 }],
    }`;
    const unlock = `unlock: {
      predicate: "visited", contribution: { target: "factory", value: 1 },
      requiresStable: true, ${proof}
    }`;
    const first = await build(`export default define({ ${params} operations: { ${unlock}, ${spend} } });`);
    const second = await build(`export default define({ ${params} operations: { ${spend}, ${unlock} } });`);
    assert.equal(first.result.files.length, 2, diagnostics(first.result));
    assert.equal(second.result.files.length, 2, diagnostics(second.result));
    const header = await readFile(join(first.generated, "game.hpp"), "utf8");
    assert.equal(header, await readFile(join(second.generated, "game.hpp"), "utf8"));
    assert.match(header, /operation_spend = 1u/);
    assert.match(header, /operation_unlock = 2u/);
    assert.doesNotMatch(header, /owner_scoped/);
    assert.match(header, /\.authorization = Authorization::Stable, \.target = 0u, \.value = 1u, \.threshold = 1u, \.threshold_value = 1u/);
    assert.match(diagnostics(first.result), /warning GAME1001: spend -> stock/);
    const script = await readFile(join(first.generated, "game.js"), "utf8");
    assert.equal(script, await readFile(join(second.generated, "game.js"), "utf8"));
    assert.doesNotMatch(script, /\b(spend|unlock|factory|stock|resources|visits|defineGame|BayouReplica)\b/);
    const { default: numeric } = await import(pathToFileURL(join(first.generated, "game.js")).href);
    assert.deepEqual(numeric.operations, [[1, 1, [[2, 2, 1]], [], []], [2, 2, [], [], [1, 1]]]);
  });
});

test("compiles the partitioned combat game with lethal reconciliation and mutable guards", async () => {
  const project = fileURLToPath(new URL("../../native/partitioned-combat/tsconfig.json", import.meta.url));
  const generated = await mkdtemp(join(tmpdir(), "tet-native-combat-"));
  try {
    const result = await buildNativeGame(project, generated);
    const reports = diagnostics(result);
    assert.equal(result.files.length, 2, reports);
    assert.match(reports, /warning GAME1001: killA -> bAlive/);
    assert.match(reports, /warning GAME1001: killB -> aAlive/);
    assert.doesNotMatch(reports, /error GAME/);

    const header = await readFile(join(generated, "game.hpp"), "utf8");
    assert.match(header, /operation_environmentA = 1u/);
    assert.match(header, /operation_killA = 2u/);
    assert.match(header, /operation_killB = 3u/);
    assert.match(header, /predicate_2\{\{\s+\{\.field = 1u, \.comparison = Compare::GreaterEqual, \.value = 1u\},/);
    assert.match(header, /predicate_3\{\{\s+\{\.field = 0u, \.comparison = Compare::GreaterEqual, \.value = 1u\},/);
    assert.match(header, /apply_3\{\{\s+\{\.field = 1u, \.update = Update::Subtract, \.value = 100u\},/);
    assert.match(header, /reconcile_3\{\{\s+\{\.field = 1u, \.update = Update::Subtract, \.value = 100u\},\s+\{\.field = 2u, \.update = Update::Add, \.value = 1u\},/);
    assert.doesNotMatch(header, /Authorization::(Stable|Unconditional)/);

    const script = await readFile(join(generated, "game.js"), "utf8");
    assert.doesNotMatch(script, /\b(environmentA|killA|killB|aAlive|bAlive|aHealth|bHealth|reconciledKills)\b/);
    const { default: numeric } = await import(pathToFileURL(join(generated, "game.js")).href);
    assert.deepEqual(numeric, {
      fields: [100, 100, 0],
      targets: [],
      predicates: [[1, 1, 1], [1, 2, 1]],
      operations: [
        [1, 0, [[1, 2, 100]], [[1, 2, 100]], []],
        [2, 2, [[1, 2, 100]], [[1, 2, 100], [3, 1, 1]], []],
        [3, 1, [[2, 2, 100]], [[2, 2, 100], [3, 1, 1]], []],
      ],
    });
  } finally {
    await rm(generated, { recursive: true, force: true });
  }
});

test("rejects dynamic or duplicate native definitions without writing output", async () => {
  await scenario(async build => {
    const dynamic = await build(`
      declare function executeGameCode(): number;
      const resources = executeGameCode();
      export default define({ fields: { resources }, targets: {}, predicates: {}, operations: {} });
    `);
    assert.match(diagnostics(dynamic.result), /game\.ts\(.*error GAME1003: .*must be literal data/);
    assert.deepEqual(await readdir(dynamic.generated), []);

    const duplicates = await build(`
      const shared = { duplicate: { apply: [] } };
      export default define({ fields: {}, targets: {}, predicates: {}, operations: { ...shared, duplicate: {} } });
    `);
    assert.match(diagnostics(duplicates.result), /error GAME1003: The operation table .* distinct keys/);
    assert.deepEqual(await readdir(duplicates.generated), []);
  });
});

test("does not grant permanent authorization to mutable guards or unknown proofs", async () => {
  await scenario(async build => {
    const output = await build(`export default define({ ${params} operations: {
      bad: { predicate: "stock", contribution: { target: "factory", value: 1 }, requiresStable: true },
      timedOut: { contribution: { target: "visits", value: 1 }, requiresStable: true, ${proof} },
    } });`, { timeoutMs: 0 });
    assert.match(diagnostics(output.result), /error GAME1001: bad -> stock/);
    assert.match(diagnostics(output.result), /error GAME1003: timedOut: .*zero/);
    assert.deepEqual(await readdir(output.generated), []);
  });
});

const disproven = `verification: {
  model: {
    fields: { value: "int" },
    transitions: { update: { assignments: { value: { kind: "int", value: -1 } } } },
  },
  property: "invariant-preservation", operation: "update",
},`;

test("a disproven model blocks permanent tables while an ordinary operation stays replayable", async () => {
  await scenario(async build => {
    const permanent = await build(`export default define({ ${params} operations: {
      visit: { contribution: { target: "visits", value: 1 }, ${disproven} },
    } });`);
    assert.match(diagnostics(permanent.result), /error GAME1002: visit: .*supplied model.*Counterexample/);
    assert.deepEqual(await readdir(permanent.generated), []);

    const ordinary = await build(`export default define({ ${params} operations: {
      spend: { apply: [{ field: "resources", kind: "subtract", value: 1 }], ${disproven} },
    } });`);
    assert.match(diagnostics(ordinary.result), /warning GAME1002: spend: .*supplied model.*Counterexample/);
    const header = await readFile(join(ordinary.generated, "game.hpp"), "utf8");
    assert.doesNotMatch(header, /Authorization::(Stable|Unconditional)/);
    const { default: numeric } = await import(pathToFileURL(join(ordinary.generated, "game.js")).href);
    assert.deepEqual(numeric.operations, [[1, 0, [[2, 2, 1]], [], []]]);
  });
});

const randomClass = (captures: string, value = "rolls.damage", registration = "rolls", extra = "") => `
  const schema = object({ health: local.number({ min: 0, max: 100 }, 100), gold: local.number(0) });
  const player = new DeviceClass("player", schema);
  const rolls = random.capture(${captures});
  ${extra}
  const hit = sequence(player.state.health.subtractClamped(${value}), player.state.gold.add(rolls.loot.at(0)));
  player.registerEvent("hit", ${registration}, player.state.health.atLeast(1), hit, hit);
  export default definePackage({ root: "full", remoteReconciliation: "always", classes: [player] });
`;
const randomMap = '{ damage: random.u32(5, 20), loot: random.list(3, random.u32(1, 10)) }';

test("device event captures lower to numeric operands, independent of map property order", async () => {
  await scenario(async build => {
    const first = await build(randomClass(randomMap));
    const reordered = await build(randomClass('{ loot: random.list(3, random.u32(1, 10)), damage: random.u32(5, 20) }'));
    assert.equal(first.result.files.length, 2, diagnostics(first.result));
    assert.equal(reordered.result.files.length, 2, diagnostics(reordered.result));
    const header = await readFile(join(first.generated, "game.hpp"), "utf8");
    assert.equal(header, await readFile(join(reordered.generated, "game.hpp"), "utf8"));
    assert.match(header, /RandomCapture, 2/);
    assert.match(header, /\.update = Update::SubtractClamped, \.value = 0u, \.capture = 1u, \.element = 0u/);
    assert.match(diagnostics(first.result), /warning GAME100[13]/);
    const script = await readFile(join(first.generated, "game.js"), "utf8");
    assert.equal(script, await readFile(join(reordered.generated, "game.js"), "utf8"));
    assert.doesNotMatch(script, /\b(damage|loot|health|gold|random|capture|player)\b/);
    const { default: data } = await import(pathToFileURL(join(first.generated, "game.js")).href);
    assert.deepEqual(data.fields, [0, 100]);
    assert.deepEqual(data.bounds, [[0, 0xffffffff], [0, 100]]);
    assert.deepEqual(data.operations[0][2], [[2, 3, 0, 1, 0], [1, 1, 0, 2, 0]]);
    assert.deepEqual(data.operations[0][3], data.operations[0][2]);
    assert.deepEqual(data.operations[0][5], [[1, 5, 20, 1], [2, 1, 10, 3]]);
    assert.equal(data.operations[0][6], 1, "local admission checks dependency before logging");
  });
});

test("addClamped lowers to the reference backend's AddClamped update, numeric code 5", async () => {
  await scenario(async build => {
    const { result, generated } = await build(`
  const player = new DeviceClass("player", object({ health: local.number({ min: 0, max: 100 }, 50) }));
  player.registerEvent("heal", player.state.health.atLeast(1), player.state.health.addClamped(30),
    player.state.health.addClamped(30));
  export default definePackage({ root: "full", remoteReconciliation: "always", classes: [player] });`);
    assert.equal(result.files.length, 2, diagnostics(result));
    const header = await readFile(join(generated, "game.hpp"), "utf8");
    assert.match(header, /\.update = Update::AddClamped, \.value = 30u/);
    const { default: data } = await import(pathToFileURL(join(generated, "game.js")).href);
    assert.deepEqual(data.operations[0][2], [[1, 5, 30]]);
    assert.deepEqual(data.operations[0][3], [[1, 5, 30]]);
  });
});

test("capture validation rejects unbound, dynamic, duplicate and oversized draws without output", async () => {
  await scenario(async build => {
    const invalid = [
      randomClass('{ damage: random.u32(20, 5), loot: random.list(3, random.u32(1, 10)) }'),
      randomClass('{ damage: random.u32(0, 4294967296), loot: random.list(3, random.u32(1, 10)) }'),
      randomClass('{ damage: random.u32(5, 20), loot: random.list(64, random.u32(1, 10)) }'),
      randomClass('{ damage: random.u32(5, 20), loot: random.list(0, random.u32(1, 10)) }'),
      randomClass(randomMap, 'rolls.loot.at(3)'),
      randomClass(randomMap, 'rolls.loot.at(-1)'),
      randomClass(randomMap, 'rolls.loot.at(Math.random())'),
      randomClass('{ ...{ damage: random.u32(1, 2) }, damage: random.u32(5, 20), loot: random.list(3, random.u32(1, 10)) }'),
      randomClass(randomMap, 'foreign.damage', 'rolls', `const foreign = random.capture(${randomMap});`),
      randomClass(randomMap, 'rolls.damage', 'foreign', `const foreign = random.capture(${randomMap});`),
      randomClass(randomMap, '(Math.random() as unknown as typeof rolls.damage)'),
      randomClass(randomMap, 'rolls.damage', 'rolls', 'declare function mutate(value: unknown): void; mutate(rolls);'),
    ];
    for (const source of invalid) {
      const output = await build(source);
      assert.equal(output.result.files.length, 0, source + "\n" + diagnostics(output.result));
      assert.ok(output.result.diagnostics.some(d => d.category === 1), diagnostics(output.result));
      assert.deepEqual(await readdir(output.generated), []);
    }
  });
});

test("device class rejects forged stable actions and dynamic registrations", async () => {
  await scenario(async build => {
    for (const source of [
      `const p = new DeviceClass("p", object({health: local.number(100)}));
       p.registerEvent("bad", p.state.health.subtract(1) as import(${JSON.stringify(authoring)}).StableAction);
       export default definePackage({ root: "full", remoteReconciliation: "always", classes: [p] });`,
      `const p = new DeviceClass("p", object({flag: global.Flag()}));
       if (true) p.registerEvent("bad", p.state.flag.raise()); export default definePackage({ root: "full", remoteReconciliation: "always", classes: [p] });`,
      `const p = new DeviceClass("p", object({flag: global.Flag()}));
       p.registerEvent("bad", p.state.flag.raise()); p.registerEvent("bad", p.state.flag.raise()); export default definePackage({ root: "full", remoteReconciliation: "always", classes: [p] });`,
    ]) {
      const output = await build(source);
      assert.equal(output.result.files.length, 0, diagnostics(output.result));
      assert.deepEqual(await readdir(output.generated), []);
    }
    const stable = await build(`const p = new DeviceClass("p", object({visits: global.GCounter()}));
      p.registerEvent("visit", p.state.visits.add(1)); export default definePackage({ root: "full", remoteReconciliation: "always", classes: [p] });`);
    assert.equal(stable.result.files.length, 2, diagnostics(stable.result));
    assert.match(await readFile(join(stable.generated, "game.hpp"), "utf8"), /Authorization::Unconditional/);
  });
});


test("capture constants stay distinct for underscore-containing event and capture names", async () => {
  await scenario(async build => {
    const output = await build(`
      const p = new DeviceClass("p", object({ value: local.number() }));
      const x = random.capture({ c: random.u32(0, 0xffffffff) });
      const y = random.capture({ b_c: random.u32(0, 0xffffffff) });
      p.registerEvent("a_b", x, p.state.value.atLeast(0), p.state.value.add(x.c), sequence());
      p.registerEvent("a", y, p.state.value.atLeast(0), p.state.value.add(y.b_c), sequence());
      p.registerEvent("a_", p.state.value.atLeast(0), sequence(), sequence());
      export default definePackage({ root: "full", remoteReconciliation: "always", classes: [p] });
    `);
    assert.equal(output.result.files.length, 2, diagnostics(output.result));
    const header = await readFile(join(output.generated, "game.hpp"), "utf8");
    assert.match(header, /namespace captures_a_b \{/);
    assert.match(header, /namespace captures_a \{/);
    assert.doesNotMatch(header, /__/);
  });
});
