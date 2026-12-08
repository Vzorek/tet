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
      import { definePackage, DeviceClass, object, local, all, event, sequence, type Predicate } from ${JSON.stringify(authoring)};
      const player = new DeviceClass("player", { state: object({
        ore: local.number({ min: 0, max: 100 }, 10),
        fuel: local.number({ min: 0, max: 100 }, 10),
      }) });
      ${body}
      export default definePackage({ root: "full", remoteReconciliation: "always", classes: [player] });
    `);
    await inspect(await buildGame(config, join(dir, "generated")));
  } finally { await rm(dir, { recursive: true, force: true }); }
}

test("nested scalar conjunction retains every guard in the class's JS", async () => {
  await scenario(`
    const capture = event.capture({ cost: event.u32(1, 5) });
    const guards = [player.state.fuel.atLeast(2)] as const;
    const dependency = all(player.state.ore.atLeast(capture.cost), all(...guards));
    const spend = sequence(player.state.ore.subtract(capture.cost), player.state.fuel.subtract(2));
    const merge = sequence(player.state.ore.subtractClamped(capture.cost), player.state.fuel.subtractClamped(2));
    player.registerEvent("craft", capture, dependency, spend, merge);
  `, async result => {
    assert.equal(result.files.length, 2, JSON.stringify(result.diagnostics.map(d => d.messageText)));
    // Fields in name order: fuel 0, ore 1.
    const logic = await readFile(result.files[0], "utf8");
    assert.match(logic, /n\.read\(1\) >= n\.capture\(1, 0\) && n\.read\(0\) >= 2/);
  });
});

for (const [label, dependency] of [
  ["empty", "all()"],
  ["cyclic", "(() => { const p: Predicate = all(p); return p; })()"],
  ["unsupported logical control flow", "player.state.ore.atLeast(1) && player.state.fuel.atLeast(1)"],
  ["unbounded expansion", `all(${Array.from({ length: 33 }, () => "player.state.ore.atLeast(1)").join(",")})`],
] as const) test(`rejects ${label} predicate composition without emitting a partial guard`, async () => {
  await scenario(`player.registerEvent("craft", ${dependency}, player.state.ore.set(0), player.state.ore.set(0));`, async result => {
    assert.equal(result.files.length, 0);
    assert.ok(result.diagnostics.some(d => d.category === ts.DiagnosticCategory.Error));
  });
});
