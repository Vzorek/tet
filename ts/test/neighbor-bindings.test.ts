import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildGame, runGameDefinition } from "../analysis/game-build.js";
import { readDeviceClasses } from "../analysis/device-class.js";
import { neighborhoodPlan } from "../analysis/neighborhood.js";
import { partialGameSource } from "../analysis/runtime-game.js";
import { frameProblems } from "../analysis/partial-frames.js";
import { InvalidDefinition, type GameModel } from "../analysis/game-model.js";

// tet/docs/neighborhood-interactions.md: neighbor bindings, stale reads (heardWithin), and onEnter and onLeave.

const here = dirname(fileURLToPath(import.meta.url));
const authoring = join(here, "../../games/authoring.d.ts");
const charging = join(here, "../../games/charging");
const fullCharging = join(here, "../../games/full-charging");

/** A game of a charger and a player around `body`, which may use `charger`, `player` and every authoring name. */
function game(body: string, options = ""): string {
  return `import { definePackage, DeviceClass, object, local, neighborhood, environment, event, observe, neighbor, present,
  absent, all, sequence, seconds } from ${JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"))};
export const charger = new DeviceClass("charger", { state: object({
  open: neighborhood.number({ min: 0, max: 1 }, 1),
  level: neighborhood.number({ min: 0, max: 100 }, 10),
  secret: local.number({ min: 0, max: 5 }, 0),
}) });
export const player = new DeviceClass("player", { state: object({
  charge: local.number({ min: 0, max: 1000 }, 0),
  seen: local.device(),
}) });
${body}
export default definePackage({ classes: [charger, player]${options} });
`;
}

/** The device classes of `source`, or the build's error messages (never the diagnostics themselves) and a refusal's code. */
async function read(source: string): Promise<{ games?: GameModel[]; errors: string[]; code?: number }> {
  const dir = await mkdtemp(join(tmpdir(), "tet-bindings-"));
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
      const errors = diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
        .map(item => `${item.code} ${ts.flattenDiagnosticMessageText(item.messageText, "\n")}`);
      return { games, errors };
    } catch (error) {
      return { errors: [(error as Error).message], code: error instanceof InvalidDefinition ? error.code : undefined };
    }
  } finally { await rm(dir, { recursive: true, force: true }); }
}

async function refused(body: string, options = ""): Promise<string> {
  const { errors } = await read(game(body, options));
  assert.ok(errors.length, "the build refuses it");
  return errors.join("\n");
}

const player = (games: GameModel[]) => games.find(item => item.classInfo?.name === "player")!;
const operation = (games: GameModel[], name: string) => player(games).operations.find(item => item.name === name)!;

test("a binding records its id, each value read, and a heard time only when a rule tests it", async () => {
  const { games, errors } = await read(game(`
const ch = neighbor(charger, { range: "near", where: all(charger.state.open.atLeast(1), charger.state.level.atMost(50)) });
player.registerEvent("draw", ch, all(present(ch), ch.state.level.heardWithin(seconds(3))),
  sequence(player.state.charge.add(ch.state.level), player.state.seen.set(ch.id)));
const any = neighbor(charger);
player.registerEvent("look", any, absent(any), player.state.seen.clear());`));
  assert.deepEqual(errors, []);
  const draw = operation(games!, "draw");
  assert.equal(draw.timed, true, "heardWithin reads the event's game time");
  assert.deepEqual(draw.captures!.map(({ name, code, min, max, payloadWord, observe }) => ({ name, code, min, max, payloadWord, observe })), [
    // The 6-byte id, one value.
    { name: "id", code: 1, min: 0, max: 2 ** 48 - 1, payloadWord: 1, observe: { kind: "neighbor", code: 0, range: 1,
      where: [{ code: 0x1_0002, min: 1, max: 0xffff_ffff }, { code: 0x1_0001, min: 0, max: 50 }] } },
    { name: "state.level", code: 2, min: 0, max: 100, payloadWord: 2, observe: { kind: "neighborValue", code: 0x1_0001, of: 1 } },
    { name: "id__heard", code: 3, min: 0, max: 0xffff_ffff, payloadWord: 3, observe: { kind: "heard", code: 0, of: 1 } },
  ]);
  const look = operation(games!, "look");
  assert.equal(look.timed, undefined, "no time word without heardWithin");
  assert.deepEqual(look.captures!.map(item => item.name), ["id"], "only the id, since nothing else is read");

  // The generated logic: the binding with its tests, the bound value and the heard time, then the guards.
  const source = partialGameSource(player(games!), []);
  assert.match(source, /api\.observe\(1, 1, 0, 281474976710655, 4, 0, 0, 1\);\n {2}api\.where\(1, 65538, 1, 4294967295\);\n {2}api\.where\(1, 65537, 0, 50\);/);
  assert.match(source, /api\.observe\(1, 2, 0, 100, 5, 65537, 0, 1\);\n {2}api\.observe\(1, 3, 0, 4294967295, 6, 0, 0, 1\);\n {2}api\.recordTime\(1\);/);
  assert.match(source, /return n\.capture\(1, 0\) >= 1 && n\.eventTime\(\) <= n\.capture\(3, 0\) \+ 3000;/);
  assert.match(source, /return n\.capture\(1, 0\) === 0;/);

  // Binding a class makes the binder listen to it, and so the bound class advertise.
  const plan = neighborhoodPlan(games!, () => true);
  assert.deepEqual(plan.classes.map(item => [item.advertise?.values.length, item.listens.map(listen => listen.classIndex)]),
    [[2, []], [undefined, [0]]]);
});

test("an aggregate's heard time is one more word, after the reads", async () => {
  const { games, errors } = await read(game(`
const near = event.capture({ best: observe.neighborhood.max(charger.state.level), n: event.u32(0, 3) });
player.registerEvent("survey", near, all(near.best.atLeast(1), near.best.heardWithin(10_000)), player.state.charge.set(near.best));`));
  assert.deepEqual(errors, []);
  const survey = operation(games!, "survey");
  assert.deepEqual(survey.captures!.map(({ name, payloadWord, observe }) => [name, payloadWord, observe?.kind ?? "input", observe?.of]),
    [["best", 2, "neighborhoodMax", undefined], ["n", 1, "input", undefined], ["best__heard", 3, "heard", 1]]);
  assert.equal(survey.timed, true);
});

test("onEnter and onLeave: bound to the neighbor that came or went, never made by the device adapter", async () => {
  const { games, errors } = await read(game(`
const dock = neighbor(charger, { range: "touch" });
player.onEnter("arrive", dock, player.state.seen.set(dock.id));
player.onLeave("depart", dock, player.state.charge.atMost(999), player.state.charge.add(1));`));
  assert.deepEqual(errors, []);
  const arrive = operation(games!, "arrive");
  assert.equal(arrive.encounter, "enter");
  assert.equal(operation(games!, "depart").encounter, "leave");
  // Always bound: one 6-byte id.
  assert.deepEqual([arrive.captures![0]!.count, arrive.captures![0]!.observe!.range], [1, 0]);
  assert.match(partialGameSource(player(games!), []), /api\.encounter\(1, 1, 0\);[\s\S]*api\.encounter\(2, 2, 1\);/);
});

test("onLeave sees only the neighbor's id: a read of its fields is refused, a radio neighbor's or a guest's", async () => {
  // Out of reach, the neighbor has no values to read.
  const refused = (out: { errors: string[]; code?: number }, where: string) => assert.deepEqual([out.errors, out.code],
    [['onLeave sees only the neighbor\'s id: read "level" in onEnter, or record the id.'], 1018], where);
  const radio = (body: string) => read(game(`const dock = neighbor(charger);\n${body}`));
  refused(await radio(`player.onLeave("depart", dock, player.state.charge.atLeast(dock.state.level), player.state.charge.add(1));`),
    "in its guard");
  refused(await radio(`player.onLeave("depart", dock, player.state.charge.add(dock.state.level));`), "in its action");
  assert.deepEqual((await radio(`player.onLeave("depart", dock, player.state.seen.set(dock.id));
player.onEnter("arrive", dock, player.state.charge.add(dock.state.level));`)).errors, [], "its id, and onEnter's reads");
  refused(await read(game(`export const card = new DeviceClass("card", { state: object({
  level: neighborhood.number({ min: 0, max: 9 }, 0) }) }, { guest: { hosts: ["charger"] } });
const visitor = neighbor(card);
charger.onLeave("out", visitor, charger.state.level.set(visitor.state.level));`)
    .replace("classes: [charger, player]", "classes: [card, charger, player]")), "a card guest's");
  // Its where decides when it fires: a neighbor leaves when it goes out of it, so where stays allowed.
  assert.deepEqual((await radio(`const open = neighbor(charger, { where: charger.state.open.atLeast(1) });
player.onLeave("closed", open, player.state.seen.set(open.id));`)).errors, [], "a where on onLeave");
  // Nor does it trade with the neighbor that left: a transaction's start there is refused as a read.
  const traded = await read(game(`import { transaction } from ${JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"))};
const sale = transaction("sale", { initiator: player, responder: charger, onPart: "loss" });
sale.move(player.state.charge, charger.state.secret, 1);
const dock = neighbor(charger);
player.onLeave("depart", dock, sale.start(dock));`, `, root: "partial"`));
  assert.deepEqual([traded.errors, traded.code],
    [["onLeave sees only the neighbor's id: start a transaction with it in onEnter."], 1018], "a start in onLeave");
});

test("the build refuses what a binding cannot mean", async () => {
  assert.match(await refused(`const ch = neighbor(charger);
player.registerEvent("draw", ch, player.state.charge.add(ch.state.level));`), /Event "draw" acts on its bound neighbor: its guard must test present\(n\)/);
  assert.match(await refused(`const ch = neighbor(charger);
player.registerEvent("draw", ch, present(ch), player.state.charge.add(ch.state.secret));`), /Property 'secret' does not exist on type '\{ readonly open: NeighborhoodValue; readonly level: NeighborhoodValue; \}'/,
    "a bound neighbor's state holds only what it advertises");
  assert.match(await refused(`const ch = neighbor(charger, { range: "close" });
player.registerEvent("draw", ch, present(ch), player.state.charge.add(1));`), /Type '"close"' is not assignable/);
  assert.match(await refused(`const ch = neighbor(charger, { where: player.state.charge.atLeast(1) });
player.registerEvent("draw", ch, present(ch), player.state.charge.add(1));`), /where tests neighborhood fields of class "charger"/);
  assert.match(await refused(`const ch = neighbor(charger);
const other = neighbor(charger);
player.registerEvent("draw", ch, present(other), player.state.charge.add(1));`), /present\(\) tests the neighbor binding registered on this event/);
  assert.match(await refused(`const ch = event.capture({ n: event.u32(0, 1) });
player.onEnter("arrive", ch, player.state.charge.add(1));`), /not assignable to parameter of type 'Neighbor<any>'|Give onEnter a neighbor binding/);
  // A heard time needs a neighborhood read: an LVar or an input has none.
  assert.match(await refused(`const c = event.capture({ n: event.u32(0, 3) });
player.registerEvent("x", c, c.n.heardWithin(1000), player.state.charge.add(1));`), /Property 'heardWithin' does not exist/);
});

test("a guest class's onEnter binds its host; it has no onLeave, and binds and is bound only in a visit", async () => {
  const guest = (body: string) => game(`export const card = new DeviceClass("card", { state: object({
  n: local.number({ min: 0, max: 9 }, 0) }) }, { guest: { hosts: ["charger"] } });
${body}`).replace("classes: [charger, player]", "classes: [card, charger, player]");
  const errors = async (body: string) => (await read(guest(body))).errors.join("\n");
  // The card decides what a visit does: its onEnter binds its host and reads its neighborhood
  // fields; it has no onLeave.
  const entered = await read(guest(`const host = neighbor(charger);
card.onEnter("came", host, card.state.n.atMost(8), card.state.n.set(host.state.level));`));
  assert.deepEqual(entered.errors, []);
  const came = entered.games!.find(item => item.classInfo?.name === "card")!.operations.find(item => item.name === "came")!;
  assert.equal(came.encounter, "enter");
  assert.match(await errors(`card.onLeave("x", neighbor(charger), card.state.n.set(1));`), /A guest class has no onLeave/);
  assert.match(await errors(`card.onEnter("x", neighbor(player), card.state.n.set(1));`), /it binds only its host/);
  // One owner per relationship: a card's onEnter and its host's onEnter for the card cannot both bind.
  assert.match(await errors(`card.onEnter("came", neighbor(charger), card.state.n.set(1));
charger.onEnter("in", neighbor(card), charger.state.open.set(1));`), /both bind each other/);
  assert.deepEqual(await errors(`charger.onEnter("in", neighbor(card), charger.state.open.set(1));
charger.onLeave("out", neighbor(card), charger.state.open.set(0));`), "");
  // A guest's event reads its host's neighborhood values, but a visit binds the host: no where.
  assert.deepEqual(await errors(`const host = neighbor(charger);
card.registerEvent("came", host, present(host), card.state.n.set(host.state.open));`), "");
  assert.match(await errors(`const host = neighbor(charger, { where: charger.state.open.atLeast(1) });
card.registerEvent("came", host, present(host), card.state.n.set(1));`), /binding has no where/);
  assert.match(await errors(`const p = neighbor(player);
card.registerEvent("came", p, present(p), card.state.n.set(1));`), /it binds only its host/);
  assert.match(await errors(`const c = neighbor(card);
player.registerEvent("x", c, present(c), player.state.charge.add(1));`), /a guest class is bound only by its host's onEnter/);
  assert.match(await errors(`player.onEnter("x", neighbor(card), player.state.charge.add(1));`), /bound only by its host's/);
});

test("the build advertises a neighborhood field only where it is read: over the radio, to guests only, or nowhere", async () => {
  // The player reads
  // open over the radio, in a where; a card reads level in a visit, from its
  // host's own state; nobody reads late.
  const { games, errors } = await read(game(`export const card = new DeviceClass("card", { state: object({
  n: local.number({ min: 0, max: 100 }, 0) }) }, { guest: { hosts: ["charger"] } });
const host = neighbor(charger);
card.onEnter("came", host, card.state.n.set(host.state.level));
const open = neighbor(charger, { where: charger.state.open.atLeast(1) });
player.onEnter("near", open, player.state.seen.set(open.id));`).replace("classes: [charger, player]", "classes: [card, charger, player]")
    .replace("secret: local.number({ min: 0, max: 5 }, 0),", "secret: local.number({ min: 0, max: 5 }, 0),\n  late: neighborhood.number({ min: 0, max: 5 }, 0),"));
  assert.deepEqual(errors, []);
  const charger = games!.find(item => item.classInfo?.name === "charger")!;
  const advertised = Object.fromEntries(charger.fields.filter(field => field.scope === "neighborhood")
    .map(field => [field.name, field.advertised]));
  assert.deepEqual(advertised, { late: false, level: false, open: true });
  // The beacon carries open alone, one byte of three, and the logic builds level and late as local (scope word 1),
  // so the charger never sends them; the card still reads level from its host's state.
  const plan = neighborhoodPlan(games!, () => true);
  assert.deepEqual(plan.classes[games!.indexOf(charger)].advertise?.values.map(value => value.width), [1]);
  const words = [...partialGameSource(charger, []).matchAll(/api\.field\(\[(\d+),(?:[^,\]]*,){8}(\d+),\d+,\d+\]\)/g)]
    .map(match => Number(match[2]));
  assert.deepEqual(words.filter(word => word === 2).length, 1);

  // A host reads a guest's fields from the card in a visit: a guest's fields are never advertised.
  const hosted = await read(game(`export const card = new DeviceClass("card", { state: object({
  shown: neighborhood.number({ min: 0, max: 1 }, 0) }) }, { guest: { hosts: ["charger"] } });
const c = neighbor(card);
charger.onEnter("in", c, charger.state.open.set(c.state.shown));`).replace("classes: [charger, player]", "classes: [card, charger, player]"));
  assert.deepEqual(hosted.errors, []);
  assert.equal(hosted.games!.find(item => item.classInfo?.name === "card")!.fields[0].advertised, false);
});

test("a guest's onEnter events carry their declaration order, which a visit tries them in, not their codes' order", async () => {
  // The rules read top to bottom, so the first declared that applies runs.
  const { games, errors } = await read(game(`export const card = new DeviceClass("card", { state: object({
  n: local.number({ min: 0, max: 9 }, 0) }) }, { guest: { hosts: ["charger"] } });
const host = neighbor(charger);
card.onEnter("zeta", host, card.state.n.set(1));
card.onEnter("alpha", host, card.state.n.set(2));`).replace("classes: [charger, player]", "classes: [card, charger, player]"));
  assert.deepEqual(errors, []);
  const card = games!.find(item => item.classInfo?.name === "card")!;
  const code = (name: string) => card.operations.findIndex(item => item.name === name) + 1;
  const ranks = Object.fromEntries([...partialGameSource(card, []).matchAll(/api\.encounter\((\d+), 1, (\d+)\)/g)]
    .map(match => [Number(match[1]), Number(match[2])]));
  assert.ok(code("alpha") < code("zeta"));
  assert.deepEqual(ranks, { [code("zeta")]: 0, [code("alpha")]: 1 });
});

test("one class owns a pair's relationship: both binding each other in onEnter, onLeave or a tick is refused", async () => {
  // The class declares it, a capturing tick too.
  const owners = {
    onEnter: (cls: string, other: string) => `${cls}.onEnter("in", neighbor(${other}), ${cls}.state.${cls === "player" ? "charge.add(1)" : "open.set(1)"});`,
    onLeave: (cls: string, other: string) => `${cls}.onLeave("out", neighbor(${other}), ${cls}.state.${cls === "player" ? "charge.add(1)" : "open.set(0)"});`,
    tick: (cls: string, other: string) => `const ${cls}Sees = neighbor(${other});
${cls}.tick("look", 1000, ${cls}Sees, present(${cls}Sees), ${cls}.state.${cls === "player" ? "charge.add(1)" : "open.set(1)"});`,
  };
  for (const [first, player] of Object.entries(owners)) {
    for (const [second, charger] of Object.entries(owners)) {
      assert.match(await refused(`${player("player", "charger")}\n${charger("charger", "player")}`),
        /Classes "charger" and "player" both bind each other in onEnter, onLeave or a tick: one class owns their relationship/,
        `${first} and ${second}`);
    }
  }
  // One side alone, and a class meeting its own class (both sides run), build.
  assert.deepEqual((await read(game(`${owners.tick("player", "charger")}
player.onEnter("meet", neighbor(player), player.state.charge.add(1));
charger.onEnter("peer", neighbor(charger), charger.state.open.set(1));`))).errors, []);
});

test("the frame-size check counts a binding's words", async () => {
  const { games, errors } = await read(game(`const ch = neighbor(charger);
player.registerEvent("draw", ch, all(present(ch), ch.state.level.heardWithin(1000)), player.state.charge.add(ch.state.level));`));
  assert.deepEqual(errors, []);
  // Recorded at their widths: the 6-byte id, the level (a u8 at 100), the heard time (a u32) and the game time (a
  // u32), after 6 fixed bytes (kind, session clock, code).
  assert.deepEqual(frameProblems(games!, "partial"), []);
  const draw = operation(games!, "draw");
  const wide = { ...draw.captures![1]!, max: 0xffff_ffff };
  // 357 more u32 values (4 bytes each) after those 15 bytes are 1,443 bytes of values: two over the frame.
  draw.captures = [...draw.captures!, ...Array.from({ length: 357 }, (_, index) => ({ ...wide, code: 10 + index, payloadWord: 10 + index }))];
  assert.deepEqual(frameProblems(games!, "partial").map(item => item.message),
    ["Event player.draw in its journal record may take 1449 bytes (6 fixed + 1443 for inputs, recorded reads and game time); " +
      "one radio frame holds 1447."]);
});

test("the charging example builds, with its encounter events out of the device adapter's reach", async () => {
  const dir = await mkdtemp(join(tmpdir(), "tet-charging-"));
  try {
    const result = await buildGame(join(charging, "tsconfig.json"), dir);
    const errors = result.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
      .map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n"));
    assert.deepEqual(errors, []);
    const adapter = await readFile(join(dir, "adapter-player-generic.js"), "utf8");
    assert.match(adapter, /"events": \{ "draw": \[3, 0\], "home": \[4, 0\], "survey": \[5, 0\], "watch": \[6, 0\] \}/);
    assert.doesNotMatch(adapter, /"arrive"|"depart"/);
  } finally { await rm(dir, { recursive: true, force: true }); }
});

test("the full-charging example builds under a full root: bindings, encounters, ticks and physical reads are recorded", async () => {
  const dir = await mkdtemp(join(tmpdir(), "tet-full-charging-"));
  try {
    const result = await buildGame(join(fullCharging, "tsconfig.json"), dir);
    const errors = result.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
      .map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n"));
    assert.deepEqual(errors, []);
    // The pack is a Bayou class (ABI 1) that registers what an ABI 2 class does
    // (neighborhood-interactions.md#under-a-full-root).
    const pack = await readFile(join(dir, "class-3.js"), "utf8");
    assert.match(pack, /api\.physical\(0, 0, 100\);/);
    assert.match(pack, /api\.encounter\(1, 1, 0\);/);
    assert.match(pack, /api\.where\(1, 131074, 1, 4294967295\);/);
    assert.match(pack, /api\.tick\(4, 1000, 10000\);/);
    assert.doesNotMatch(pack, /api\.abi\(2\)/);
    const adapter = await readFile(join(dir, "adapter-pack-generic.js"), "utf8");
    assert.doesNotMatch(adapter, /"arrive"|"depart"|"drain"/);
  } finally { await rm(dir, { recursive: true, force: true }); }
});
