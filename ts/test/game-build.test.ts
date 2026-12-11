import assert from "node:assert/strict";
import { mkdir, mkdtemp, readFile, readdir, rm, writeFile } from "node:fs/promises";
import { createHash } from "node:crypto";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { buildGame, type BuildResult } from "../analysis/game-build.js";
import type { BuildOptions } from "../analysis/game-compiler.js";
import { formatDiagnostic } from "../analysis/project.js";

const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));
const use = `import { defineGame as define, definePackage, deviceClass, random, runtime, sequence, setup, Flag, GCounter, number } from ${JSON.stringify(authoring)};\n`;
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

async function scenario(run: (build: (source: string, options?: BuildOptions) => Promise<{
  result: BuildResult; generated: string;
}>) => Promise<void>): Promise<void> {
  const temp = await mkdtemp(join(tmpdir(), "tet-game-build-"));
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
      const result = await buildGame(config, generated, options);
      return { result, generated };
    });
  } finally {
    await rm(temp, { recursive: true, force: true });
  }
}

function diagnostics(result: BuildResult): string {
  return result.diagnostics.map(item => formatDiagnostic(item)).join("");
}

test("builds a defineGame game deterministically, whatever the order of its operations", async () => {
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
    assert.match(diagnostics(first.result), /warning GAME1001: spend -> stock/);
    for (const file of ["game.js", "package.bin"]) {
      assert.deepEqual(await readFile(join(first.generated, file)), await readFile(join(second.generated, file)), file);
    }
  });
});

test("builds the partitioned combat game with lethal reconciliation and mutable guards", async () => {
  const project = fileURLToPath(new URL("../../games/partitioned-combat/tsconfig.json", import.meta.url));
  const generated = await mkdtemp(join(tmpdir(), "tet-combat-"));
  try {
    const result = await buildGame(project, generated);
    const reports = diagnostics(result);
    assert.equal(result.files.length, 2, reports);
    assert.match(reports, /warning GAME1001: killA -> bAlive/);
    assert.match(reports, /warning GAME1001: killB -> aAlive/);
    assert.doesNotMatch(reports, /error GAME/);
  } finally {
    await rm(generated, { recursive: true, force: true });
  }
});

test("rejects definitions that do not run or give no literal data, without writing output", async () => {
  await scenario(async build => {
    const dynamic = await build(`
      declare function executeGameCode(): number;
      const resources = executeGameCode();
      export default define({ fields: { resources }, targets: {}, predicates: {}, operations: {} });
    `);
    // The build runs the definition, and a declared function that does not exist fails it where it is called.
    assert.match(diagnostics(dynamic.result), /game\.ts\(4,25\): error GAME1003: Running the game definition failed: executeGameCode is not defined/);
    assert.deepEqual(await readdir(dynamic.generated), []);

    const opaque = await build(`
      const resources = new Map() as unknown as number;
      export default define({ fields: { resources }, targets: {}, predicates: {}, operations: {} });
    `);
    assert.match(diagnostics(opaque.result), /game\.ts\(.*error GAME1003: .*must be literal data/);
    assert.deepEqual(await readdir(opaque.generated), []);
  });
});

test("does not grant permanent authorization to mutable guards or unknown proofs", async () => {
  await scenario(async build => {
    const output = await build(`export default define({ ${params} operations: {
      bad: { predicate: "stock", contribution: { target: "factory", value: 1 }, requiresStable: true },
      timedOut: { contribution: { target: "visits", value: 1 }, requiresStable: true, ${proof} },
    } });`, { resourceLimit: 0 });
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

test("a disproven model blocks a permanent operation while an ordinary one still builds", async () => {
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
    assert.equal(ordinary.result.files.length, 2, diagnostics(ordinary.result));
  });
});

const randomClass = (captures: string, value = "rolls.damage", extra = "") => `
  const schema = { local: { health: number({ min: 0, max: 100 }, 100), gold: number(0) } };
  const player = deviceClass({ name: "player", state: schema });
  const rolls = random.capture(${captures});
  ${extra}
  const hit = sequence(player.state.local.health.subtractClamped(${value}), player.state.local.gold.add(rolls.loot.at(0)));
  player.on("hit", hit).precondition(player.state.local.health.atLeast(1), hit);
  export default definePackage({ root: "full", remoteReconciliation: "always", classes: [player] });
`;
const randomMap = '{ damage: random.u32(5, 20), loot: random.list(3, random.u32(1, 10)) }';

test("device event captures build the same, independent of map property order", async () => {
  await scenario(async build => {
    const first = await build(randomClass(randomMap));
    const reordered = await build(randomClass('{ loot: random.list(3, random.u32(1, 10)), damage: random.u32(5, 20) }'));
    assert.equal(first.result.files.length, 2, diagnostics(first.result));
    assert.equal(reordered.result.files.length, 2, diagnostics(reordered.result));
    assert.match(diagnostics(first.result), /warning GAME100[13]/);
    // Both captures are drawn at random: their last argument says no payload word records them.
    const logic = await readFile(join(first.generated, "class-1.js"), "utf8");
    assert.match(logic, /captureDefinition\(1, \d+, 5, 20, 1, 0\)/);
    assert.match(logic, /captureDefinition\(1, \d+, 1, 10, 3, 0\)/);
    for (const file of ["class-1.js", "package.bin"]) {
      assert.deepEqual(await readFile(join(first.generated, file)), await readFile(join(reordered.generated, file)), file);
    }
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
      randomClass(randomMap, 'foreign.damage', `const foreign = random.capture(${randomMap});`),
      randomClass(randomMap, '(Math.random() as unknown as typeof rolls.damage)'),
      randomClass(randomMap, 'rolls.damage', 'declare function mutate(value: unknown): void; mutate(rolls);'),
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
      `const p = deviceClass({ name: "p", state: { local: {health: number(100)} } });
       p.on("bad", p.state.local.health.subtract(1) as import(${JSON.stringify(authoring)}).StableAction);
       export default definePackage({ root: "full", remoteReconciliation: "always", classes: [p] });`,
      `const p = deviceClass({ name: "p", state: { global: {flag: Flag()} } });
       p.on("bad", p.state.global.flag.raise()); p.on("bad", p.state.global.flag.raise()); export default definePackage({ root: "full", remoteReconciliation: "always", classes: [p] });`,
    ]) {
      const output = await build(source);
      assert.equal(output.result.files.length, 0, diagnostics(output.result));
      assert.deepEqual(await readdir(output.generated), []);
    }
    const stable = await build(`const p = deviceClass({ name: "p", state: { global: {visits: GCounter()} } });
      p.on("visit", p.state.global.visits.add(1)); export default definePackage({ root: "full", remoteReconciliation: "always", classes: [p] });`);
    assert.equal(stable.result.files.length, 2, diagnostics(stable.result));
  });
});


test("the build writes the admin's names table beside the package, naming that package by its SHA-256", async () => {
  await scenario(async build => {
    const { result, generated } = await build(`
      export const boss = deviceClass({ name: "boss", singleton: true, state: {} });
      export const pack = deviceClass({ name: "pack", params: {
        capacity: setup.number({ min: 0, max: 100 }),
        luck: setup.random.u32(0, 9),
        drain: runtime.number({ min: 0, max: 9 }, 1),
      }, state: { local: {
        charge: number({ min: 0, max: 100 }, 5),
        team: number(setup.number({ min: 0, max: 1 }, { values: { red: 0, blue: 1 } })),
      } } });
      pack.on("drain", pack.state.local.charge.subtract(1)).precondition(pack.state.local.charge.atLeast(1));
      export default definePackage({ root: "full", classes: [boss, pack] });
    `);
    assert.equal(result.namesFile, join(generated, "names.txt"), diagnostics(result));
    const bytes = await readFile(join(generated, "package.bin"));
    const names = await readFile(result.namesFile!, "utf8");
    assert.equal(names.split("\n")[0], `TETNAMES1 ${createHash("sha256").update(bytes).digest("hex")}`);
    const code = (name: string) => new RegExp(`^value 1 (\\d+) ${name}$`, "m").exec(names)![1];
    assert.match(names, /^class 1 pack$/m);
    assert.match(names, /^value 1 131073 /m);
    assert.deepEqual([...names.matchAll(/^label .*$/gm)].map(match => match[0]),
      [`label 1 ${code("team")} 0 red`, `label 1 ${code("team")} 1 blue`]);
    // A param says where its value comes from; a state field the setup starts is none.
    assert.deepEqual([...names.matchAll(/^param .*$/gm)].map(match => match[0]).sort(),
      [`param 1 ${code("capacity")} setup`, `param 1 ${code("drain")} runtime`, `param 1 ${code("luck")} random`].sort());
    assert.match(names, /^event 1 1 drain$/m);
    // The names stay off the devices: this game has no device adapter, so no field name is in its package.
    assert.ok(!bytes.includes(Buffer.from("charge")));
  });
});
