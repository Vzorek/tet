import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { buildGame } from "../analysis/game-build.js";
import { formatDiagnostic } from "../analysis/project.js";

test("scoped registration keeps operand indices and owner-qualified field codes", async () => {
  const temp = await mkdtemp(join(tmpdir(), "tet-scoped-registration-"));
  const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));
  try {
    await writeFile(join(temp, "package.json"), '{"type":"module"}');
    const config = join(temp, "tsconfig.json");
    await writeFile(config, JSON.stringify({
      compilerOptions: { strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true },
      include: ["game.ts"],
    }));
    const declarations = `
      import { definePackage, DeviceClass, object, local, global, environment, setup } from ${JSON.stringify(authoring)};
      const root = new DeviceClass("root", {
        state: object({ stock: environment.GCounter(setup.fromBundle("initial stock")) }),
      }, { singleton: true });
      const player = new DeviceClass("player", {
        info: object({ stock: global.number(setup.random.u32(1, 10)) }),
        state: object({ stock: local.number({ min: 5, max: 20 }, 10), visits: global.GCounter(), won: global.Flag() }),
      });
      const spend = player.state.stock.subtract(player.info.stock);
      player.registerEvent("spend", player.state.stock.atLeast(player.info.stock), spend, spend);
      player.registerEvent("restock", root.state.stock.add(1));
    `;
    const packages = [];
    for (const [index, order] of ["root, player", "player, root"].entries()) {
      await writeFile(join(temp, "game.ts"), declarations + `export default definePackage({ root: "full", remoteReconciliation: "always", classes: [${order}] });`);
      const result = await buildGame(config, join(temp, `generated-${index}`));
      assert.equal(result.files.length, 3, result.diagnostics.map(diagnostic => formatDiagnostic(diagnostic)).join(""));
      packages.push(await Promise.all(result.files.map(file => readFile(file))));
    }
    assert.deepEqual(packages[0], packages[1], "the build sorts classes by name");
    const player = packages[0][0].toString("utf8");
    // Info `stock` is field 1 of class 1 (code 0x1_0001), state `stock` field 2 (0x1_0002, bounds 5..20); the root's
    // environment counter is 0x2_0001; `visits` and `won` follow at 0x1_0003 and 0x1_0004.
    assert.match(player, /api\.field\(\[0,0,4294967295,1,1,10,65537,/);
    assert.match(player, /api\.field\(\[1,5,20,0,10,0,65538,/);
    assert.match(player, /api\.target\(\[0,0,4294967295,2,\d+,0,131073,/);
    assert.match(player, /api\.target\(\[1,0,4294967295,0,0,0,65539,/);
    assert.match(player, /api\.target\(\[2,0,1,0,0,0,65540,/);
    // The guard and the action read the info field as an operand.
    assert.match(player, /return n\.read\(1\) >= n\.read\(0\);/);
    assert.match(player, /n\.subtract\(1, n\.read\(0\)\);/);
  } finally {
    await rm(temp, { recursive: true, force: true });
  }
});
