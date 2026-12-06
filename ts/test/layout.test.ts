import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { readDeviceClasses } from "../analysis/device-class.js";
import { formatLayout, layoutOf } from "../analysis/layout.js";
import { buildNativeGame } from "../analysis/native-game.js";
import type { NativeGame } from "../analysis/native-model.js";
import { formatDiagnostic } from "../analysis/project.js";
import { partialGameSource, runtimeGameSource } from "../analysis/runtime-game.js";

// tet/docs/state-layout.md: widths from ranges, device id fields, offsets and the 256 B budget.

const here = dirname(fileURLToPath(import.meta.url));
const authoring = join(here, "../../native/authoring.d.ts");

/** A partial-root game of a dock and a player around `body`, which may use every authoring name. */
function game(body: string, root = "partial"): string {
  return `import { definePackage, DeviceClass, object, local, neighborhood, environment, event, neighbor, present, all,
  sequence, transaction, self } from ${JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"))};
export const dock = new DeviceClass("dock", { state: object({
  open: neighborhood.Flag(),
  owner: neighborhood.device(),
  stock: local.number({ min: 0, max: 100_000 }, 100),
}) });
export const player = new DeviceClass("player", { state: object({
  level: local.number({ min: 0, max: 255 }, 0),
  steps: local.number({ min: 0, max: 256 }, 0),
  coins: local.number({ min: 0, max: 65_536 }, 0),
  free: local.number(0),
  raised: local.Flag(),
  station: local.device(),
}) });
${body}
export default definePackage({ classes: [dock, player], root: "${root}" });
`;
}

/** The device classes of `source`, or the build's error messages. */
async function read(source: string): Promise<{ games?: NativeGame[]; errors: string[] }> {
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
      const games = readDeviceClasses(program, [authoring], diagnostics);
      return { games, errors: diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
        .map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n")) };
    } catch (error) {
      return { errors: [(error as Error).message] };
    }
  } finally { await rm(dir, { recursive: true, force: true }); }
}

const named = (games: NativeGame[], name: string) => games.find(item => item.classInfo?.name === name)!;

test("a field's width follows its range; fields pack in declaration order, then own components", async () => {
  const { games, errors } = await read(game(`
const at = neighbor(dock, { range: "touch" });
player.onEnter("arrive", at, sequence(player.state.station.set(at.id), player.state.raised.raise()));`));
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
const at = neighbor(dock, { range: "touch" });
player.onEnter("arrive", at, all(player.state.station.isNot(at.id), at.state.owner.atLeast(0) as never),
  player.state.station.set(at.id));`));
  assert.ok(errors.length, "a bound neighbor's device id is no number to test with atLeast");

  const built = await read(game(`
const at = neighbor(dock, { range: "touch" });
const card = event.capture({ host: event.device() });
player.onEnter("arrive", at, player.state.station.isNot(at.id), player.state.station.set(at.id));
player.registerEvent("claim", card, player.state.station.absent(), player.state.station.set(card.host));
player.registerEvent("mine", all(player.state.station.present(), player.state.station.is(self.id) as never),
  player.state.station.clear());
const sale = transaction("sale", { initiator: player, responder: dock, onPart: "loss" });
sale.move(player.state.coins, dock.state.stock, 1);
sale.respond(dock.state.owner.set(sale.counterpart));
const buy = neighbor(dock);
player.registerEvent("buy", buy, all(present(buy), player.state.coins.atLeast(1)), sale.start(buy));`));
  assert.deepEqual(built.errors, []);
  const player = named(built.games!, "player");
  const source = partialGameSource(player, []);
  assert.match(source, /return n\.read\(3\) !== n\.capture\(1, 0\);/, "isNot: a recorded id");
  assert.match(source, /return n\.read\(3\) === 0;/, "absent");
  assert.match(source, /return n\.read\(3\) !== 0 && n\.read\(3\) === n\.self\(\);/, "present and is self");
  assert.match(source, /n\.set\(3, 0\);/, "clear");
  assert.match(source, /self: api\.self/);
  assert.doesNotMatch(source, /counterpart: api\.counterpart/, "only the class that uses it");
  const dockSource = partialGameSource(named(built.games!, "dock"), []);
  assert.match(dockSource, /n\.set\(\d, n\.counterpart\(\)\);/, "the responder keeps its counterpart's id");
  assert.equal(player.operations.find(item => item.name === "claim")!.captures![0]!.id, true, "event.device() is an id");
});

test("a bound neighbor's device id field is recorded as a device id in six bytes", async () => {
  const built = await read(game(`
const at = neighbor(dock, { range: "touch" });
player.onEnter("arrive", at, all(player.state.station.absent(), player.state.station.isNot(at.state.owner)),
  player.state.station.set(at.state.owner));`));
  assert.deepEqual(built.errors, []);
  const player = named(built.games!, "player");
  const owner = player.operations.find(item => item.name === "arrive")!.captures!.find(item => item.name === "state.owner")!;
  assert.deepEqual([owner.id, owner.count, owner.payloadWord], [true, 1, 2], "after the binding's id");
  const source = partialGameSource(player, []);
  assert.match(source, /api\.observe\(1, 2, 0, 281474976710655, 5, 65538, 0, 1\);/,
    "the read declares 2⁴⁸ − 1, marking a device id");
  assert.match(source, /n\.set\(3, n\.capture\(2, 0\)\);/, "the field takes the whole id");
  // Aggregates and global reads take numbers.
  const errors = (await read(game(`
const loud = event.capture({ owner: observe.neighborhood.max(dock.state.owner as never) });
player.registerEvent("loud", loud, player.state.level.atMost(0), player.state.level.set(1));`)
    .replace("neighbor, present,", "neighbor, observe, present,"))).errors.join("\n");
  assert.match(errors, /observe\.neighborhood\.max reads numbers; "owner" is a device id field/);
});

test("the build refuses a device id used as a number, and a number used as an id", async () => {
  const errors = async (body: string) => (await read(game(body))).errors.join("\n");
  const at = `const at = neighbor(dock, { range: "touch" });\n`;
  assert.match(await errors(`${at}player.onEnter("arrive", at, player.state.free.add(at.id));`),
    /A device id is no number: it only sets or is compared with a device field/);
  assert.match(await errors(`player.registerEvent("me", player.state.free.set(self.id));`),
    /A device id is no number/);
  assert.match(await errors(`player.registerEvent("set", player.state.station.set(5 as never));`),
    /A device id comes from a neighbor binding's id/);
  assert.match(await errors(`player.registerEvent("copy", player.state.station.set(player.state.level as never));`),
    /A device id comes from/);
  assert.ok((await read(game(`player.registerEvent("set", player.state.station.set(5));`))).errors.length,
    "the authoring types refuse a number as an id");
  assert.match(await errors(`player.registerEvent("total", player.state.station.atLeast(1));`), /atLeast/);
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
    // An info u8, 30 ids and a u8 take 182 B; each KeyedCounter of 16 slots the player contributes to adds its own 64 B.
    const build = async (counters: number) => {
      const fields = Array.from({ length: 30 }, (_, i) => `d${String(i).padStart(2, "0")}: local.device()`);
      const keyed = Array.from({ length: counters }, (_, i) => `k${i}: environment.KeyedCounter("team", teams)`);
      await writeFile(join(temp, "game.ts"), `
        import { definePackage, DeviceClass, object, local, environment, sequence, setup } from ${JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"))};
        const teams = { values: { ${Array.from({ length: 16 }, (_, i) => `t${i}: ${i}`).join(", ")} } } as const;
        export const root = new DeviceClass("root", { state: object({ ${keyed.join(", ")} }) }, { singleton: true });
        export const player = new DeviceClass("player", {
          info: object({ team: local.number({ min: 0, max: 15 }, setup.fromBundle("team", teams)) }),
          state: object({ n: local.number({ min: 0, max: 9 }, 0), ${fields.join(", ")} }),
        });
        player.registerEvent("tap", player.state.n.atMost(8),
          sequence(player.state.n.add(1), ${Array.from({ length: counters }, (_, i) => `root.state.k${i}.add(0, 1)`).join(", ")}));
        export default definePackage({ root: "partial", classes: [root, player] });
      `);
      const result = await buildNativeGame(config, join(temp, `out-${counters}`), { backend: "runtime", timeoutMs: 0 });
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
        import { definePackage, DeviceClass, object, local } from ${JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"))};
        export const player = new DeviceClass("player", { state: object({ n: local.number({ min: 0, max: 255 }, 0) }) });
        player.registerEvent("tap", player.state.n.atMost(${guard}), player.state.n.add(1));
        export default definePackage({ root: "partial", classes: [player] });
      `);
      const result = await buildNativeGame(config, join(temp, `out-${guard}`), { backend: "runtime" });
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

test("the native reference backend lays a class out in bytes and takes device id guards", async () => {
  const temp = await mkdtemp(join(tmpdir(), "tet-layout-native-"));
  try {
    const result = await buildNativeGame(join(here, "../../native/widths/tsconfig.json"), temp, { timeoutMs: 0 });
    assert.equal(result.files.length, 2, result.diagnostics.map(diagnostic => formatDiagnostic(diagnostic)).join(""));
    const header = await readFile(result.files[0], "utf8");
    assert.match(header, /inline constexpr std::size_t state_bytes = 19;/);
    // Fields in name order, as the build sorts them: host, large, medium, owner, small.
    assert.match(header, /\{\.offset = 0u, \.width = 6u\}, \/\/ host\n {4}\{\.offset = 6u, \.width = 4u\}, \/\/ large\n {4}\{\.offset = 10u, \.width = 2u\}, \/\/ medium\n {4}\{\.offset = 12u, \.width = 6u\}, \/\/ owner\n {4}\{\.offset = 18u, \.width = 1u\}, \/\/ small/);
    assert.match(header, /using GameDefinition = Game<5, state_bytes>;/);
    assert.match(header, /\.comparison = Compare::Equal, \.value = 0u, \.self = true\}/, "is(self.id)");
    assert.match(header, /\.comparison = Compare::NotEqual, \.value = 0u, \.capture = 1u, \.element = 0u\}/, "isNot(input)");
    assert.match(header, /\.update = Update::Set, \.value = 0u, \.self = true\}/, "set(self.id)");
    assert.match(header, /\.codec = 4u/, "a device id field's codec");
  } finally {
    await rm(temp, { recursive: true, force: true });
  }
});
