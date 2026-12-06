import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";
import { buildNativeGame } from "../analysis/native-game.js";
import { formatDiagnostic } from "../analysis/project.js";

test("scoped registration preserves operand indices and owner-qualified field codes", async () => {
  const temp = await mkdtemp(join(tmpdir(), "tet-scoped-registration-"));
  const authoring = fileURLToPath(new URL("../../native/authoring.js", import.meta.url));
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
      const result = await buildNativeGame(config, join(temp, `generated-${index}`));
      assert.equal(result.files.length, 2, result.diagnostics.map(diagnostic => formatDiagnostic(diagnostic)).join(""));
      packages.push(await Promise.all(result.files.map(file => readFile(file, "utf8"))));
    }
    assert.deepEqual(packages[0], packages[1]);
    const [header] = packages[0];
    assert.match(header, /namespace info \{\s+inline constexpr std::uint32_t field_stock = 1u;/);
    assert.match(header, /namespace state \{\s+inline constexpr std::uint32_t field_stock = 2u;/);
    assert.match(header, /\.field = 1u, \.comparison = Compare::GreaterEqual, \.value = 0u, \.value_field = 1u/);
    assert.match(header, /\.field = 1u, \.update = Update::Subtract, \.value = 0u, \.value_field = 1u/);
    assert.match(header, /\.owner_class = 1u, \.field_code = 2u, \.scope = 1u, \.section = 2u, \.codec = 1u, \.min = 5u, \.max = 20u/);
    assert.match(header, /\.owner_class = 1u, \.field_code = 4u, \.scope = 3u, \.section = 2u, \.codec = 2u, \.min = 0u, \.max = 1u/);
    assert.doesNotMatch(header, /inline constexpr Game<\d+, state_bytes> game/);
    assert.match(header, /constexpr auto bind_application\(const InitialValues& initial\) \{[^}]*application.requires_initialization = true;\s+application.owner_scoped = true;/);
    assert.match(header, /constexpr auto bootstrap_application\(\) \{[^}]*State\{\}[^;]*;\s+application.requires_initialization = true;\s+application.owner_scoped = true;/);
    const { default: data } = await import(pathToFileURL(join(temp, "generated-0", "game.js")).href);
    assert.equal(data.bundleKeyCount, 1);
    const [player, root] = data.classes;
    assert.equal(root.singleton, 1);
    assert.deepEqual(player.fieldBindings, [[1, 1, 3, 1, 1, 0, 0xffffffff], [1, 2, 1, 2, 1, 5, 20]]);
    assert.deepEqual(player.targetBindings, [[2, 1, 4, 2, 3, 0, 0xffffffff], [1, 3, 3, 2, 3, 0, 0xffffffff], [1, 4, 3, 2, 2, 0, 1]]);
    assert.deepEqual(player.targetBindings[0], root.targetBindings[0]);
    assert.deepEqual(root.setup, [[0x2_0001, 0, 0xffffffff, 3, 1, 0]]);
    assert.deepEqual(player.setup, [
      [0x1_0001, 0, 0xffffffff, 2, 1, 10],
      [0x1_0002, 5, 20, 1, 10, 0],
      [0x1_0003, 0, 0xffffffff, 1, 0, 0],
      [0x1_0004, 0, 1, 1, 0, 0],
    ]);
    assert.deepEqual(player.predicates, [[1, 2, 0, 1]]);
    assert.deepEqual(player.operations, [[1, 0, [], [], [1, 1]], [2, 1, [[2, 2, 0, 0, 0, 1]], [[2, 2, 0, 0, 0, 1]], [], [], 1]]);
    assert.equal(Object.hasOwn(player, "fields"), false);
  } finally {
    await rm(temp, { recursive: true, force: true });
  }
});
