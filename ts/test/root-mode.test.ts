import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { buildNativeGame, requiredRoot } from "../analysis/native-game.js";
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

test("a mini package keeps guarded events; a merge that differs from its action is a warning", async () => {
  const same = await build(`player.registerEvent("hit", player.state.health.atLeast(1),
    player.state.health.subtractClamped(1), player.state.health.subtractClamped(1));
    export default definePackage({classes:[player]});`);
  assert.equal(same.result.files.length, 2, same.diagnostics);
  assert.match(same.header, /required_root = bricks::tet::RootType::Mini/);
  assert.doesNotMatch(same.diagnostics, /GAME1006/);

  const differs = await build(`player.registerEvent("hit", player.state.health.atLeast(1),
    player.state.health.subtract(1), player.state.health.subtractClamped(1));
    export default definePackage({classes:[player]});`);
  assert.equal(differs.result.files.length, 2, differs.diagnostics);
  assert.match(differs.header, /required_root = bricks::tet::RootType::Mini/);
  assert.match(differs.diagnostics, /game.ts\(\d+,\d+\): warning GAME1006: The merge action of "hit" runs only under a full root/);

  const declared = await build(`player.registerEvent("hit", player.state.health.atLeast(1),
    player.state.health.subtract(1), player.state.health.subtractClamped(1));
    export default definePackage({root:"full",classes:[player]});`);
  assert.match(declared.header, /required_root = bricks::tet::RootType::Full/);
  assert.doesNotMatch(declared.diagnostics, /GAME1006/);
});

/** The root byte of a v4 runtime package: magic, version, name (u16 length), revision (u32), pause policy, root. */
async function packageRoot(project: string): Promise<"mini" | "full"> {
  const dir = await mkdtemp(join(tmpdir(), "tet-root-class-"));
  try {
    const result = await buildNativeGame(project, dir, { backend: "runtime" });
    assert.deepEqual(result.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)), []);
    const bytes = Buffer.from(await readFile(join(dir, "package.bin")));
    return bytes[2 + 2 + bytes.readUInt16LE(2) + 4 + 1] ? "full" : "mini";
  } finally { await rm(dir, {recursive: true, force: true}); }
}

test("runtime packages need a full root only when declared, or for legacy games with scalar actions", async () => {
  const examples: Record<string, "mini" | "full"> = {
    "mini-counter": "mini",
    "mini-solo": "mini", // guarded scalar events, no declaration: runs on the firmware mini-root
    "owner-combat": "full",
    scavenger: "full",
    "scoped-setup": "full",
    "partitioned-combat": "full", // legacy defineGame with scalar actions
    "stress-games/survival": "full",
    "stress-games/territory": "full",
    // stress-games/quest is refused by the device limits (24 input words on one event).
  };
  for (const [example, root] of Object.entries(examples)) {
    const project = fileURLToPath(new URL(`../../native/${example}/tsconfig.json`, import.meta.url));
    assert.equal(await packageRoot(project), root, example);
  }
});

test("requiredRoot follows the declaration for device classes and scalar actions for legacy games", () => {
  const operation = { name: "hit", predicate: 1, apply: [{ code: 1, kind: "subtract" as const, value: 1 }], reconcile: [] };
  const classGame = (declared: "mini" | "full") => ({ requiredRoot: declared, classInfo: { name: "p", code: 1, singleton: false },
    fields: [], targets: [], predicates: [], operations: [operation] });
  const legacy = (operations: typeof operation[]) => ({ fields: [], targets: [], predicates: [], operations });
  assert.equal(requiredRoot([classGame("mini")]), "mini");
  assert.equal(requiredRoot([classGame("mini"), classGame("full")]), "full");
  assert.equal(requiredRoot([legacy([operation])]), "full");
  assert.equal(requiredRoot([legacy([])]), "mini");
});

test("malformed package roots and class lists fail without emitting code", async () => {
  for (const declaration of ['{root:"normal",classes:[player]}', '{root:2,classes:[player]}',
    '{classes:[]}', '{root:"full",classes:[player,player]}']) {
    const out = await build(`export default definePackage(${declaration});`);
    assert.deepEqual(out.result.files, []);
    assert.match(out.diagnostics, /error/);
  }
});
