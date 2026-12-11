import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildGame } from "../analysis/game-build.js";

const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));
async function scenario(body: string, inspect: (result: Awaited<ReturnType<typeof buildGame>>) => Promise<void>) {
  const dir = await mkdtemp(join(tmpdir(), "tet-predicate-composition-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    const config = join(dir, "tsconfig.json");
    await writeFile(config, JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    await writeFile(join(dir, "game.ts"), `
      import { definePackage, deviceClass, all, event, sequence, type Predicate, number } from ${JSON.stringify(authoring)};
      const player = deviceClass({ name: "player", state: { local: {
        ore: number({ min: 0, max: 100 }, 10),
        fuel: number({ min: 0, max: 100 }, 10),
      } } });
      ${body}
      export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player] });
    `);
    await inspect(await buildGame(config, join(dir, "generated")));
  } finally { await rm(dir, { recursive: true, force: true }); }
}

test("nested scalar conjunction retains every guard in the class's JS", async () => {
  await scenario(`
    const capture = player.input("craft", { cost: event.u32(1, 5) });
    const guards = [player.state.local.fuel.atLeast(2)] as const;
    const dependency = all(player.state.local.ore.atLeast(capture.cost), all(...guards));
    const spend = sequence(player.state.local.ore.subtract(capture.cost), player.state.local.fuel.subtract(2));
    const merge = sequence(player.state.local.ore.subtractClamped(capture.cost), player.state.local.fuel.subtractClamped(2));
    player.on(capture, spend).precondition(dependency, merge);
  `, async result => {
    assert.equal(result.files.length, 3, JSON.stringify(result.diagnostics.map(d => d.messageText)));
    // Fields in name order: fuel 0, ore 1.
    const logic = await readFile(result.files[0], "utf8");
    assert.match(logic, /n\.read\(1\) >= n\.capture\(1, 0\) && n\.read\(0\) >= 2/);
  });
});

for (const [label, dependency] of [
  ["empty", "all()"],
  ["cyclic", "(() => { const p: Predicate = all(p); return p; })()"],
  ["unsupported logical control flow", "player.state.local.ore.atLeast(1) && player.state.local.fuel.atLeast(1)"],
  ["unbounded expansion", `all(${Array.from({ length: 33 }, () => "player.state.local.ore.atLeast(1)").join(",")})`],
] as const) test(`rejects ${label} predicate composition without emitting a partial guard`, async () => {
  await scenario(`player.on("craft", player.state.local.ore.set(0)).precondition(${dependency}, player.state.local.ore.set(0));`, async result => {
    assert.equal(result.files.length, 0);
    assert.ok(result.diagnostics.some(d => d.category === ts.DiagnosticCategory.Error));
  });
});
