import assert from "node:assert/strict";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { buildGame } from "../analysis/game-build.js";
import { formatDiagnostic } from "../analysis/project.js";

const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));

async function withProject(run: (build: (source: string, name: string) => ReturnType<typeof buildGame>) => Promise<void>) {
  const temp = await mkdtemp(join(tmpdir(), "tet-input-registration-"));
  try {
    await writeFile(join(temp, "package.json"), '{"type":"module"}');
    const config = join(temp, "tsconfig.json");
    await writeFile(config, JSON.stringify({
      compilerOptions: { strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true },
      include: ["game.ts"],
    }));
    await run(async (source, name) => {
      await writeFile(join(temp, "game.ts"), `
        import { definePackage, deviceClass, event, random, number } from ${JSON.stringify(authoring)};
        const player = deviceClass({ name: "player", state: { local: { health: number(100) } } });
        ${source}
        export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player] });
      `);
      return buildGame(config, join(temp, name));
    });
  } finally {
    await rm(temp, { recursive: true, force: true });
  }
}

test("an event's code and mark bytes and recorded values fit a device's payload bytes", async () => {
  await withProject(async build => {
    const source = (count: number) => `
      const inputs = player.input("set", { values: event.list(${count}, event.u32(0, 4294967295)) });
      const set = player.state.local.health.set(inputs.values.at(0));
      player.on(inputs, set).precondition(player.state.local.health.atLeast(0), set);
    `;
    const atLimit = await build(source(23), "accepted");
    assert.equal(atLimit.files.length, 3, atLimit.diagnostics.map(diagnostic => formatDiagnostic(diagnostic)).join(""));
    const tooLarge = await build(source(24), "rejected");
    assert.deepEqual(tooLarge.files, []);
    assert.match(tooLarge.diagnostics.map(diagnostic => formatDiagnostic(diagnostic)).join(""), /Event player\.set takes 98 B as a payload; a device accepts at most 96 B/);
  });
});
