import assert from "node:assert/strict";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { runGameDefinition } from "../analysis/game-build.js";
import { readDeviceClasses } from "../analysis/device-class.js";
import type { GameModel } from "../analysis/game-model.js";
import { lateAloneWarnings } from "../analysis/late-alone.js";
import { encodeRuntimePackage, type RuntimePackage } from "../analysis/runtime-package.js";

// docs/sessions.md#late-entries: the `late` settings of a package and of its timeline events, and the warning when
// "atItsTimeIfAlone" will rarely place an entry at its time.

const here = dirname(fileURLToPath(import.meta.url));
const authoring = join(here, "../../games/authoring.d.ts");

/** A partial-root game of a farm and a scout around `body`, with `options` for its package. */
function game(body: string, options = "", storm = "") {
  return `import { definePackage, defineGame, deviceClass, event, number, transaction } from ${JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"))};
export const game = defineGame({ state: { local: { calls: number({ min: 0, max: 100 }, 0) } } });
export const storm = game.timelineEvent("storm", { on: event.u32(0, 1) }${storm});
game.on("storm", storm.send({ on: 1 }));
export const farm = deviceClass({ name: "farm", state: {
  local: { grain: number({ min: 0, max: 100 }, 0) },
  neighborhood: { flag: number({ min: 0, max: 1 }, 0) },
} });
${body}
export default definePackage({ root: "partial", classes: [farm${body.includes("export const shop") ? ", shop" : ""}]${options} });
`;
}

/** The device classes of `source`; fails on any error of the build. */
async function read(source: string): Promise<GameModel[]> {
  const dir = await mkdtemp(join(tmpdir(), "tet-late-"));
  try {
    const file = join(dir, "game.ts");
    await writeFile(file, source);
    const program = ts.createProgram([file], { strict: true, noEmit: true, target: ts.ScriptTarget.ES2022,
      module: ts.ModuleKind.NodeNext, skipLibCheck: true });
    const types = ts.getPreEmitDiagnostics(program).map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n"));
    assert.deepEqual(types, []);
    const diagnostics: ts.Diagnostic[] = [];
    const games = readDeviceClasses(await runGameDefinition(program, [authoring]), diagnostics);
    assert.deepEqual(diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
      .map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n")), []);
    assert.ok(games);
    return games;
  } finally { await rm(dir, { recursive: true, force: true }); }
}

const warnings = (games: GameModel[]) =>
  lateAloneWarnings(games, games[0].package?.latePause, games[0].package?.timelineEvents ?? []).map(item => item.message);

test("late settings: the pause's on the package, each timeline event's on its declaration", async () => {
  const games = await read(game(`farm.every(1000, farm.state.local.grain.add(1)).precondition(farm.state.local.grain.atMost(99));`,
    `, late: { pause: "atItsTimeIfAlone" }`, `, { late: "atItsTime" }`));
  assert.equal(games[0].package?.latePause, "atItsTimeIfAlone");
  assert.equal(games[0].package?.timelineEvents?.find(item => item.name === "storm")?.late, "atItsTime");
  const plain = await read(game(`farm.on("harvest", farm.state.local.grain.add(1)).precondition(farm.state.local.grain.atMost(99));`));
  assert.equal(plain[0].package?.latePause, undefined);
  assert.equal(plain[0].package?.timelineEvents?.find(item => item.name === "storm")?.late, undefined);
});

test("a tick that changes a neighborhood field: atItsTimeIfAlone will almost never place an entry", async () => {
  const games = await read(game(`farm.every(1000, farm.state.neighborhood.flag.set(1));
farm.on("harvest", farm.state.local.grain.add(1)).precondition(farm.state.local.grain.atMost(99));`,
  `, late: { pause: "atItsTimeIfAlone" }`, `, { late: "atItsTimeIfAlone" }`));
  const found = warnings(games);
  assert.equal(found.length, 1);
  assert.match(found[0], /^Class farm: late "atItsTimeIfAlone" of the pause and "storm" will almost never place it at its time/);
  assert.match(found[0], /changes neighborhood field "flag"/);
  assert.match(found[0], /or use late "atItsTime"\.$/);
});

test("a button that changes a neighborhood field: a stretch with a press counts whole", async () => {
  const games = await read(game(`farm.on("raise", farm.state.neighborhood.flag.set(1));
farm.every(1000, farm.state.local.grain.add(1)).precondition(farm.state.local.grain.atMost(99));`,
  "", `, { late: "atItsTimeIfAlone" }`));
  const found = warnings(games);
  assert.equal(found.length, 1);
  assert.match(found[0], /^Class farm: under late "atItsTimeIfAlone" of "storm", one raise .* in a stretch makes it count whole/);
  assert.doesNotMatch(found[0], /almost never/);
});

test("a neighborhood field other classes read only in a transaction's message: the warning suggests making it local", async () => {
  // A message passes a local field on as well; a field no resident reads over the radio need not be in the beacon.
  const body = (radio: string) => `export const shop = deviceClass({ name: "shop", state: { local: { seen: number({ min: 0, max: 1 }, 0) } } });
farm.on("raise", farm.state.neighborhood.flag.set(1));
const tell = transaction({ onPart: "assumeFailed", offer: { flag: farm.state.neighborhood.flag } });
farm.on("tell", tell.response(shop.state.local.seen.set(tell.offer.flag))).precondition(shop.near);
${radio}`;
  const [only] = warnings(await read(game(body(""), "", `, { late: "atItsTimeIfAlone" }`)));
  assert.match(only, /changes neighborhood field "flag" \(other classes read it only through a transaction's message, which passes a local field on too: make it local\)/);
  // A shop that also reads the flag over the radio: it stays in the beacon, and no such advice.
  const [heard] = warnings(await read(game(body(`shop.on("look", shop.state.local.seen.set(1)).precondition(farm.near.where(farm.state.neighborhood.flag.atLeast(1)));`),
    "", `, { late: "atItsTimeIfAlone" }`)));
  assert.match(heard, /changes neighborhood field "flag", which involves others/);
});

test("a class whose only events are onEnter and onLeave: named, as they involve others by nature", async () => {
  const games = await read(game(`farm.onEnter(farm, () => [farm.state.local.grain.add(1)]);`,
    `, late: { pause: "atItsTimeIfAlone" }`));
  const found = warnings(games);
  assert.equal(found.length, 1);
  assert.match(found[0], /its only events are onEnter and onLeave/);
});

test("no warning: own events change only local fields, or the setting is not atItsTimeIfAlone", async () => {
  const local = `farm.every(1000, farm.state.local.grain.add(1)).precondition(farm.state.local.grain.atMost(99));
farm.on("harvest", farm.state.local.grain.add(1)).precondition(farm.state.local.grain.atMost(99));`;
  assert.deepEqual(warnings(await read(game(local, `, late: { pause: "atItsTimeIfAlone" }`))), []);
  const loud = `farm.every(1000, farm.state.neighborhood.flag.set(1));`;
  assert.deepEqual(warnings(await read(game(loud, `, late: { pause: "atItsTime" }`, `, { late: "atItsTime" }`))), []);
  assert.deepEqual(warnings(await read(game(loud))), []);
});

test("the package carries the late pause in its pause byte and late timeline events after its schedule", () => {
  const empty: RuntimePackage = { name: "late", revision: 1, requiredRoot: "partial", keys: [], environment: [],
    classes: [{ name: "farm", root: false, ownerScoped: true, requiredKeys: [], logic: "L" }], adapters: [] };
  const plain = encodeRuntimePackage(empty);
  const late = encodeRuntimePackage({ ...empty, latePause: "atItsTime", lateEvents: [{ type: 1, late: "atItsTimeIfAlone" }] });
  const pauseAt = 1 + 2 + 2 + "late".length + 4;
  assert.equal(plain[pauseAt], 0);
  assert.equal(late[pauseAt], 2 << 3);
  assert.deepEqual([...plain.slice(-1)], [0]);
  assert.deepEqual([...late.slice(-3)], [1, 1, 1]);
});
