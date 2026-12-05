import assert from "node:assert/strict";
import { mkdtemp, readdir, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildNativeGame } from "../analysis/native-game.js";
import type { ScopedOperationVerification } from "../analysis/scoped-verification.js";

// tet/docs/neighborhood-interactions.md#tick-merging: the verifier's concurrent choice is other devices' operations
// only, games with a partial root run the stability and commutativity queries, and the package carries a mergeable
// flag per event and each tick's merge bound.

const here = dirname(fileURLToPath(import.meta.url));
const authoring = join(here, "../../native/authoring.js");
const ghostbuster = join(here, "../../native/ghostbuster");

/** The build's verification by `class.operation`, its error messages, and the generated logic of every class. */
async function build(project: string): Promise<{ byName: Map<string, ScopedOperationVerification>; errors: string[];
  logic: string }> {
  const out = await mkdtemp(join(tmpdir(), "tet-merging-out-"));
  try {
    const result = await buildNativeGame(project, out, { backend: "runtime", timeoutMs: 2_000 });
    const errors = result.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
      .map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n"));
    const byName = new Map((result.verification ?? []).map(item => [`${item.deviceClass}.${item.operation}`, item]));
    const files = (await readdir(out)).filter(name => name.endsWith(".js") && !name.startsWith("adapter-"));
    const logic = (await Promise.all(files.map(name => readFile(join(out, name), "utf8")))).join("\n");
    return { byName, errors, logic };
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

const status = (item: ScopedOperationVerification | undefined) =>
  [item?.preconditionStability.status, item?.commutativity.status, item?.mergeable];

test("ghostbuster: every pack event is stable and commuting; the flag and the merge bound are in the package", async () => {
  const { byName, errors, logic } = await build(join(ghostbuster, "tsconfig.json"));
  assert.deepEqual(errors, []);
  // Local-only ticks merge; fire contributes to the base's shots, alarm sends a request and buy starts a transaction:
  // outward effects.
  for (const name of ["drain", "recharge", "idle", "check"]) {
    assert.deepEqual(status(byName.get(`pack.${name}`)), ["proven", "proven", true], name);
  }
  for (const name of ["fire", "alarm", "buy"]) assert.deepEqual(status(byName.get(`pack.${name}`)), ["proven", "proven", false], name);
  assert.deepEqual(status(byName.get("pack.on storm")), ["proven", "proven", false], "a reaction is no event");
  assert.deepEqual(status(byName.get("base.warn")), ["proven", "proven", false], "a request rule is no event");

  // Event codes in name order: alarm 1, buy 2, check 3, drain 4, fire 5, idle 6, recharge 7.
  const pack = logic.split("// Generated executable partial-root game").find(part => /api\.physical\(/.test(part))!;
  assert.deepEqual([...pack.matchAll(/api\.mergeable\((\d+)\);/g)].map(match => Number(match[1])), [3, 4, 6, 7]);
  assert.match(pack, /case 7:\n.*\n      n\.addClamped\(\d+, 10\);/, "recharge adds with a clamp, and still merges");
  assert.deepEqual([...pack.matchAll(/api\.tick\((\d+), (\d+), (\d+)\);/g)].map(match => match.slice(1).map(Number)),
    [[4, 1000, 10_000], [5, 1000, 10_000], [6, 1000, 10_000], [7, 1000, 10_000]]);
});

/** A class with a scheduled event, in a game with a partial root or a full one that reconciles always. */
const scheduled = (root: "partial" | "full") => `import { definePackage, DeviceClass, object, local, environment, all, due,
  sequence, seconds } from ${JSON.stringify(authoring)};
export const base = new DeviceClass("base", { state: object({ hits: environment.GCounter() }) }, { singleton: true });
export const player = new DeviceClass("player", { state: object({
  rings: local.number({ min: 0, max: 1000 }, 0), left: local.number({ min: 0, max: 3 }, 0),
}) });
const arm = sequence(player.state.left.set(3), player.schedule("ring", seconds(5)));
player.registerEvent("arm", player.state.left.atMost(0), arm${root === "full" ? ", arm" : ""});
const ring = sequence(player.state.left.subtract(1), player.state.rings.add(1));
player.registerEvent("ring", all(due(), player.state.left.atLeast(1)), ring${root === "full" ? ", ring" : ""});
player.registerEvent("hit", base.state.hits.atLeast(3), player.state.rings.add(1)${root === "full" ? ", player.state.rings.add(1)" : ""});
export default definePackage({ root: "${root}"${root === "full" ? ', remoteReconciliation: "always"' : ""}, classes: [base, player] });
`;

test("a due() guard over the device's own due field is stable in a game with a partial root, not with a full one", async () => {
  const partial = await buildSource(scheduled("partial"));
  assert.deepEqual(partial.errors, []);
  // Only other devices' operations are concurrent: nothing but the LVar the hit reads, which only grows.
  assert.deepEqual(status(partial.byName.get("player.ring")), ["proven", "proven", true]);
  assert.deepEqual(status(partial.byName.get("player.arm")), ["proven", "proven", true]);
  assert.deepEqual(status(partial.byName.get("player.hit")), ["proven", "proven", true]);

  // Under remoteReconciliation "always" a full root may send any of the class's operations down into the device's
  // history: another ring, or an arm that reschedules, still changes the due field between two of the device's own events.
  const source = scheduled("full").replace(
    `export const base = new DeviceClass("base", { state: object({ hits: environment.GCounter() }) }, { singleton: true });`,
    `export const base = new DeviceClass("base", { state: object({ n: local.number({ min: 0, max: 1 }, 0) }) }, { singleton: true });`,
  ).replace(/player\.registerEvent\("hit".*\n/, "");
  const full = await buildSource(source);
  assert.deepEqual(full.errors, []);
  assert.equal(full.byName.get("player.ring")!.preconditionStability.status, "disproven");
  assert.equal(full.byName.get("player.ring")!.replayed, true);
  assert.equal(full.byName.get("player.ring")!.mergeable, false, "the root may send down what changes the due field");

  // Under "never" (the default) nothing reaches the device's history but its own events: local fields have one writer,
  // as under a partial root, and the verifier allows merging.
  const final = await buildSource(source
    .replace(', remoteReconciliation: "always"', "")
    .replace(/, arm\)/, ")").replace(/, ring\)/, ")"));
  assert.deepEqual(final.errors, []);
  assert.deepEqual(status(final.byName.get("player.ring")), ["proven", "proven", true]);
  assert.equal(final.byName.get("player.ring")!.replayed, false);
});

/** Ticks of a game with a full root under `reconciliation`: local, global-writing and random-drawing. */
const fullTicks = (reconciliation: "never" | "duringPause" | "always") => `import { definePackage, DeviceClass, object,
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
export default definePackage({ root: "full", remoteReconciliation: "${reconciliation}", allowPause: true,
  pausedEvents: "discard",
  classes: [house, pack] });
`;

test("under a full root a tick merges by the verifier's result, unless it writes global state or draws at random", async () => {
  // "never": single writer, as under a partial root.
  const never = await buildSource(fullTicks("never"));
  assert.deepEqual(never.errors, []);
  assert.deepEqual(status(never.byName.get("pack.drain")), ["proven", "proven", true]);
  assert.deepEqual(status(never.byName.get("pack.idle")), ["proven", "proven", true]);
  // A global write is a tentative part the root judges per firing; a random draw is seeded by its operation's identity.
  assert.equal(never.byName.get("pack.fire")!.mergeable, false, "a global write is outward");
  assert.equal(never.byName.get("pack.gamble")!.mergeable, false, "a random draw is not merged");
  assert.match(never.logic, /api\.tick\(1, 1000, 10000\);\n  api\.mergeable\(1\);/, "the Bayou logic registers the flag");

  // "duringPause": the root may send any of the class's operations down while paused; each tick is replayed against
  // them and merges by that result. drain's guard reads what another operation may lower; idle's reads nothing of it.
  const paused = await buildSource(fullTicks("duringPause"));
  assert.deepEqual(paused.errors, []);
  assert.equal(paused.byName.get("pack.drain")!.replayed, true);
  assert.equal(paused.byName.get("pack.drain")!.mergeable, false, "another operation may empty the charge");
  assert.deepEqual(status(paused.byName.get("pack.idle")), ["proven", "proven", true]);

  // "always": every event needs a merge action, which a tick cannot have, and an event with one never merges under a
  // full root: a merged run is late as a whole, so its firings could take a path they would not have taken alone.
  const always = await buildSource(fullTicks("always"));
  assert.equal(always.errors.length, 4, "no tick is accepted under \"always\"");
});
