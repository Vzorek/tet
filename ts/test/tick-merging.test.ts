import assert from "node:assert/strict";
import { mkdtemp, readdir, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildNativeGame } from "../analysis/native-game.js";

// tet/docs/neighborhood-interactions.md#tick-merging: the package carries each tick's merge bound; a device merges
// consecutive identical firings with no verifier proof.

const here = dirname(fileURLToPath(import.meta.url));
const authoring = join(here, "../../native/authoring.js");
const ghostbuster = join(here, "../../native/ghostbuster");

/** The build's error messages and the generated logic of every class. */
async function build(project: string): Promise<{ errors: string[]; logic: string }> {
  const out = await mkdtemp(join(tmpdir(), "tet-merging-out-"));
  try {
    const result = await buildNativeGame(project, out, { backend: "runtime", timeoutMs: 2_000 });
    const errors = result.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
      .map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n"));
    const files = (await readdir(out)).filter(name => name.endsWith(".js") && !name.startsWith("adapter-"));
    const logic = (await Promise.all(files.map(name => readFile(join(out, name), "utf8")))).join("\n");
    return { errors, logic };
  } finally { await rm(out, { recursive: true, force: true }); }
}

async function buildSource(source: string) {
  const dir = await mkdtemp(join(tmpdir(), "tet-merging-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "game.ts"), source);
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    return await build(join(dir, "tsconfig.json"));
  } finally { await rm(dir, { recursive: true, force: true }); }
}

test("ghostbuster: each tick's period and merge bound are in the package, and no proof is asked", async () => {
  const { errors, logic } = await build(join(ghostbuster, "tsconfig.json"));
  assert.deepEqual(errors, []);
  const pack = logic.split("// Generated executable partial-root game").find(part => /api\.physical\(/.test(part))!;
  assert.doesNotMatch(pack, /api\.mergeable/);
  assert.deepEqual([...pack.matchAll(/api\.tick\((\d+), (\d+), (\d+)\);/g)].map(match => match.slice(1).map(Number)),
    [[4, 1000, 10_000], [5, 1000, 10_000], [6, 1000, 10_000], [7, 1000, 10_000]]);
});

/** Ticks of a game with a full root that reconciles always: local, global-writing and random-drawing. */
const alwaysTicks = `import { definePackage, DeviceClass, object,
  local, global, physical, random, seconds } from ${JSON.stringify(authoring)};
export const house = new DeviceClass("house", { state: object({ n: local.number({ min: 0, max: 1 }, 0) }) },
  { singleton: true });
export const pack = new DeviceClass("pack", {
  physical: object({ trigger: physical.Flag() }),
  state: object({
    charge: local.number({ min: 0, max: 1000 }, 500),
    score: global.number({ min: 0, max: 1000 }, 0),
    luck: local.number({ min: 0, max: 100 }, 0),
    rest: local.number({ min: 0, max: 1 }, 0),
  }),
});
pack.tick("drain", seconds(1), pack.state.charge.atLeast(1), pack.state.charge.subtractClamped(1));
pack.tick("idle", seconds(1), pack.physical.trigger.atMost(0), pack.state.rest.set(1));
pack.tick("fire", seconds(1), pack.physical.trigger.atLeast(1), pack.state.score.addClamped(1));
const dice = random.capture({ roll: random.u32(0, 100) });
pack.tick("gamble", seconds(1), dice, pack.state.luck.atMost(100), pack.state.luck.set(dice.roll));
export default definePackage({ root: "full", remoteReconciliation: "always", allowPause: true,
  pausedEvents: "discard",
  classes: [house, pack] });
`;

test("a tick, which has no merge action, is refused under remoteReconciliation \"always\"", async () => {
  const always = await buildSource(alwaysTicks);
  assert.equal(always.errors.length, 4);
});
