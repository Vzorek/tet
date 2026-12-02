import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { buildNativeGame } from "../analysis/native-game.js";
import { formatDiagnostic } from "../analysis/project.js";

const authoring = fileURLToPath(new URL("../../native/authoring.js", import.meta.url));
async function build(source: string) {
  const dir = await mkdtemp(join(tmpdir(), "tet-root-mode-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    const project = join(dir, "tsconfig.json");
    await writeFile(project, JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    await writeFile(join(dir, "game.ts"), `
      import { definePackage, DeviceClass, object, local } from ${JSON.stringify(authoring)};
      const player = new DeviceClass("player", { state: object({
        health: local.number(100), flag: local.Flag(),
      }) });
      ${source}
    `);
    const result = await buildNativeGame(project, dir);
    return { result, diagnostics: result.diagnostics.map(diagnostic => formatDiagnostic(diagnostic)).join(""),
      header: result.files.length ? await readFile(join(dir, "game.hpp"), "utf8") : "",
      js: result.files.length ? await readFile(join(dir, "game.js"), "utf8") : "" };
  } finally { await rm(dir, {recursive: true, force: true}); }
}

test("scoped packages default to mini and preserve explicit full requirement in generated code", async () => {
  for (const expression of ["player", "[player]", "definePackage({classes:[player]})",
    'definePackage({root:"mini",classes:[player]})']) {
    const out = await build(`player.registerEvent("flag", player.state.flag.raise()); export default ${expression};`);
    assert.equal(out.result.files.length, 2, out.diagnostics);
    assert.match(out.header, /required_root = bricks::tet::RootType::Mini/);
    assert.match(out.js, /"requiredRoot":0/);
  }
  const full = await build('export default definePackage({root:"full",classes:[player]});');
  assert.equal(full.result.files.length, 2, full.diagnostics);
  assert.match(full.header, /required_root = bricks::tet::RootType::Full/);
  assert.match(full.header, /supports_root\(capability, required_root\)/);
  assert.match(full.js, /"requiredRoot":1/);
});

test("a mini package cannot enable reconciliation even on full hardware", async () => {
  const out = await build(`player.registerEvent("hit", player.state.health.atLeast(1),
    player.state.health.subtract(1), player.state.health.subtractClamped(1));
    export default definePackage({classes:[player]});`);
  assert.deepEqual(out.result.files, []);
  assert.match(out.diagnostics, /Reconciliation requires a full root/);
  assert.match(out.diagnostics, /game.ts\(\d+,\d+\): error GAME1003/);
});

test("malformed package roots and class lists fail without emitting code", async () => {
  for (const declaration of ['{root:"normal",classes:[player]}', '{root:2,classes:[player]}',
    '{classes:[]}', '{root:"full",classes:[player,player]}']) {
    const out = await build(`export default definePackage(${declaration});`);
    assert.deepEqual(out.result.files, []);
    assert.match(out.diagnostics, /error/);
  }
});
