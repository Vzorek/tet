import assert from "node:assert/strict";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { readDeviceClasses } from "../analysis/device-class.js";
import { buildGame, runGameDefinition } from "../analysis/game-build.js";
import type { GameModel } from "../analysis/game-model.js";
import { loadProject } from "../analysis/project.js";
import { partialGameSource } from "../analysis/runtime-game.js";

// See docs/state.md#other-devices: `cls.all`, its counts, and their limits.
const imports = `import { definePackage, defineGame, deviceClass, guards, seconds, setup, all, Flag, Sum, number, transaction } from ${JSON.stringify(fileURLToPath(new URL("../../games/authoring.js", import.meta.url)))};\n`;

const authoring = fileURLToPath(new URL("../../games/authoring.d.ts", import.meta.url));

type Built = { errors: string[]; games: readonly GameModel[] };
async function build(source: string): Promise<Built> {
  const dir = await mkdtemp(join(tmpdir(), "tet-all-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "game.ts"), imports + source);
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"), { resourceLimit: 10_000_000 });
    const errors = result.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
      .map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n"));
    if (errors.length) return { errors, games: [] };
    const { program } = loadProject(join(dir, "tsconfig.json"));
    return { errors, games: readDeviceClasses(await runGameDefinition(program!, [authoring]), []) ?? [] };
  } finally { await rm(dir, { recursive: true, force: true }); }
}

/** Artefacts that unlock the portals once all are charged; `global` is the artefact's global state, `line` one more. */
const artefacts = (line = "", global = "charged: number({ min: 0, max: 1 }, 0)", options = "") => `
export const game = defineGame({
  params: { artefacts: setup.number({ min: 1, max: 100 }) },
  state: { global: { unlocked: Flag() } },
});
const { unlocked } = game.state.global;
export const artefact = deviceClass({ name: "artefact", state: { global: { ${global} } } });
const charged = artefact.all.where(artefact.state.global.charged.atLeast(1)).count();
artefact.on("charge", artefact.state.global.charged.set(1)).precondition(artefact.state.global.charged.is(0));
artefact.every(seconds(1), guards().when(unlocked.atMost(0), unlocked.raise())).precondition(charged.atLeast(game.params.artefacts));
${line}
export default definePackage({ classes: [artefact]${options} });
`;

const builds = async (source: string) => {
  const built = await build(source);
  assert.deepEqual(built.errors, []);
  return built;
};
const refused = async (source: string, message: RegExp) => {
  const { errors } = await build(source);
  assert.match(errors.join("\n"), message);
};

test("a count of devices is a slot after the values of the game, over the numbers of the class's global state", async () => {
  const { games } = await builds(artefacts(`artefact.on("many", artefact.state.global.charged.set(0))
  .precondition(all(artefact.all.sum(artefact.state.global.level).atMost(50), artefact.all.where(artefact.state.global.charged.is(1))));`,
  "charged: number({ min: 0, max: 1 }, 0), level: number({ min: 0, max: 1000 }, 0)"));
  const artefact = games.find(item => item.classInfo?.name === "artefact")!;
  const devices = artefact.package!.devices!;
  assert.equal(artefact.package!.kind, "full");
  assert.deepEqual(devices.fields.map(({ cls, min, max }) => ({ cls, min, max })), [{ cls: 0, min: 0, max: 1 }, { cls: 0, min: 0, max: 1000 }]);
  assert.deepEqual(devices.counts, [
    { of: "count", cls: 0, field: 0, where: [{ field: 0, min: 1, max: 0x7fff_ffff }] },
    { of: "sum", cls: 0, field: 1, where: [] },
    { of: "count", cls: 0, field: 0, where: [{ field: 0, min: 1, max: 1 }] },
  ]);
  // One value of the game, then the counts; alone, a where is "at least one".
  const source = partialGameSource(artefact, []);
  assert.match(source, /api\.field\(\[0, 1, 0, 1\], 4\);\n  api\.field\(\[0, 2, 0, 1000\], 4\);/);
  assert.match(source, /api\.field\(\[0, 0, 0, 1, 0, 1, 2147483647\], 5\);\n  api\.field\(\[1, 0, 1, 0\], 5\);/);
  assert.match(source, /!\(n\.read\(1, 5, n\.read\(0\)\) < n\.read\(0\)\) && !\(n\.read\(0, 7\) > 0\)/);
  assert.match(source, /!\(n\.read\(2, 7, 50\) > 50\) && !\(n\.read\(3, 5, 1\) < 1\)/);
});

test("a count reads at most 4 bytes of numbers up to 2147483647, of a class of devices", async () => {
  await refused(artefacts("", "charged: number({ min: 0, max: 1 }, 0), level: number({ min: 0, max: 100000 }, 0)"),
    /at most 4 bytes .* take 5/);
  await refused(artefacts("", "charged: number({ min: 0, max: 4294967295 }, 0)"), /numbers up to 2147483647/);
  await refused(artefacts(`artefact.on("odd", artefact.state.global.charged.set(0)).precondition(artefact.all.sum(unlocked as never).atLeast(1));`),
    /sum reads a number in the global state of class "artefact"/);
  await refused(artefacts(`artefact.on("wide", artefact.state.global.charged.set(0)).precondition(artefact.all.where(artefact.state.global.charged.isNot(1)));`),
    /where of all is an atLeast, atMost or is test/);
});

test("a count needs a full root, pausedCorrectionsOnly, and a precondition or a guard", async () => {
  await refused(`export const game = defineGame({ state: { global: { unlocked: Flag() } } });
export const artefact = deviceClass({ name: "artefact", state: { local: { n: number({ min: 0, max: 1 }, 0) } } });
artefact.on("x", artefact.state.local.n.set(1)).precondition(artefact.all.count().atLeast(2));
export default definePackage({ root: "partial", classes: [artefact] });`, /global state of class "artefact", which has none/);
  await refused(`export const game = defineGame({});
export const artefact = deviceClass({ name: "artefact", state: { global: { n: number({ min: 0, max: 1 }, 0) } } });
artefact.on("x", artefact.state.global.n.set(1)).precondition(artefact.all.count().atLeast(2), artefact.state.global.n.set(0));
export default definePackage({ root: "full", corrections: "liveCorrections", classes: [artefact] });`,
  /count of devices \(all\) needs corrections: "pausedCorrectionsOnly"/);
  await refused(artefacts(`artefact.on("after", artefact.state.global.charged.set(0)).postcondition(artefact.all.count().atLeast(1));`),
    /postcondition of event "after" tests a count of devices/);
  await builds(artefacts(`artefact.on("seen", guards().when(artefact.all.count().atLeast(3), artefact.state.global.charged.set(0)));`));
});
