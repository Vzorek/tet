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
        export default definePackage({ root: "full", classes: [player] });
      `);
      return buildGame(config, join(temp, name));
    });
  } finally {
    await rm(temp, { recursive: true, force: true });
  }
}

test("an event's recorded values may pass 96 B under a full root: its record travels as one uplink event", async () => {
  await withProject(async build => {
    const source = (count: number) => `
      const inputs = player.input("set", { values: event.list(${count}, event.u32(0, 4294967295)) });
      const set = player.state.local.health.set(inputs.values.at(0));
      player.on(inputs, set).precondition(player.state.local.health.atLeast(0));
    `;
    // 24 recorded u32 values take 98 B; the uplink event limit is tested in split-build.test.ts.
    const large = await build(source(24), "accepted");
    assert.equal(large.files.length, 3, large.diagnostics.map(diagnostic => formatDiagnostic(diagnostic)).join(""));
  });
});
