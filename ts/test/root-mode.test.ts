import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { buildGame } from "../analysis/game-build.js";
import { requiredRoot } from "../analysis/game-compiler.js";
import { formatDiagnostic } from "../analysis/project.js";

/** The root byte of a runtime package: magic, name (u16 length), revision (u32), pause, root. */
function rootByte(bytes: Buffer): "partial" | "full" {
  return bytes[1 + 2 + bytes.readUInt16LE(1) + 4 + 1] ? "full" : "partial";
}

const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));
async function build(source: string) {
  const dir = await mkdtemp(join(tmpdir(), "tet-root-mode-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    const project = join(dir, "tsconfig.json");
    await writeFile(project, JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    await writeFile(join(dir, "game.ts"), `
      import { definePackage, deviceClass, Flag, number } from ${JSON.stringify(authoring)};
      const player = deviceClass({ name: "player", state: { local: {
        health: number(100), flag: Flag(),
      } } });
      ${source}
    `);
    const result = await buildGame(project, join(dir, "out"));
    return { result, diagnostics: result.diagnostics.map(diagnostic => formatDiagnostic(diagnostic)).join(""),
      root: result.files.length ? rootByte(await readFile(join(dir, "out", "package.bin"))) : undefined };
  } finally { await rm(dir, {recursive: true, force: true}); }
}

test("scoped packages default to partial and keep an explicit full requirement in the package", async () => {
  for (const expression of ["player", "[player]", "definePackage({classes:[player]})",
    'definePackage({root:"partial",classes:[player]})']) {
    const out = await build(`player.on("flag", player.state.local.flag.raise()); export default ${expression};`);
    assert.equal(out.root, "partial", out.diagnostics);
  }
  const full = await build('export default definePackage({root: "full", corrections: "liveCorrections",classes:[player]});');
  assert.equal(full.root, "full", full.diagnostics);
});

test("a merge action makes a package full: a game with a partial root refuses an input at once, so nothing is merged later", async () => {
  const guarded = await build(`player.on("hit", player.state.local.health.subtractClamped(1))
    .precondition(player.state.local.health.atLeast(1));
    export default definePackage({classes:[player]});`);
  assert.equal(guarded.root, "partial", guarded.diagnostics);

  const merged = await build(`player.on("hit", player.state.local.health.subtract(1))
    .precondition(player.state.local.health.atLeast(1), player.state.local.health.subtractClamped(1));
    export default definePackage({corrections: "liveCorrections", classes:[player]});`);
  assert.equal(merged.root, "full", merged.diagnostics);
});

async function packageRoot(project: string): Promise<"partial" | "full"> {
  const dir = await mkdtemp(join(tmpdir(), "tet-root-class-"));
  try {
    const result = await buildGame(project, dir);
    assert.deepEqual(result.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)), []);
    return rootByte(await readFile(join(dir, "package.bin")));
  } finally { await rm(dir, {recursive: true, force: true}); }
}

test("runtime packages need the root of their kind; legacy games always need a full root", async () => {
  const examples: Record<string, "partial" | "full"> = {
    "partial-counter": "partial",
    "partial-bench": "partial",
    "flag-race": "partial",
    "partial-publications": "partial",
    publications: "full", // global fields; games/partial-publications is its partial-root port
    "owner-combat": "full",
    "scoped-setup": "full",
    "partitioned-combat": "full", // legacy definePartitionedGame with scalar actions
    "stress-games/survival": "full",
    "stress-games/territory": "full",
    "stress-games/quest": "full",
  };
  for (const [example, root] of Object.entries(examples)) {
    const project = fileURLToPath(new URL(`../../games/${example}/tsconfig.json`, import.meta.url));
    assert.equal(await packageRoot(project), root, example);
  }
});

test("requiredRoot follows the kind of device classes and is full for legacy games", () => {
  const operation = { name: "hit", predicate: 1, apply: [{ code: 1, kind: "subtract" as const, value: 1 }], reconcile: [] };
  const classGame = (declared: "partial" | "full") => ({ requiredRoot: declared, classInfo: { name: "p", code: 1, root: false },
    fields: [], targets: [], predicates: [], operations: [operation] });
  const legacy = (operations: typeof operation[]) => ({ fields: [], targets: [], predicates: [], operations });
  assert.equal(requiredRoot([classGame("partial")]), "partial");
  assert.equal(requiredRoot([classGame("partial"), classGame("full")]), "full");
  assert.equal(requiredRoot([legacy([operation])]), "full");
  assert.equal(requiredRoot([legacy([])]), "full");
});

test("malformed package roots and class lists fail without emitting code", async () => {
  for (const declaration of ['{root:"normal",classes:[player]}', '{root:2,classes:[player]}',
    '{classes:[]}', '{root: "full", corrections: "liveCorrections",classes:[player,player]}']) {
    const out = await build(`export default definePackage(${declaration});`);
    assert.deepEqual(out.result.files, []);
    assert.match(out.diagnostics, /error/);
  }
});
