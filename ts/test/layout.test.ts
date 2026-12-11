import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { readDeviceClasses } from "../analysis/device-class.js";
import { formatLayout, layoutOf } from "../analysis/layout.js";
import { buildGame, runGameDefinition } from "../analysis/game-build.js";
import type { GameModel } from "../analysis/game-model.js";
import { formatDiagnostic } from "../analysis/project.js";
import { partialGameSource, runtimeGameSource } from "../analysis/runtime-game.js";

// docs/storage.md: widths from ranges, device id fields, offsets and the 256 B budget.

const here = dirname(fileURLToPath(import.meta.url));
const authoring = join(here, "../../games/authoring.d.ts");

/** A partial-root game of a dock and a player around `body`, which may use every authoring name. */
function game(body: string, root = "partial"): string {
  return `import { definePackage, defineGame, deviceClass, event, all, sequence, transaction, self, guards, Flag, KeyedCounter, device, number } from ${JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"))};
export const dock = deviceClass({ name: "dock", state: {
  local: { stock: number({ min: 0, max: 100_000 }, 100) },
  neighborhood: {
    open: Flag(),
    owner: device(),
  },
} });
export const player = deviceClass({ name: "player", state: { local: {
  level: number({ min: 0, max: 255 }, 0),
  steps: number({ min: 0, max: 256 }, 0),
  coins: number({ min: 0, max: 65_536 }, 0),
  free: number(0),
  raised: Flag(),
  station: device(),
} } });
${body}
export default definePackage({ classes: [dock, player], root: "${root}" });
`;
}

/** The device classes of `source`, or the build's error messages. */
async function read(source: string): Promise<{ games?: GameModel[]; errors: string[] }> {
  const dir = await mkdtemp(join(tmpdir(), "tet-layout-"));
  try {
    const file = join(dir, "game.ts");
    await writeFile(file, source);
    const program = ts.createProgram([file], { strict: true, noEmit: true, target: ts.ScriptTarget.ES2022,
      module: ts.ModuleKind.NodeNext, skipLibCheck: true });
    const types = ts.getPreEmitDiagnostics(program).map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n"));
    if (types.length) return { errors: types };
    const diagnostics: ts.Diagnostic[] = [];
    try {
      const games = readDeviceClasses(await runGameDefinition(program, [authoring]), diagnostics);
      return { games, errors: diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
        .map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n")) };
    } catch (error) {
      return { errors: [(error as Error).message] };
    }
  } finally { await rm(dir, { recursive: true, force: true }); }
}

const named = (games: GameModel[], name: string) => games.find(item => item.classInfo?.name === name)!;

test("a field's width follows its range; fields pack in declaration order, then own components", async () => {
  const { games, errors } = await read(game(`
player.onEnter(dock.touch, (self, at) => [self.state.local.station.set(at.id), self.state.local.raised.raise()]);`));
  assert.deepEqual(errors, []);
  const layout = layoutOf(named(games!, "player"), true);
  assert.deepEqual(layout.entries.map(({ name, width, offset }) => [name, width, offset]), [
    ["coins", 4, 0], ["free", 4, 4], ["level", 1, 8], ["station", 6, 9], ["steps", 2, 15], ["raised", 1, 17],
  ]);
  assert.equal(layout.bytes, 18);
  assert.equal(formatLayout("player", layout).split("\n")[0], "class player: 18 of 256 B");

  // The package carries each field's width and offset last, and a component's; a monotonic field outside the state
  // has width 0.
  const source = partialGameSource(named(games!, "player"), []);
  assert.match(source, /api\.field\(\[3,0,4294967295,0,0,0,\d+,0,0,1,6,9\]\);/, "station: an id, 6 B at 9");
  assert.match(source, /api\.field\(\[2,0,255,0,0,0,\d+,0,0,1,1,8\]\);/, "level: a u8 at 8");
  assert.match(source, /api\.target\(\[0,0,1,0,0,0,\d+,0,0,1,1,17\]/, "raised: a component of 1 B at 17");
  const dockSource = runtimeGameSource(named(games!, "dock"));
  assert.match(dockSource, /api\.target\(\[0,0,1,0,0,0,\d+,0,0,2,0,0\]/, "a full root keeps a Flag in its ledger");
});

test("a device id field: set from a binding, self, a counterpart or an input; compared only for equality", async () => {
  const { games, errors } = await read(game(`
player.onEnter(dock.touch, (self, at) => guards().when(all(self.state.local.station.isNot(at.id), at.state.owner.atLeast(0) as never),
  self.state.local.station.set(at.id)));`));
  assert.ok(errors.length, "a bound neighbor's device id is no number to test with atLeast");

  const built = await read(game(`
const card = player.input("claim", { host: event.device() });
player.onEnter(dock.touch, (self, at) => guards().when(self.state.local.station.isNot(at.id), self.state.local.station.set(at.id)));
player.on(card, player.state.local.station.set(card.host)).precondition(player.state.local.station.absent());
player.on("mine", player.state.local.station.clear())
  .precondition(all(player.state.local.station.present(), player.state.local.station.is(self.id) as never));
const buy = dock.far;
player.on("buy", transaction({ onPart: "loss" }).move(player.state.local.coins, dock.state.local.stock, 1)
  .error(player.state.local.station.set(buy.id)).response(dock.state.neighborhood.owner.set(player.id)))
  .precondition(all(buy, player.state.local.coins.atLeast(1)));`));
  assert.deepEqual(built.errors, []);
  const player = named(built.games!, "player");
  const source = partialGameSource(player, []);
  assert.match(source, /return n\.read\(3\) !== n\.capture\(1, 0\);/, "isNot: a recorded id");
  assert.match(source, /return n\.read\(3\) === 0;/, "absent");
  assert.match(source, /return n\.read\(3\) !== 0 && n\.read\(3\) === n\.self\(\);/, "present and is self");
  assert.match(source, /n\.set\(3, 0\);/, "clear");
  assert.match(source, /n\.set\(3, n\.counterpart\(\)\);/, "the initiator keeps the id of a neighbor that did not agree");
  const dockSource = partialGameSource(named(built.games!, "dock"), []);
  assert.match(dockSource, /n\.set\(\d, n\.counterpart\(\)\);/, "the responder keeps its counterpart's id");
  assert.equal(player.operations.find(item => item.name === "claim")!.captures![0]!.id, true, "event.device() is an id");
});

test("a bound neighbor's device id field is recorded as a device id in six bytes", async () => {
  const built = await read(game(`
player.onEnter(dock.touch, (self, at) => guards().when(all(self.state.local.station.absent(), self.state.local.station.isNot(at.state.owner)),
  self.state.local.station.set(at.state.owner)));`));
  assert.deepEqual(built.errors, []);
  const player = named(built.games!, "player");
  const owner = player.operations.find(item => item.key === "enter_dock")!.captures!.find(item => item.name === "state.owner")!;
  assert.deepEqual([owner.id, owner.count, owner.payloadWord], [true, 1, 2], "after the binding's id");
  const source = partialGameSource(player, []);
  assert.match(source, /api\.observe\(1, 2, 0, 281474976710655, 5, 65538, 0, 1\);/,
    "the read declares 2⁴⁸ − 1, marking a device id");
  assert.match(source, /n\.set\(3, n\.capture\(2, 0\)\);/, "the field takes the whole id");
  // Aggregates take numbers.
  const errors = (await read(game(`
player.on("loud", player.state.local.level.set(1)).precondition(dock.near.max(dock.state.neighborhood.owner as never).atLeast(1));`))).errors.join("\n");
  assert.match(errors, /max reads numbers; "owner" is a device id field/);
});

test("the build refuses a device id used as a number, and a number used as an id", async () => {
  const errors = async (body: string) => (await read(game(body))).errors.join("\n");
  assert.match(await errors(`player.onEnter(dock.touch, (self, at) => self.state.local.free.add(at.id as never));`),
    /A device id is no number: it only sets or is compared with a device field/);
  assert.match(await errors(`player.on("me", player.state.local.free.set(self.id));`),
    /A device id is no number/);
  assert.match(await errors(`player.on("set", player.state.local.station.set(5 as never));`),
    /A device id comes from a neighbor binding's id/);
  assert.match(await errors(`player.on("copy", player.state.local.station.set(player.state.local.level as never));`),
    /A device id comes from/);
  assert.ok((await read(game(`player.on("set", player.state.local.station.set(5));`))).errors.length,
    "the authoring types refuse a number as an id");
  assert.match(await errors(`player.on("total", player.state.local.station.atLeast(1));`), /atLeast/);
});

test("the runtime build refuses a class over the 256 B budget, and prints each class's layout", async () => {
  const temp = await mkdtemp(join(tmpdir(), "tet-layout-build-"));
  try {
    await writeFile(join(temp, "package.json"), '{"type":"module"}');
    const config = join(temp, "tsconfig.json");
    await writeFile(config, JSON.stringify({
      compilerOptions: { strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true },
      include: ["game.ts"],
    }));
    // A param u8, 30 ids and a u8 take 182 B; each KeyedCounter of 16 slots the player contributes to adds its own 64 B.
    const build = async (counters: number) => {
      const fields = Array.from({ length: 30 }, (_, i) => `d${String(i).padStart(2, "0")}: device()`);
      const keyed = Array.from({ length: counters }, (_, i) => `k${i}: KeyedCounter("team", teams)`);
      await writeFile(join(temp, "game.ts"), `
        import { definePackage, defineGame, deviceClass, sequence, setup, Flag, KeyedCounter, device, number } from ${JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"))};
        const teams = { values: { ${Array.from({ length: 16 }, (_, i) => `t${i}: ${i}`).join(", ")} } } as const;
        export const game = defineGame({ state: { global: { ${keyed.join(", ")} } } });
        export const player = deviceClass({
          name: "player",
          params: { team: setup.number({ min: 0, max: 15 }, teams) },
          state: { local: { n: number({ min: 0, max: 9 }, 0), ${fields.join(", ")} } },
        });
        player.on("tap",
          sequence(player.state.local.n.add(1), ${Array.from({ length: counters }, (_, i) => `game.state.global.k${i}.add(0, 1)`).join(", ")}))
          .precondition(player.state.local.n.atMost(8));
        export default definePackage({ root: "partial", classes: [player] });
      `);
      const result = await buildGame(config, join(temp, `out-${counters}`), { resourceLimit: 0 });
      return { result, report: result.diagnostics.map(diagnostic => formatDiagnostic(diagnostic, temp)).join("") };
    };
    const fits = await build(1);
    assert.ok(fits.result.files.length > 0, fits.report);
    assert.match(fits.result.layouts!, /class player: 246 of 256 B\n {4}0  1 B team\n {4}1  6 B d00\n/);
    assert.match(fits.result.layouts!, /\n {2}181  1 B n\n {2}182 64 B k0 \(component\)/);
    const over = await build(2);
    assert.deepEqual(over.result.files, []);
    assert.match(over.report, /error GAME1005: Class player's state takes 310 B; a device holds at most 256 B/);
  } finally {
    await rm(temp, { recursive: true, force: true });
  }
});

test("the verifier takes a u8 field over its range", async () => {
  const temp = await mkdtemp(join(tmpdir(), "tet-layout-verify-"));
  try {
    await writeFile(join(temp, "package.json"), '{"type":"module"}');
    const config = join(temp, "tsconfig.json");
    await writeFile(config, JSON.stringify({
      compilerOptions: { strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true },
      include: ["game.ts"],
    }));
    const build = async (guard: number) => {
      await writeFile(join(temp, "game.ts"), `
        import { definePackage, defineGame, deviceClass, Flag, KeyedCounter, device, number } from ${JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"))};
        export const player = deviceClass({ name: "player", state: { local: { n: number({ min: 0, max: 255 }, 0) } } });
        player.on("tap", player.state.local.n.add(1)).precondition(player.state.local.n.atMost(${guard}));
        export default definePackage({ root: "partial", classes: [player] });
      `);
      const result = await buildGame(config, join(temp, `out-${guard}`));
      return result.verification!.find(item => item.operation === "tap")!;
    };
    // A u8 field ranges over 0..255: atMost(255) always holds, atMost(254) does not; the add stays in range either way.
    const below = await build(254), top = await build(255);
    assert.equal(below.predicateAlwaysTrue.status, "disproven");
    assert.equal(top.predicateAlwaysTrue.status, "proven");
    assert.equal(below.invariantPreservation.status, "proven");
    assert.equal(top.invariantPreservation.status, "proven", "add(1) at 255 fails the action rather than wrapping");
  } finally {
    await rm(temp, { recursive: true, force: true });
  }
});

test("the build lays a class out in bytes, in name order, and prints it", async () => {
  const temp = await mkdtemp(join(tmpdir(), "tet-layout-widths-"));
  try {
    const result = await buildGame(join(here, "../../games/widths/tsconfig.json"), temp, { resourceLimit: 0 });
    assert.equal(result.files.length, 3, result.diagnostics.map(diagnostic => formatDiagnostic(diagnostic)).join(""));
    // Fields in name order, as the build sorts them: host, large, medium, owner, small. bayou_js_tests' widths::run runs it.
    assert.equal(result.layouts, ["class player: 19 of 256 B", "    0  6 B host", "    6  4 B large", "   10  2 B medium",
      "   12  6 B owner", "   18  1 B small", "class game: 0 of 256 B"].join("\n"));
  } finally {
    await rm(temp, { recursive: true, force: true });
  }
});
