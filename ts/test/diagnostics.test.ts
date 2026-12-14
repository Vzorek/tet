import assert from "node:assert/strict";
import { mkdir, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildGame, type BuildResult } from "../analysis/game-build.js";
import type { BuildOptions } from "../analysis/game-compiler.js";
import { formatDiagnostic } from "../analysis/project.js";
import { errorsDocs, gameCodes } from "../analysis/game-diagnostics.js";
import { partialGoldenSource } from "./partial-golden-source.js";

// What the build says, and where (docs/errors.md): `tet-ignore` comments, and a place for every message.

const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));
const use = `import { definePackage, deviceClass, number } from ${JSON.stringify(authoring)};\n`;

/** Builds each source as `game.ts` of one project, in turn; `use` is the import of the authoring library, else none. */
async function project(run: (build: (source: string, imports?: boolean, options?: BuildOptions) => Promise<BuildResult>,
  temp: string) => Promise<void>): Promise<void> {
  const temp = await mkdtemp(join(tmpdir(), "tet-diagnostics-"));
  try {
    await writeFile(join(temp, "package.json"), '{"type":"module"}');
    const config = join(temp, "tsconfig.json");
    await writeFile(config, JSON.stringify({
      compilerOptions: { strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true },
      include: ["game.ts"],
    }));
    let serial = 0;
    await run(async (source, imports = true, options = {}) => {
      await writeFile(join(temp, "game.ts"), (imports ? use : "") + source);
      const out = join(temp, `out-${++serial}`);
      await mkdir(out);
      // Without Studio's engine, every build warns that the classes' fit was not checked: not what these tests are about.
      const result = await buildGame(config, out, { resourceLimit: 0, ...options });
      const unchecked = (item: ts.Diagnostic) => item.code === 1005 && /^Not checked/.test(ts.flattenDiagnosticMessageText(item.messageText, " "));
      return { ...result, diagnostics: result.diagnostics.filter(item => !unchecked(item)) };
    }, temp);
  } finally {
    await rm(temp, { recursive: true, force: true });
  }
}

const said = (result: BuildResult) => result.diagnostics.map(item => formatDiagnostic(item)).join("");
const codes = (items: readonly ts.Diagnostic[] | undefined) => (items ?? []).map(item => `${item.source ?? "TS"}${item.code}`);
const lineOf = (item: ts.Diagnostic) => item.file!.getLineAndCharacterOfPosition(item.start!).line + 1;

/** A class with a tick four times a second: a GAME1025 warning at the `every` (line 4 of game.ts, after the import). */
const ticking = (before = "", after = "") => `const pack = deviceClass({ name: "pack", state: { local: { charge: number({ min: 0, max: 360 }, 60) } } });
${before}
pack.every(250, pack.state.local.charge.subtractClamped(1));${after}
export default definePackage({ classes: [pack] });
`;

test("a tet-ignore on the line above or at its end quiets the warning it names, and the build lists it", async () => {
  await project(async build => {
    const loud = await build(ticking());
    assert.deepEqual(codes(loud.diagnostics), ["GAME1025"], said(loud));
    assert.equal(lineOf(loud.diagnostics[0]), 4);

    const above = await build(ticking("// tet-ignore GAME1025 the bench test wants it fast\n// a note between"));
    assert.deepEqual(codes(above.diagnostics), [], said(above));
    assert.deepEqual(codes(above.ignored), ["GAME1025"]);
    assert.ok(above.files.length, "the game is built");

    const after = await build(ticking("", " /* tet-ignore GAME1025 */"));
    assert.deepEqual(codes(after.diagnostics), [], said(after));
    assert.deepEqual(codes(after.ignored), ["GAME1025"]);

    // At the end of a line that ends in a comma, as an item of a list: the comment follows a token, not a node.
    const listed = await build(ticking().replace("pack.every(250, pack.state.local.charge.subtractClamped(1));",
      "const ticks = [pack.every(250, pack.state.local.charge.subtractClamped(1)), // tet-ignore GAME1025 in a list\n];"));
    assert.deepEqual(codes(listed.diagnostics), [], said(listed));
    assert.deepEqual(codes(listed.ignored), ["GAME1025"]);
  });
});

test("a tet-ignore that quiets nothing, names an unknown code or none is a GAME1090 warning at the comment", async () => {
  await project(async build => {
    const other = await build(ticking("// tet-ignore GAME1015"));
    assert.deepEqual(codes(other.diagnostics), ["GAME1025", "GAME1090"], said(other));
    assert.match(said(other), /game\.ts\(3,1\): warning GAME1090: This tet-ignore quiets nothing: the build gives no warning GAME1015/);

    const unknown = await build(ticking("// tet-ignore GAME1025 GAME4242 fast on purpose"));
    assert.deepEqual(codes(unknown.diagnostics), ["GAME1090"], said(unknown));
    assert.match(said(unknown), /names GAME4242, which the build does not give/);
    assert.deepEqual(codes(unknown.ignored), ["GAME1025"]);

    const bare = await build(ticking("// tet-ignore because"));
    assert.deepEqual(codes(bare.diagnostics), ["GAME1025", "GAME1090"], said(bare));
    assert.match(said(bare), /names no code/);

    // A comment in a string is not one.
    const text = await build(ticking(`const note = "// tet-ignore GAME1025";`));
    assert.deepEqual(codes(text.diagnostics), ["GAME1025"], said(text));
  });
});

test("a tet-ignore does not quiet an error, nor is it told unused in a build that stopped", async () => {
  await project(async build => {
    const result = await build(`const pack = deviceClass({ name: "pack", state: { local: { charge: number({ min: 0, max: 360 }, 60) } } });
// tet-ignore GAME1003
pack.every(50, pack.state.local.charge.subtractClamped(1));
export default definePackage({ classes: [pack] });
`);
    assert.deepEqual(codes(result.diagnostics), ["GAME1003"], said(result));
    assert.equal(result.ignored, undefined);
  });
});

test("a message of a check on the whole package points at the class it names, else at definePackage", async () => {
  await project(async (build, temp) => {
    const adapter = join(temp, "adapter.js");
    await writeFile(adapter, `(function(n) { n.adapter(function() { return []; }); n.renderer(function() {}); })(__mjaculusModules["tet-bayou"]);\n`);
    const options = { package: { name: "places", revision: 1, adapters: [{ className: "player", deviceType: "generic", path: adapter }] } };
    const source = (deviceTypes: string) => partialGoldenSource.replace('definePackage({ root: "partial", classes: [player] })',
      `definePackage({ root: "partial", classes: [player], deviceTypes: ${deviceTypes} })`);
    const table = await build(source("{ generic: { neighborhoodBytes: 20 } }"), false, options);
    assert.deepEqual(codes(table.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)), ["GAME1005"], said(table));
    assert.match(said(table), /game\.ts\(19,23\): error GAME1005: Class player's neighbor table on device type generic holds no neighbor/);
  });
});

test("the command line prints where a helper was called, and a counterexample state by state", async () => {
  await project(async build => {
    const helper = await build(`const pack = deviceClass({ name: "pack", state: { local: { charge: number({ min: 0, max: 360 }, 60) } } });
const drain = (name: string, by: number) => pack.on(name, pack.state.local.charge.subtractClamped(by));
drain("ok", 1);
drain("bad", -1);
export default definePackage({ classes: [pack] });
`);
    assert.match(said(helper), /game\.ts\(3,\d+\): error GAME1003: .*\n  [^\n]*game\.ts\(5,1\): Called from here/, said(helper));

    const once = await build(`import { defineGame } from ${JSON.stringify(authoring)};
const game = defineGame({ state: { local: { open: number({ min: 0, max: 1 }, 1) } } });
const won = game.timelineEvent("won", {}, { once: true });
game.on("win", won.send({})).precondition(game.state.local.open.atLeast(1));
const player = deviceClass({ name: "player" });
export default definePackage({ root: "partial", classes: [player] });
`, true, { resourceLimit: undefined });
    const text = said(once);
    assert.match(text, /error GAME1012: Timeline event "won" is declared once, but it is disproven: after win/);
    assert.match(text, /Counterexample:\n\s+before: open = 1, the test holds\n\s+after: open = 1, the test fails/, text);
  });
});

test("each code of the build has its section in docs/errors.md, which each message links", async () => {
  const doc = await readFile(new URL("../../../docs/errors.md", import.meta.url), "utf8");
  const sections = [...doc.matchAll(/^### GAME(\d+)$/gm)].map(match => Number(match[1]));
  assert.deepEqual(sections, [...gameCodes]);
  assert.equal(errorsDocs(1025, "GAME"), "https://github.com/Vzorek/tet/blob/main/docs/errors.md#game1025");
  assert.equal(errorsDocs(2322, undefined), undefined);
  await project(async build => {
    const loud = await build(ticking());
    assert.match(said(loud), /warning GAME1025: [^\n]*\n  see https:\/\/github\.com\/Vzorek\/tet\/blob\/main\/docs\/errors\.md#game1025\n$/);
  });
});

test("a duplicate names its first declaration, and an out-of-range literal says its value", async () => {
  await project(async build => {
    const twice = await build(`const pack = deviceClass({ name: "pack", state: { local: { charge: number({ min: 0, max: 360 }, 60) } } });
pack.on("dig", pack.state.local.charge.add(1));
pack.on("dig", pack.state.local.charge.add(2));
export default definePackage({ classes: [pack] });
`);
    assert.match(said(twice), /game\.ts\(4,1\): error GAME1003: Duplicate event "dig": a class has one rule for each event\.[^\n]*\n  [^\n]*game\.ts\(3,1\): The first rule of event "dig"\./);

    const range = await build(`const pack = deviceClass({ name: "pack", state: { local: { charge: number({ min: 0, max: 100 }, 300) } } });
pack.on("dig", pack.state.local.charge.add(1));
export default definePackage({ classes: [pack] });
`);
    assert.match(said(range), /error GAME1003: The initial field value is 300, outside 0 through 100: it must be a literal integer from 0 through 100\./);
  });
});
