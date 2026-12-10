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
import { partialGameSource, runtimeGameSource } from "../analysis/runtime-game.js";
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
  absent, all, sequence, seconds, guards, match, any, physical } from ${JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"))};
export const charger = new DeviceClass("charger", { state: object({
  open: neighborhood.number({ min: 0, max: 1 }, 1),
  level: neighborhood.number({ min: 0, max: 100 }, 10),
  secret: local.number({ min: 0, max: 5 }, 0),
}) });
export const player = new DeviceClass("player", { physical: object({ level: physical.number({ min: 0, max: 9 }) }), state: object({
  charge: local.number({ min: 0, max: 1000 }, 0),
  seen: local.device(),
}) });
${body}
export default definePackage({ classes: [charger, player]${options} });
`;
}

/**
 * The device classes of `source`, or the build's error messages (never the diagnostics themselves) and a refusal's
 * code, and its warnings as `code message`.
 */
async function read(source: string): Promise<{ games?: GameModel[]; errors: string[]; code?: number; warnings?: string[];
  warningsAt?: string[] }> {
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
      const text = (category: ts.DiagnosticCategory) => diagnostics.filter(item => item.category === category)
        .map(item => `${item.code} ${ts.flattenDiagnosticMessageText(item.messageText, "\n")}`);
      // Where each warning points: the source it spans.
      const at = diagnostics.filter(item => item.category === ts.DiagnosticCategory.Warning)
        .map(item => item.file!.text.slice(item.start!, item.start! + item.length!));
      return { games, errors: text(ts.DiagnosticCategory.Error), warnings: text(ts.DiagnosticCategory.Warning), warningsAt: at };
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
/** An operation of the player by its key: its event's name, or an arm's key (`enter_charger:1.0`). */
const operation = (games: GameModel[], key: string) => player(games).operations.find(item => (item.key ?? item.name) === key)!;

test("a binding records its id, each value read, and a heard time only when a rule tests it", async () => {
  const { games, errors } = await read(game(`
const ch = neighbor(charger, { range: "near", where: all(charger.state.open.atLeast(1), charger.state.level.atMost(50)) });
player.registerEvent("draw", ch, all(present(ch), ch.state.level.heardWithin(seconds(3))),
  sequence(player.state.charge.add(ch.state.level), player.state.seen.set(ch.id)));
const anyone = neighbor(charger);
player.registerEvent("look", anyone, absent(anyone), player.state.seen.clear());`));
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
  // The callback names the parties: the build calls it once, with recording handles.
  const { games, errors } = await read(game(`
player.onEnter(charger.touch, (self, dock) => self.state.seen.set(dock.id));
player.onLeave(charger.touch, self => guards([self.state.charge.atMost(999), self.state.charge.add(1)]));`));
  assert.deepEqual(errors, []);
  // Named for the bound class; a lone arm by it alone.
  const arrive = operation(games!, "enter_charger");
  assert.deepEqual([arrive.encounter, arrive.name], ["enter", "enter(charger.touch)"]);
  assert.deepEqual([operation(games!, "leave_charger").encounter, operation(games!, "leave_charger").name],
    ["leave", "leave(charger.touch)"]);
  // Always bound: one 6-byte id; `dock.id` is the neighbor's, recorded as that capture.
  assert.deepEqual([arrive.captures![0]!.count, arrive.captures![0]!.observe!.range], [1, 0]);
  assert.deepEqual(arrive.apply, [{ code: 2, kind: "set", value: 0, capture: 1, element: 0 }]);
  // Its name stays off the device: the package registers an encounter by its code and rank.
  assert.match(partialGameSource(player(games!), []), /api\.encounter\(1, 1, 0\);[\s\S]*api\.encounter\(2, 2, 1\);/);
  // `self.id` is this device's own id, the class itself the neighbor's class: the alias is by position.
  const own = await read(game(`player.onEnter(charger, (self, dock) => self.state.seen.set(self.id));`));
  assert.deepEqual(own.errors, []);
  assert.deepEqual(operation(own.games!, "enter_charger").apply, [{ code: 2, kind: "set", value: 0, self: true }]);
});

test("onLeave sees only the neighbor's id: a read of its fields is refused, a radio neighbor's or a guest's", async () => {
  // Out of reach, the neighbor has no values to read.
  const refused = (out: { errors: string[]; code?: number }, where: string) => assert.deepEqual([out.errors, out.code],
    [['onLeave sees only the neighbor\'s id: read "level" in onEnter, or record the id.'], 1018], where);
  const radio = (body: string) => read(game(body));
  // Its callback's neighbor has only an id; the class it stands for is refused as a read.
  assert.match((await radio(`player.onLeave(charger, (self, dock) => self.state.charge.add(dock.state.level));`)).errors
    .join("\n"), /Property 'state' does not exist on type 'Left'/, "in its callback");
  refused(await radio(`player.onLeave(charger, self => guards([self.state.charge.atLeast(charger.state.level),
  self.state.charge.add(1)]));`), "in its guard");
  refused(await radio(`player.onLeave(charger, self => self.state.charge.add(charger.state.level));`), "in its action");
  assert.deepEqual((await radio(`player.onLeave(charger, (self, dock) => self.state.seen.set(dock.id));
player.onEnter(charger, (self, dock) => self.state.charge.add(dock.state.level));`)).errors, [], "its id, and onEnter's reads");
  refused(await read(game(`export const card = new DeviceClass("card", { state: object({
  level: neighborhood.number({ min: 0, max: 9 }, 0) }) }, { guest: { hosts: ["charger"] } });
charger.onLeave(card, self => self.state.level.set(card.state.level));`)
    .replace("classes: [charger, player]", "classes: [card, charger, player]")), "a card guest's");
  // Its where decides when it fires: a neighbor leaves when it goes out of it, so where stays allowed.
  assert.deepEqual((await radio(`player.onLeave(charger.far.where(charger.state.open.atLeast(1)),
  (self, open) => self.state.seen.set(open.id));`)).errors, [], "a where on onLeave");
  // Nor does it trade with the neighbor that left: a transaction's start there is refused as a read.
  const traded = await read(game(`import { transaction } from ${JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"))};
const sale = transaction("sale", { initiator: player, responder: charger, onPart: "loss" });
sale.move(player.state.charge, charger.state.secret, 1);
player.onLeave(charger, () => sale.start(charger));`, `, root: "partial"`));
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
player.onEnter(ch, self => self.state.charge.add(1));`), /not assignable to parameter of type/);
  // An encounter meets a class, never a neighbor binding, and its callback is a function, which the build calls once:
  // a block body that returns the action is the same event as an expression body.
  assert.match(await refused(`player.onEnter(neighbor(charger) as any, self => self.state.charge.add(1));`),
    /Give onEnter the device class it meets/);
  assert.match(await refused(`player.onEnter(charger, player.state.charge.add(1) as any);`),
    /Give onEnter a function \(self, other\) => action that returns the action, or a JS callback/);
  const block = await read(game(`player.onEnter(charger, self => { return self.state.charge.add(1); });`));
  const expression = await read(game(`player.onEnter(charger, self => self.state.charge.add(1));`));
  assert.deepEqual(block.errors, []);
  // Only the actions: an operation's source nodes hold whole programs.
  assert.deepEqual(operation(block.games!, "enter_charger").apply, operation(expression.games!, "enter_charger").apply);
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
  const entered = await read(guest(`card.onEnter(charger, (self, host) => guards([self.state.n.atMost(8),
  self.state.n.set(host.state.level)]));`));
  assert.deepEqual(entered.errors, []);
  const came = entered.games!.find(item => item.classInfo?.name === "card")!.operations.find(item => item.key === "enter_charger")!;
  assert.equal(came.encounter, "enter");
  assert.match(await errors(`card.onLeave(charger, self => self.state.n.set(1));`), /A guest class has no onLeave/);
  assert.match(await errors(`card.onEnter(player, self => self.state.n.set(1));`), /it binds only its host/);
  // One owner per relationship: a card's onEnter and its host's onEnter for the card cannot both bind.
  assert.match(await errors(`card.onEnter(charger, self => self.state.n.set(1));
charger.onEnter(card, self => self.state.open.set(1));`), /both bind each other/);
  assert.deepEqual(await errors(`charger.onEnter(card, self => self.state.open.set(1));
charger.onLeave(card, self => self.state.open.set(0));`), "");
  // A guest's event reads its host's neighborhood values, but a visit binds the host: no where.
  assert.deepEqual(await errors(`const host = neighbor(charger);
card.registerEvent("came", host, present(host), card.state.n.set(host.state.open));`), "");
  assert.match(await errors(`const host = neighbor(charger, { where: charger.state.open.atLeast(1) });
card.registerEvent("came", host, present(host), card.state.n.set(1));`), /binding has no where/);
  assert.match(await errors(`const p = neighbor(player);
card.registerEvent("came", p, present(p), card.state.n.set(1));`), /it binds only its host/);
  assert.match(await errors(`const c = neighbor(card);
player.registerEvent("x", c, present(c), player.state.charge.add(1));`), /a guest class is bound only by its host's onEnter/);
  assert.match(await errors(`player.onEnter(card, self => self.state.charge.add(1));`), /bound only by its host's/);
});

test("the build advertises a neighborhood field only where it is read: over the radio, to guests only, or nowhere", async () => {
  // The player reads
  // open over the radio, in a where; a card reads level in a visit, from its
  // host's own state; nobody reads late.
  const { games, errors } = await read(game(`export const card = new DeviceClass("card", { state: object({
  n: local.number({ min: 0, max: 100 }, 0) }) }, { guest: { hosts: ["charger"] } });
card.onEnter(charger, (self, host) => self.state.n.set(host.state.level));
player.onEnter(charger.far.where(charger.state.open.atLeast(1)), (self, open) => self.state.seen.set(open.id));`).replace("classes: [charger, player]", "classes: [card, charger, player]")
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
charger.onEnter(card, (self, c) => self.state.open.set(c.state.shown));`).replace("classes: [charger, player]", "classes: [card, charger, player]"));
  assert.deepEqual(hosted.errors, []);
  assert.equal(hosted.games!.find(item => item.classInfo?.name === "card")!.fields[0].advertised, false);
});

test("an encounter branches with guards and match: each arm an event, ranked in order, named from its conditions", async () => {
  // That the
  // runtime runs the first arm that holds is tested natively
  // (partial_neighbor_tests, node_loading_tests, routing_game_schwi_tests); here, what the build makes of the arms.
  const guest = (body: string) => game(`export const card = new DeviceClass("card", { state: object({
  n: local.number({ min: 0, max: 9 }, 0), m: local.number({ min: 0, max: 9 }, 0) }) }, { guest: { hosts: ["charger"] } });
${body}`).replace("classes: [charger, player]", "classes: [card, charger, player]");
  const { games, errors, warnings } = await read(guest(`card.onEnter(charger, (self, host) => guards(
  [self.state.n.atLeast(5), self.state.n.set(1)],
  [any, [self.state.n.add(1), match(self.state.n, [host.state.level, self.state.n.set(3)], [any, []])]],
));`));
  assert.deepEqual([errors, warnings], [[], []]);
  const card = games!.find(item => item.classInfo?.name === "card")!;
  // Arms by their index path: guard 0, then guard 1's match arms 0 and 1; codes follow keys, ranks the order. The
  // human-facing name is the start of the arm's conditions;
  // `any` adds none.
  assert.deepEqual(card.operations.map(item => [item.key, item.name, item.arm]), [
    ["enter_charger:0", "enter(charger, self.state.n.atLeast(5))", 0],
    ["enter_charger:1.0", "enter(charger, self.state.n is host.state.level)", 1],
    ["enter_charger:1.1", "enter(charger, any)", 2]]);
  const ranks = [...partialGameSource(card, []).matchAll(/api\.encounter\((\d+), 1, (\d+)\)/g)]
    .map(match => [Number(match[1]), Number(match[2])]);
  assert.deepEqual(ranks, [[1, 0], [2, 1], [3, 2]]);
  // The match arm tests the subject's equality with the host's value (n, field 2 by name; level, capture 2); any
  // adds no condition.
  assert.deepEqual(card.operations.map(item => item.predicates?.length ?? (item.predicate ? 1 : 0)), [1, 1, 0]);
  assert.deepEqual(card.predicates[card.operations[1].predicate - 1],
    { name: "enter_charger:1.0Dependency", source: "equal", code: 2, value: 0, capture: 2, element: 0 });
  // Each arm acts with the actions on its path, in order: the sequence's add before the match arm's set.
  assert.deepEqual(card.operations.map(item => item.apply.map(action => action.kind)), [["set"], ["add", "set"], ["add"]]);

  // A long condition's name is cut at 48 characters; names may repeat.
  const long = await read(guest(`card.onEnter(charger, (self, host) => guards(
  [all(self.state.n.atLeast(1), self.state.m.atLeast(1), self.state.n.atMost(8)), self.state.n.set(1)],
  [all(self.state.n.atLeast(1), self.state.m.atLeast(1), self.state.n.atMost(7)), self.state.n.set(2)]));`));
  assert.deepEqual(long.games!.find(item => item.classInfo?.name === "card")!.operations.map(item => item.name), [
    "enter(charger, all(self.state.n.atLeast(1), self.state.m.atLeas…)",
    "enter(charger, all(self.state.n.atLeast(1), self.state.m.atLeas…)"]);

  // Arms nest: guards in a guards arm, and a sequence of two branches is every pair of their arms.
  const nested = await read(guest(`card.onEnter(charger, self => [
  guards([self.state.n.atLeast(5), guards([self.state.m.atLeast(1), self.state.m.set(0)], [any, self.state.m.set(1)])],
    [any, []]),
  match(self.state.m, [1, self.state.n.set(1)], [any, self.state.n.set(2)]),
]);`));
  assert.deepEqual(nested.errors, []);
  assert.deepEqual(nested.games!.find(item => item.classInfo?.name === "card")!.operations
    .sort((a, b) => a.arm! - b.arm!).map(item => [item.key, item.apply.length]),
  [["enter_charger:0.0.0", 2], ["enter_charger:0.0.1", 2], ["enter_charger:0.1.0", 2], ["enter_charger:0.1.1", 2],
    ["enter_charger:1.0", 1], ["enter_charger:1.1", 1]]);

  // Beside other steps, a guards that holds no arm does nothing and its siblings still run: an implicit empty arm.
  const beside = await read(guest(`card.onEnter(charger, self => [self.state.m.add(1),
  guards([self.state.n.atLeast(5), self.state.n.set(1)])]);`));
  assert.deepEqual(beside.errors, []);
  assert.deepEqual(beside.games!.find(item => item.classInfo?.name === "card")!.operations
    .map(item => [item.key, item.predicates?.length ?? (item.predicate ? 1 : 0), item.apply.map(action => action.kind)]),
  [["enter_charger:0", 1, ["add", "set"]], ["enter_charger:_", 0, ["add"]]]);
  // As the whole action of an arm, it makes that arm not hold, and the next is tried.
  const through = await read(guest(`card.onEnter(charger, self => match(self.state.n,
  [1, guards([self.state.m.atLeast(1), self.state.m.set(0)])], [any, self.state.m.set(5)]));`));
  assert.deepEqual(through.games!.find(item => item.classInfo?.name === "card")!.operations
    .map(item => [item.key, item.predicates?.length ?? (item.predicate ? 1 : 0)]),
  [["enter_charger:0.0", 2], ["enter_charger:1", 0]]);

  // An array of actions is a sequence, as `sequence` is: the same event either way.
  const plain = async (action: string) => {
    const out = await read(guest(`card.onEnter(charger, self => ${action});`));
    assert.deepEqual(out.errors, []);
    return out.games!.find(item => item.classInfo?.name === "card")!.operations[0].apply;
  };
  assert.deepEqual(await plain("[self.state.n.add(1), [self.state.m.set(self.state.n)]]"),
    await plain("sequence(self.state.n.add(1), self.state.m.set(self.state.n))"));

  // `any` is the catch-all of guards too; "default" is gone.
  assert.match((await read(guest(`card.onEnter(charger, self => guards([self.state.n.atLeast(1), self.state.n.set(1)],
  ["default" as any, self.state.n.set(2)]));`))).errors.join("\n"), /guards' catch-all is any/);
  // A resident's encounter branches as a guest's does.
  assert.deepEqual((await read(game(`player.onEnter(charger, (self, dock) => match(self.state.charge,
  [dock.state.level, self.state.charge.set(0)], [any, self.state.charge.add(1)]));`))).errors, []);
});

test("one onEnter and one onLeave per binding, as the runtime groups their arms", async () => {
  const one = /A class has one onEnter per binding/;
  // No range is far: `charger` and `charger.far` are one binding (review finding 1).
  assert.match(await refused(`player.onEnter(charger, self => self.state.charge.add(1));
player.onEnter(charger.far, self => self.state.charge.add(2));`), one);
  // A where is compared as built, not as written.
  assert.match(await refused(`player.onEnter(charger.near.where(charger.state.open.atLeast(1)), self => self.state.charge.add(1));
player.onEnter(charger.near.where(charger.state.open.atLeast( 1 )), self => self.state.charge.add(2));`), one);
  // Two ranges are two bindings, and their arms' keys do not collide (review finding 8).
  const two = await read(game(`player.onEnter(charger.near, self => guards([self.state.charge.atMost(1), self.state.charge.add(1)],
  [self.state.charge.atMost(2), self.state.charge.add(2)], [self.state.charge.atMost(3), match(self.state.charge,
    [1, self.state.charge.add(3)], [any, self.state.charge.add(4)])]));
player.onEnter(charger.far, self => guards([self.state.charge.atMost(1), self.state.charge.add(1)], [any, []]));`));
  assert.deepEqual(two.errors, []);
  assert.deepEqual(player(two.games!).operations.map(item => item.key), ["enter_charger:0", "enter_charger:1",
    "enter_charger:2.0", "enter_charger:2.1", "enter_charger~2:0", "enter_charger~2:1"]);
  // A visit is bound by its class alone, on either side.
  const card = (body: string) => game(`export const card = new DeviceClass("card", { state: object({
  n: local.number({ min: 0, max: 9 }, 0) }) }, { guest: { hosts: ["charger"] } });
${body}`).replace("classes: [charger, player]", "classes: [card, charger, player]");
  assert.match((await read(card(`card.onEnter(charger, self => self.state.n.set(1));
card.onEnter(charger.near, self => self.state.n.set(2));`))).errors.join("\n"), /a visit's binding is its class alone/);
  assert.match((await read(card(`charger.onLeave(card, self => self.state.open.set(1));
charger.onLeave(card.touch, self => self.state.open.set(0));`))).errors.join("\n"), /A class has one onLeave per binding/);
});

test("self in an encounter of a class with its own class is this device; the second parameter is the neighbor", async () => {
  // Review finding 3: a one-parameter callback names no neighbor.
  const one = await read(game(`player.onEnter(player, self => self.state.seen.set(self.id));`));
  assert.deepEqual(one.errors, []);
  assert.deepEqual(operation(one.games!, "enter_player").apply, [{ code: 2, kind: "set", value: 0, self: true }]);
  const two = await read(game(`player.onEnter(player, (self, other) => [self.state.seen.set(self.id), self.state.charge.add(1)]);`));
  assert.deepEqual(two.errors, []);
  assert.deepEqual(operation(two.games!, "enter_player").apply[0], { code: 2, kind: "set", value: 0, self: true });
  const neighbor = await read(game(`player.onEnter(player, (self, other) => self.state.seen.set(other.id));`));
  assert.deepEqual(operation(neighbor.games!, "enter_player").apply, [{ code: 2, kind: "set", value: 0, capture: 1, element: 0 }]);
  // `start(self)` of a one-parameter callback names no neighbor either: it is refused as a start with this device,
  // where before it started one with the neighbor.
  const sale = `import { transaction } from ${JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"))};
const sale = transaction("sale", { initiator: player, responder: charger, onPart: "loss" });
sale.move(player.state.charge, charger.state.secret, 1);
`;
  assert.match(await refused(`${sale}player.onEnter(player, self => sale.start(self as any));`, `, root: "partial"`),
    /start takes the neighbor binding registered on this event/);
});

test("an encounter's guard tests its neighbor's values, whether by the callback's parameter or a class meeting its own", async () => {
  // The class met stands for the neighbor: its field's atLeast is a recorded read's, and it is heard at a time.
  const { games, errors } = await read(game(`player.onEnter(charger, (self, dock) => guards(
  [all(dock.state.level.atLeast(5), dock.state.level.heardWithin(seconds(3))), self.state.charge.add(dock.state.level)]));
charger.onEnter(charger, (self, other) => guards([other.state.level.atLeast(5), self.state.level.set(other.state.level)]));`));
  assert.deepEqual(errors, []);
  const met = operation(games!, "enter_charger");
  assert.equal(met.timed, true);
  assert.deepEqual(met.predicates!.map(code => player(games!).predicates[code - 1].source), ["capture", "heard"]);
  const charger = games!.find(item => item.classInfo?.name === "charger")!;
  const own = charger.operations.find(item => item.key === "enter_charger")!;
  assert.deepEqual(charger.predicates[own.predicate - 1].source, "capture");
  assert.equal(own.apply[0].capture, 2, "the neighbor's level, not this charger's");
});

test("guards and match branch any event's action: a registered event and a tick are an event per arm", async () => {
  // Not in onEnter and onLeave only.
  const { games, errors } = await read(game(`player.registerEvent("fill", player.state.charge.atMost(900), guards(
  [player.state.charge.atMost(1), player.state.charge.add(1)], [any, player.state.charge.add(2)]));
player.tick("drip", 1000, player.state.charge.atMost(999), match(player.state.charge, [5, player.state.charge.set(0)],
  [any, player.state.charge.add(1)]));
player.registerEvent("plain", player.state.charge.add(3));`, `, root: "partial"`));
  assert.deepEqual(errors, []);
  const ops = player(games!).operations;
  // Each arm guarded by the event's dependency and its own conditions, and chained to the next arm in order.
  assert.deepEqual(ops.map(item => [item.key, item.name, item.event, item.next, item.predicates?.length ??
    (item.predicate ? 1 : 0), !!item.tick]), [
    ["drip:0", "tick(drip, player.state.charge is 5)", "drip", 2, 2, true],
    ["drip:1", "tick(drip, any)", "drip", undefined, 1, true],
    ["fill:0", "fill(player.state.charge.atMost(1))", "fill", 4, 2, false],
    ["fill:1", "fill(any)", "fill", undefined, 1, false],
    ["plain", "plain", undefined, undefined, 0, false]]);
  const source = partialGameSource(player(games!), []);
  assert.match(source, /api\.arm\(1, 2\);[\s\S]*api\.arm\(3, 4\);/);
  assert.equal([...source.matchAll(/api\.arm\(/g)].length, 2);
});

test("guards and match branch a reaction, a request rule and a transaction's rules as an event's action", async () => {
  // An action is allowed wherever one is.
  const root = (body: string) => `import { definePackage, DeviceClass, object, local, neighborhood, event, neighbor, present, any, due,
  guards, match, elapsed, sequence, transaction, seconds } from ${JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"))};
export const base = new DeviceClass("base", { state: object({ n: local.number({ min: 0, max: 9 }, 0) }) }, { singleton: true });
const what = event.capture({ n: event.u32(0, 9) });
export const told = base.timelineEvent("told", { n: event.u32(0, 9) });
export const player = new DeviceClass("player", { state: object({ charge: local.number({ min: 0, max: 99 }, 0), due: local.Flag() }) });
export const charger = new DeviceClass("charger", { state: object({ stock: local.number({ min: 0, max: 99 }, 50) }) });
export const ask = base.request("ask", what, base.state.n.atMost(8), match(base.state.n,
  [what.n, sequence(base.state.n.add(1), told.push({ n: what.n }))], [any, base.state.n.set(what.n)]));
player.on(told, player.state.charge.atMost(90), guards([elapsed(5000), player.state.charge.add(told.data.n)],
  [any, player.schedule("later", 1000)]));
player.registerEvent("later", due(), player.state.charge.set(0));
player.registerEvent("ask", ask.send({ n: 1 }));
export const sale = transaction("sale", { initiator: player, responder: charger, onPart: "loss", giveUpAfter: seconds(9), data: {} });
sale.move(charger.state.stock, player.state.charge, 1);
sale.respond(charger.state.stock.atLeast(5), guards([charger.state.stock.atLeast(20), charger.state.stock.subtract(1)],
  [any, charger.state.stock.add(1)]));
sale.onSettled(match(player.state.charge, [9, sequence(player.state.charge.set(1), player.cancel("later"))], [any, player.state.charge.add(1)]));
const ch = neighbor(charger);
player.registerEvent("buy", ch, present(ch), sale.start(ch, {}));
${body}
export default definePackage({ classes: [base, player, charger], root: "partial" });
`;
  const { games, errors } = await read(root(""));
  assert.deepEqual(errors, []);
  const [base, charger] = ["base", "charger"].map(name => games!.find(item => item.classInfo?.name === name)!);
  const own = player(games!);

  const [rule] = base.requests!;
  assert.deepEqual([rule.predicates.length, rule.apply, rule.arms!.map(arm => [arm.predicates.map(code => base.predicates[code - 1].source),
    arm.apply.map(item => item.kind)])], [1, [], [[["equal"], ["add", "push"]], [[], ["set"]]]]);
  const rules = partialGameSource(base, []);
  assert.match(rules, /api\.rule\(1, 1\);[\s\S]*api\.arm\(1, 2, 2\);/);
  assert.match(rules, /n\.read\(0\) === n\.capture\(1, 0\)/);

  // elapsed() and schedule read the game time recorded with the timeline event.
  const [reaction] = own.reactions!;
  assert.equal(reaction.timed, true);
  assert.deepEqual(reaction.arms!.map(arm => [arm.predicates.map(code => own.predicates[code - 1].source), arm.apply.map(item => item.kind)]),
    [[["time"], ["add"]], [[], ["schedule"]]]);
  assert.equal(charger.transactions![0].respond!.arms!.length, 2);
  assert.deepEqual(own.transactions![0].settled!.arms!.map(arm => arm.apply.map(item => item.kind)), [["set", "set"], ["add"]]);
  assert.equal([...partialGameSource(own, base.requests!).matchAll(/api\.arm\(\d+, \d+, 2\)/g)].length, 2);

  // What a rule's record does not hold stays refused, with the reason.
  const problem = async (body: string) => (await read(root(body))).errors.join("\n");
  assert.match(await problem(`sale.onFailed(player.schedule("later", 1000));`), /no game time/);
  assert.match(await problem(`sale.onFailed(guards([elapsed(5000), player.state.charge.add(1)]));`), /no game time/);
  assert.match(await problem(`player.on(told, guards([any, player.state.charge.add(1)]));`), /already|one reaction|twice/);
});

test("a merge action may branch, beside an event's own arms or not", async () => {
  const { games, errors } = await read(game(`player.registerEvent("fill", player.state.charge.atMost(1), guards(
  [player.state.charge.atLeast(1), player.state.charge.add(1)], [any, player.state.charge.add(2)]),
  match(player.state.charge, [5, player.state.charge.add(3)], [any, player.state.charge.subtract(1)]));`,
  `, root: "full", remoteReconciliation: "always"`));
  assert.deepEqual(errors, []);
  const ops = player(games!).operations;
  assert.deepEqual(ops.map(item => [item.key, item.reconcile, item.reconcileArms!.length]), [["fill:0", [], 2], ["fill:1", [], 2]]);
  const source = runtimeGameSource(player(games!));
  assert.match(source, /if \(n\.read\(0\) === 5\) \{\n\s+n\.add\(0, 3\);\n\s+\}\n\s+else if \(true\) \{\n\s+n\.subtract\(0, 1\);/);
});

test("a physical value is tested with is and match, in an event's recorded reads", async () => {
  const { games, errors } = await read(game(`player.registerEvent("fill", player.physical.level.is(4), match(player.physical.level,
  [4, player.state.charge.add(1)], [any, player.state.charge.add(2)]));`, `, root: "partial"`));
  if (errors.length) assert.fail(errors.join("\n"));
  const own = player(games!);
  assert.deepEqual(own.operations[0].predicates!.map(code => own.predicates[code - 1].source),
    ["capture", "captureAtMost", "capture", "captureAtMost"]);
});

test("the build warns of an arm the author wrote that never runs, at its own pair", async () => {
  // A warning, not an error.
  const source = game(`player.onEnter(charger, (self, dock) => guards(
  [self.state.charge.atMost(10), self.state.charge.add(1)],
  [self.state.charge.atMost(5), self.state.charge.add(2)],
  [self.state.charge.atLeast(dock.state.level), self.state.charge.add(3)],
  [any, self.state.charge.add(4)],
  [self.state.charge.atLeast(500), self.state.charge.add(5)],
));`);
  const { errors, warnings, warningsAt } = await read(source);
  assert.deepEqual(errors, []);
  // An arm's name says where it is.
  const at = (text: string) => `[game.ts:${source.slice(0, source.indexOf(text)).split("\n").length}]`;
  assert.deepEqual(warnings, [
    "1020 Arm 2 of this guards never runs: the build found no state where it holds and no earlier arm does " +
      `(enter(charger, self.state.charge.atMost(10)) ${at("[self.state.charge.atMost(10)")}); only the first arm that holds runs.`,
    "1020 Arm 5 of this guards never runs: the build found no state where it holds and no earlier arm does " +
      `(enter(charger, self.state.charge.atLeast(dock.state.level)) ${at("[self.state.charge.atLeast(dock")}; ` +
      `enter(charger, any) ${at("[any, self.state.charge.add(4)]")}); only the first arm that holds runs.`,
  ]);
  assert.deepEqual(warningsAt, ["[self.state.charge.atMost(5), self.state.charge.add(2)]",
    "[self.state.charge.atLeast(500), self.state.charge.add(5)]"]);
  // An arm that holds in no state has no earlier arm to blame; one out of a spread array is at its condition.
  const beyond = await read(game(`const arms = [0, 77].map(n => [player.state.charge.atLeast(n * 100), player.state.charge.add(n)] as const);
player.onEnter(charger, self => match(self.state.charge, [1, self.state.charge.add(1)], [7000, self.state.charge.add(2)]));
player.onEnter(charger.near, self => guards(...arms));`));
  assert.deepEqual(beyond.errors, []);
  assert.deepEqual(beyond.warnings, ["1020 Arm 2 of this match never runs: the build found no state where it holds.",
    "1020 Arm 2 of this guards never runs: the build found no state where it holds."]);
  assert.deepEqual(beyond.warningsAt, ["[7000, self.state.charge.add(2)]", "player.state.charge.atLeast(n * 100)"]);
  // A match arm whose value an earlier arm already matched; arms that test different values all run.
  const matched = await read(game(`player.onEnter(charger, (self, dock) => match(self.state.charge,
  [1, self.state.charge.add(1)], [dock.state.level, self.state.charge.add(2)], [1, self.state.charge.add(3)],
  [any, []], [2, []]));`));
  assert.deepEqual(matched.warnings!.map(item => item.split(":")[0]),
    ["1020 Arm 3 of this match never runs", "1020 Arm 5 of this match never runs"]);
  // Two branches in a sequence: some pairs of their arms never run together, but every arm written does run
  // (review finding 9).
  const paired = await read(game(`player.onEnter(charger, self => [
  guards([self.state.charge.atMost(5), self.state.charge.add(1)], [any, self.state.charge.add(2)]),
  guards([self.state.charge.atMost(5), self.state.seen.clear()], [any, self.state.seen.set(self.id)])]);`));
  assert.deepEqual([paired.errors, paired.warnings], [[], []]);
  // A second catch-all, which has no condition, is reported at its own pair, in its own binding (finding 9).
  const late = await read(game(`player.onEnter(charger, self => self.state.charge.add(1));
player.onLeave(charger, self => guards([any, self.state.charge.add(1)], [any, self.state.charge.add(2)]));`));
  assert.deepEqual(late.warningsAt, ["[any, self.state.charge.add(2)]"]);
});

test("an encounter's neighbor means nothing in another rule", async () => {
  const leak = "let met: any;\nplayer.onEnter(charger, (self, dock) => { met = dock; return self.state.charge.add(1); });\n";
  const elsewhere = /The operand must use the capture binding registered on this event/;
  // Its class's own events, the binder's, another encounter's callback.
  for (const rule of [
    `charger.onEnter(charger, self => guards([met.state.level.atLeast(3), self.state.level.set(1)]));`,
    `player.onEnter(charger.near, self => guards([met.state.level.atLeast(3), self.state.charge.add(1)]));`,
    `player.onLeave(charger.near, self => self.state.seen.set(met.id));`,
  ]) {
    assert.match(await refused(leak + rule), rule.includes("met.id") ? /A device id comes from/ : elsewhere, rule);
  }
  // Read in a rule registered as the definition runs, the neighbor is not there yet.
  assert.match(await refused(leak + `charger.registerEvent("y", met.state.level.atLeast(3), charger.state.level.set(1));`),
    /Running the game definition failed/);
  // The class by its own name is still the neighbor in the encounter.
  assert.deepEqual((await read(game(`const strong = charger.state.level.atLeast(3);
player.onEnter(charger, (self, dock) => guards([all(strong, dock.state.open.atLeast(1)), self.state.seen.set(charger.id)]));`))).errors, []);
});

test("an onLeave that matches on the neighbor's value reads the neighbor", async () => {
  const { errors, code } = await read(game(`player.onLeave(charger, (self, dock) =>
  match((dock as any).state.level, [3, self.state.charge.add(1)]));`)) as { errors: string[]; code?: number };
  assert.match(errors[0], /onLeave sees only the neighbor's id/);
  assert.equal(code, 1018);
});

test("one class owns a pair's relationship: both binding each other in onEnter, onLeave or a tick is refused", async () => {
  // The class declares it, a capturing tick too.
  const owners = {
    onEnter: (cls: string, other: string) => `${cls}.onEnter(${other}, self => self.state.${cls === "player" ? "charge.add(1)" : "open.set(1)"});`,
    onLeave: (cls: string, other: string) => `${cls}.onLeave(${other}, self => self.state.${cls === "player" ? "charge.add(1)" : "open.set(0)"});`,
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
player.onEnter(player, self => self.state.charge.add(1));
charger.onEnter(charger, (self, other) => self.state.open.set(other.state.open));`))).errors, []);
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
    assert.match(adapter, /"events\\tdraw\\t1\\nevents\\thome\\t4\\nevents\\tsurvey\\t7\\nevents\\twatch\\t8\\nstate\\t/);
    assert.doesNotMatch(adapter, /\\t(enter|leave)_/);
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
    assert.match(pack, /api\.encounter\(\d+, 1, 0\);/);
    assert.match(pack, /api\.where\(4, 131074, 1, 4294967295\);/);
    assert.match(pack, /api\.tick\(2, 1000, 10000\);/);
    assert.doesNotMatch(pack, /api\.abi\(2\)/);
    const adapter = await readFile(join(dir, "adapter-pack-generic.js"), "utf8");
    assert.doesNotMatch(adapter, /"enter_|"leave_|"drain"/);
  } finally { await rm(dir, { recursive: true, force: true }); }
});
