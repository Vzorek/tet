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
const use = `import { defineGame, definePackage, deviceClass, random, runtime, sequence, setup, Flag, Sum, number } from ${JSON.stringify(authoring)};\n`;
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

const randomClass = (captures: string, value = "rolls.damage", extra = "") => `
  const schema = { local: { health: number({ min: 0, max: 100 }, 100), gold: number(0) } };
  const player = deviceClass({ name: "player", state: schema });
  const rolls = random.capture(${captures});
  ${extra}
  const hit = sequence(player.state.local.health.subtractClamped(${value}), player.state.local.gold.add(rolls.loot.at(0)));
  player.on("hit", hit).precondition(player.state.local.health.atLeast(1));
  export default definePackage({ root: "full", classes: [player] });
`;
const randomMap = '{ damage: random.u32(5, 20), loot: random.list(3, random.u32(1, 10)) }';

test("device event captures build the same, independent of map property order", async () => {
  await scenario(async build => {
    const first = await build(randomClass(randomMap));
    const reordered = await build(randomClass('{ loot: random.list(3, random.u32(1, 10)), damage: random.u32(5, 20) }'));
    assert.equal(first.result.files.length, 3, diagnostics(first.result));
    assert.equal(reordered.result.files.length, 3, diagnostics(reordered.result));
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

test("device class rejects duplicate event registrations", async () => {
  await scenario(async build => {
    for (const source of [
      `const p = deviceClass({ name: "p", state: { global: {flag: Flag()} } });
       p.on("bad", p.state.global.flag.raise()); p.on("bad", p.state.global.flag.raise()); export default definePackage({ root: "full", classes: [p] });`,
    ]) {
      const output = await build(source);
      assert.equal(output.result.files.length, 0, diagnostics(output.result));
      assert.deepEqual(await readdir(output.generated), []);
    }
    const stable = await build(`const game = defineGame({ state: { global: { visits: Sum() } } });
      const p = deviceClass({ name: "p" });
      p.on("visit", game.state.global.visits.add(1)); export default definePackage({ root: "full", classes: [p] });`);
    assert.equal(stable.result.files.length, 3, diagnostics(stable.result));
  });
});


test("the build writes the admin's names table beside the package, naming that package by its SHA-256", async () => {
  await scenario(async build => {
    const { result, generated } = await build(`
      export const game = defineGame({ state: {} });
      export const pack = deviceClass({ name: "pack", params: {
        capacity: setup.number({ min: 0, max: 100 }),
        luck: setup.random.u32(0, 9),
        drain: runtime.number({ min: 0, max: 9 }, 1),
      }, state: { local: {
        charge: number({ min: 0, max: 100 }, 5),
        team: number(setup.number({ min: 0, max: 1 }, { values: { red: 0, blue: 1 } })),
      } } });
      pack.on("drain", pack.state.local.charge.subtract(1)).precondition(pack.state.local.charge.atLeast(1));
      export default definePackage({ root: "full", classes: [pack] });
    `);
    assert.equal(result.namesFile, join(generated, "names.txt"), diagnostics(result));
    const bytes = await readFile(join(generated, "package.bin"));
    const names = await readFile(result.namesFile!, "utf8");
    assert.equal(names.split("\n")[0], `TETNAMES1 ${createHash("sha256").update(bytes).digest("hex")}`);
    const code = (name: string) => new RegExp(`^value 0 (\\d+) ${name}$`, "m").exec(names)![1];
    assert.match(names, /^class 0 pack$/m);
    assert.match(names, /^value 0 65537 /m);
    assert.deepEqual([...names.matchAll(/^label .*$/gm)].map(match => match[0]),
      [`label 0 ${code("team")} 0 red`, `label 0 ${code("team")} 1 blue`]);
    // A param says where its value comes from; a state field the setup starts is none.
    assert.deepEqual([...names.matchAll(/^param .*$/gm)].map(match => match[0]).sort(),
      [`param 0 ${code("capacity")} setup`, `param 0 ${code("drain")} runtime`, `param 0 ${code("luck")} random`].sort());
    assert.match(names, /^event 0 1 drain$/m);
    // The names stay off the devices: this game has no device adapter, so no field name is in its package.
    assert.ok(!bytes.includes(Buffer.from("charge")));
  });
});
