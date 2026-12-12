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
/** Builds `source` after the class `player`, or alone without `player`. */
async function build(source: string, player = true) {
  const dir = await mkdtemp(join(tmpdir(), "tet-root-mode-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    const project = join(dir, "tsconfig.json");
    await writeFile(project, JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    await writeFile(join(dir, "game.ts"), `
      import { defineGame, definePackage, deviceClass, Flag, number, seconds } from ${JSON.stringify(authoring)};
      ${player ? `const player = deviceClass({ name: "player", state: { local: {
        health: number(100), flag: Flag(),
      } } });` : ""}
      ${source}
    `);
    const result = await buildGame(project, join(dir, "out"));
    return { result, diagnostics: result.diagnostics.map(diagnostic => formatDiagnostic(diagnostic)).join(""),
      root: result.files.length ? rootByte(await readFile(join(dir, "out", "package.bin"))) : undefined };
  } finally { await rm(dir, {recursive: true, force: true}); }
}

test("a package has a full root unless it says partial, however it is exported", async () => {
  for (const expression of ["player", "[player]", "definePackage({classes:[player]})"]) {
    const out = await build(`player.on("flag", player.state.local.flag.raise()); export default ${expression};`);
    assert.equal(out.root, "full", out.diagnostics);
  }
  const partial = await build(`player.on("flag", player.state.local.flag.raise());
    export default definePackage({root:"partial",classes:[player]});`);
  assert.equal(partial.root, "partial", partial.diagnostics);
});

test("a merge action never makes a package full: a game with a partial root refuses it, naming it (GAME1011)", async () => {
  const merged = `player.on("hit", player.state.local.health.subtract(1))
    .precondition(player.state.local.health.atLeast(1), player.state.local.health.subtractClamped(1));`;
  const partial = await build(`${merged}
    export default definePackage({root:"partial", classes:[player]});`);
  assert.equal(partial.root, undefined);
  assert.match(partial.diagnostics, /error GAME1011: A game with a partial root cannot have the merge action of event "hit"/);

  const full = await build(`${merged}
    export default definePackage({corrections: "liveCorrections", classes:[player]});`);
  assert.equal(full.root, "full", full.diagnostics);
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

test("a game alone is a package: the root plays it, its ticks included, under either kind of root", async () => {
  const game = `const game = defineGame({ state: { local: { ticks: number({ min: 0, max: 1000 }, 0) } } });
    game.every(seconds(1), game.state.local.ticks.add(1)).precondition(game.state.local.ticks.atMost(999));`;
  for (const root of ["full", "partial"]) {
    const out = await build(`${game} export default definePackage({ root: "${root}", classes: [] });`, false);
    assert.doesNotMatch(out.diagnostics, /error/, out.diagnostics);
    assert.equal(out.root, root);
    assert.ok(out.result.files.some(file => file.endsWith("class-1.js")));
  }
  // The root never moves: the game has no neighborhood state, and so no device near it.
  const near = await build(`const game = defineGame({ state: { neighborhood: { x: number(1) } } });
    export default definePackage({ classes: [player] });`);
  assert.match(near.diagnostics, /'neighborhood' does not exist in type 'GameStateGroups'/);
  assert.deepEqual(near.result.files, []);
});
