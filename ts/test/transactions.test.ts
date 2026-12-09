import assert from "node:assert/strict";
import { mkdtemp, readFile, readdir, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildGame, runGameDefinition } from "../analysis/game-build.js";
import { readDeviceClasses } from "../analysis/device-class.js";
import { partialGameSource } from "../analysis/runtime-game.js";
import { frameProblems, partialFrames } from "../analysis/partial-frames.js";
import { neighborhoodPlan } from "../analysis/neighborhood.js";
import { verifyScopedPackage } from "../analysis/scoped-verification.js";
import type { Capture, GameModel, TransactionRole } from "../analysis/game-model.js";

// tet/docs/neighborhood-interactions.md#transactions: authoring, build rules, generated logic, frames and the package.

const here = dirname(fileURLToPath(import.meta.url));
const authoring = join(here, "../../games/authoring.d.ts");
const packs = join(here, "../../games/partial-packs");

/** A charger (index 1) and a pack (index 3), a root class (0) and a ghost (2), around `body`. */
function game(body: string, options = ""): string {
  return `import { definePackage, DeviceClass, object, local, neighborhood, environment, physical, event, neighbor,
  present, all, sequence, seconds, minutes, transaction } from ${JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"))};
export const base = new DeviceClass("base", { state: object({
  sales: local.number({ min: 0, max: 100 }, 0), total: environment.GCounter(),
}) }, { singleton: true });
export const note = base.request("note", event.capture({ n: event.u32(0, 9) }), base.state.sales.add(1));
export const charger = new DeviceClass("charger", {
  physical: object({ lid: physical.Flag() }),
  state: object({
    open: neighborhood.number({ min: 0, max: 1 }, 1),
    stock: local.number({ min: 0, max: 1000 }, 1000),
    till: local.number({ min: 0, max: 1000 }, 0),
    last: local.number({ min: 0, max: 255 }, 0),
    flag: local.Flag(),
  }),
});
export const ghost = new DeviceClass("ghost", { state: object({ soul: local.number({ min: 0, max: 1 }, 1) }) });
export const pack = new DeviceClass("pack", {
  physical: object({ trigger: physical.Flag() }),
  state: object({
    points: local.number({ min: 0, max: 100 }, 30),
    charge: local.number({ min: 0, max: 360 }, 0),
    beam: neighborhood.number({ min: 0, max: 1 }, 0),
    receipt: local.number({ min: 0, max: 255 }, 0),
    fails: local.number({ min: 0, max: 100 }, 0),
  }),
});
const shop = neighbor(charger, { range: "near" });
${body}
export default definePackage({ classes: [base, charger, ghost, pack]${options} });
`;
}

/** A sale with two legs, a datum and every rule, around `extra`. */
const sale = (extra = "", options = `onPart: "loss", giveUpAfter: seconds(30), data: { id: event.u32(0, 255) }`) => `
export const sale = transaction("sale", { initiator: pack, responder: charger, ${options} });
sale.move(pack.state.points, charger.state.till, 10);
sale.move(charger.state.stock, pack.state.charge, 100);
${extra}`;
const buy = `pack.registerEvent("buy", shop, all(present(shop), pack.state.points.atLeast(10)), sale.start(shop, { id: pack.state.receipt }));`;

/** The device classes of `source`, or the build's error messages (never the diagnostics themselves). */
async function read(source: string): Promise<{ games?: GameModel[]; errors: string[] }> {
  const dir = await mkdtemp(join(tmpdir(), "tet-transactions-"));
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
      return { errors: [(error as Error).message] };
    }
  } finally { await rm(dir, { recursive: true, force: true }); }
}

async function refused(body: string, options = ""): Promise<string> {
  const { errors } = await read(game(body, options));
  assert.ok(errors.length, "the build refuses it");
  return errors.join("\n");
}

const named = (games: GameModel[], name: string) => games.find(item => item.classInfo?.name === name)!;
const part = (games: GameModel[], name: string): Omit<TransactionRole, "sourceNode"> => {
  const { sourceNode: _, ...rest } = named(games, name).transactions![0];
  return rest;
};

test("a transaction lowers to each side's part: role, mode, give-up time, counterpart, own legs, data and rules", async () => {
  const { games, errors } = await read(game(sale(`sale.respond(all(charger.state.open.atLeast(1), charger.physical.lid.atMost(0),
  charger.state.till.atMost(sale.data.id)), charger.state.last.set(sale.data.id));
sale.onSettled(pack.state.receipt.set(sale.data.id));
sale.onFailed(pack.state.fails.add(1));
${buy}`)));
  assert.deepEqual(errors, []);
  const id: Capture = { name: "id", code: 1, min: 0, max: 255, count: 1, payloadWord: 1 };
  // Fields in name order: pack beam 0, charge 1, fails 2, points 3, receipt 4; charger last 0, open 1, stock 2, till 3.
  assert.deepEqual(part(games!, "pack"), {
    name: "sale", code: 1, role: "initiator", onPart: "loss", giveUpAfter: 30_000, counterpart: 1,
    legs: [{ field: 3, amount: 10, gives: true }, { field: 1, amount: 100, gives: false }], data: [id],
    settled: { apply: [{ code: 5, kind: "set", value: 0, capture: 1, element: 0 }] },
    failed: { apply: [{ code: 3, kind: "add", value: 1 }] },
  });
  const responder = part(games!, "charger");
  assert.deepEqual({ ...responder, respond: undefined }, {
    name: "sale", code: 1, role: "responder", onPart: "loss", giveUpAfter: 30_000, counterpart: 3,
    legs: [{ field: 3, amount: 10, gives: false }, { field: 2, amount: 100, gives: true }], data: [id], respond: undefined,
  });
  assert.equal(responder.respond!.predicates.length, 3);
  assert.deepEqual(responder.respond!.apply, [{ code: 1, kind: "set", value: 0, capture: 1, element: 0 }]);
  assert.deepEqual(responder.respond!.physical!.map(({ name, code, payloadWord, observe }) => ({ name, code, payloadWord, observe })),
    [{ name: "physical.lid", code: 2, payloadWord: 2, observe: { kind: "physical", code: 0 } }]);

  // The start is no update of the action: the legs move natively. The event records its game time.
  const event = named(games!, "pack").operations.find(item => item.name === "buy")!;
  assert.deepEqual(event.apply, []);
  assert.deepEqual(event.start, { code: 1, owner: 1, args: [{ value: 0, valueField: 5 }] });
  assert.equal(event.timed, true);
  assert.equal(named(games!, "ghost").transactions, undefined);
});

test("atomic events: an output after a clamp reads the field before it, so reservations do not reach it", async () => {
  // Points are a giving leg of the sale; an open one reserves up to all of them, and the verifier
  // holds the reserve fixed while an input runs (`reserveVars`), so `subtractClamped` may stop anywhere above the
  // minimum. The send reads points before the event, so what it sends is what the field holds, clamp or not, sale or not.
  const tally = (update: string) => `pack.registerEvent("tally", pack.state.points.atLeast(0),
  sequence(${update}note.send({ n: pack.state.points })));`;
  const sent = async (body: string) => {
    const { games, errors } = await read(game(body));
    assert.deepEqual(errors, []);
    const { classes } = await verifyScopedPackage(games!, { timeoutMs: 5_000 });
    return classes.flat().find(item => item.deviceClass === "pack" && item.operation === "tally")!.outputBounds.status;
  };
  const plain = await sent(tally(""));
  assert.equal(await sent(tally("pack.state.points.subtractClamped(100), ")), plain);
  assert.equal(await sent(sale(`${buy}\n${tally("pack.state.points.subtractClamped(100), ")}`)), plain);
});

test("atomic events: an output after addClamped reads the field before it, room reserved or not", async () => {
  // Charge receives the sale's charge; an open one reserves room, so `addClamped` may stop
  // anywhere below the maximum. The send reads charge before the event.
  const fill = (update: string) => `export const level = base.request("level", event.capture({ c: event.u32(300, 360) }), base.state.sales.add(1));
pack.registerEvent("fill", pack.state.charge.atLeast(0),
  sequence(${update}level.send({ c: pack.state.charge })));`;
  const sent = async (body: string) => {
    const { games, errors } = await read(game(body));
    assert.deepEqual(errors, []);
    const { classes } = await verifyScopedPackage(games!, { timeoutMs: 5_000 });
    return classes.flat().find(item => item.deviceClass === "pack" && item.operation === "fill")!.outputBounds.status;
  };
  const plain = await sent(fill(""));
  assert.equal(plain, "disproven", "charge may be below the level's 300");
  assert.equal(await sent(fill("pack.state.charge.addClamped(400), ")), plain);
  assert.equal(await sent(sale(`${buy}\n${fill("pack.state.charge.addClamped(400), ")}`)), plain);
});

test("addClamped lowers to its native call, which only logic that uses it imports", async () => {
  const fill = (update: string) => `pack.registerEvent("fill", pack.state.charge.atMost(359), pack.state.charge.${update}(30));`;
  const { games, errors } = await read(game(fill("addClamped")));
  assert.deepEqual(errors, []);
  const pack = named(games!, "pack");
  assert.deepEqual(pack.operations.find(item => item.name === "fill")!.apply, [{ code: 2, kind: "addClamped", value: 30 }]);
  const source = partialGameSource(pack, []);
  assert.match(source, /addClamped: api\.addClamped/);
  assert.match(source, /n\.addClamped\(1, 30\);/);
  assert.doesNotMatch(partialGameSource(named(games!, "charger"), []), /addClamped/);
  const { games: added } = await read(game(fill("add")));
  assert.doesNotMatch(partialGameSource(named(added!, "pack"), []), /addClamped/);
});

test("the defaults: giveUpAfter 20 s, no data, a responder rule that always accepts", async () => {
  const { games, errors } = await read(game(sale("", `onPart: "doubling"`) +
    `pack.registerEvent("buy", shop, present(shop), sale.start(shop));`));
  assert.deepEqual(errors, []);
  assert.equal(part(games!, "pack").giveUpAfter, 20_000);
  assert.equal(part(games!, "pack").onPart, "doubling");
  assert.deepEqual(part(games!, "charger").respond, { predicates: [], apply: [] });
  assert.equal(part(games!, "pack").settled, undefined);
});

test("transactions are coded by name across the package", async () => {
  const { games, errors } = await read(game(sale("", `onPart: "loss"`) + `
export const haunt = transaction("haunt", { initiator: ghost, responder: pack, onPart: "doubling" });
haunt.move(ghost.state.soul, pack.state.points, 1);
const victim = neighbor(pack);
ghost.registerEvent("scare", victim, present(victim), haunt.start(victim));`));
  assert.deepEqual(errors, []);
  assert.deepEqual(named(games!, "pack").transactions!.map(item => [item.name, item.code, item.role]),
    [["haunt", 1, "responder"], ["sale", 2, "initiator"]]);
  assert.deepEqual(named(games!, "ghost").transactions!.map(item => [item.name, item.code, item.role, item.counterpart]),
    [["haunt", 1, "initiator", 3]]);
});

test("the build refuses transactions outside the rules", async () => {
  // Some are refused by the declarations' types already, before the analyzer.
  const cases: [string, RegExp][] = [
    [`transaction("x", { initiator: pack, responder: charger, onPart: "loss" });`, /moves nothing/],
    [sale("", `onPart: 1 as unknown as "loss"`), /onPart: "loss" or "doubling"/],
    [sale("", `giveUpAfter: seconds(5)`).replace(`giveUpAfter`, `onPart: "loss" as "loss", giveUpAfter`).replace("seconds(5)", "500"),
      /giveUpAfter must be from 1000 through 3600000 ms/],
    [sale("", `onPart: "loss", giveUpAfter: minutes(61)`), /giveUpAfter must be from 1000/],
    [sale("", `onPart: "loss", data: { a: event.u32(0, 1), b: event.u32(0, 1), c: event.u32(0, 1), d: event.u32(0, 1), e: event.u32(0, 1) }`),
      /at most 4 data words/],
    [sale("", `onPart: "loss", data: { a: event.list(2, event.u32(0, 1)) }`), /not lists|EventSpec<number>/],
    [`export const t = transaction("t", { initiator: pack, responder: base, onPart: "loss" });`, /root class takes no part/],
    [`export const t = transaction("t", { initiator: pack, responder: pack, onPart: "loss" });`, /two different classes/],
    [`export const t = transaction("t", { initiator: pack, responder: charger, onPart: "loss" });`, /moves nothing/],
    [`export const t = transaction("t", { initiator: pack, responder: charger, onPart: "loss" });
t.move(pack.state.beam, charger.state.till, 1);`, /U32Field<"neighborhood">' is not assignable to parameter of type 'U32Field<"local">'/],
    [`export const t = transaction("t", { initiator: pack, responder: charger, onPart: "loss" });
t.move(pack.state.points, charger.state.flag, 1);`, /FlagField<"local">' is not assignable/],
    [`export const t = transaction("t", { initiator: pack, responder: charger, onPart: "loss" });
t.move(pack.state.points, pack.state.charge, 1);`, /from one side's field to the other side's/],
    [`export const t = transaction("t", { initiator: pack, responder: charger, onPart: "loss" });
t.move(ghost.state.soul, charger.state.till, 1);`, /moves a state field of pack or charger/],
    [`export const t = transaction("t", { initiator: pack, responder: charger, onPart: "loss" });
t.move(pack.state.points, charger.state.till, 101);`, /leg amount must be a literal integer from 1 through 100/],
    [`export const t = transaction("t", { initiator: pack, responder: charger, onPart: "loss" });
t.move(pack.state.points, charger.state.till, 0);`, /leg amount must be a literal integer from 1/],
    [sale(`sale.move(pack.state.points, charger.state.till, 1);
sale.move(pack.state.points, charger.state.till, 1);
sale.move(pack.state.points, charger.state.till, 1);`, `onPart: "loss"`), /"sale" moves a field in one leg at most/],
    [sale(`sale.respond(); sale.respond();`, `onPart: "loss"`), /declares respond once/],
    [sale(`sale.onSettled(pack.state.fails.add(1)); sale.onSettled(pack.state.fails.add(1));`, `onPart: "loss"`),
      /declares onSettled once/],
    // start: only in an initiator event, with its own present binding of the responder class.
    [sale(`ghost.registerEvent("g", shop, present(shop), sale.start(shop));`, `onPart: "loss"`), /started by class "pack"/],
    [sale(`pack.registerEvent("buy", shop, pack.state.points.atLeast(10), sale.start(shop));`, `onPart: "loss"`),
      /guard must test present\(n\)/],
    [sale(`const other = neighbor(ghost);
pack.registerEvent("buy", other, present(other), sale.start(other));`, `onPart: "loss"`), /Types of property 'state' are incompatible/],
    [sale(`pack.registerEvent("buy", pack.state.points.atLeast(10), sale.start(shop));`, `onPart: "loss"`),
      /neighbor binding registered on this event/],
    [sale(`pack.registerEvent("buy", shop, present(shop), sequence(sale.start(shop), sale.start(shop)));`, `onPart: "loss"`),
      /starts at most one transaction/],
    [sale(`pack.on(base.timelineEvent("n", {}), sale.start(shop));`, `onPart: "loss"`), /Declare requests and timeline events|Only events/],
    [sale(`sale.onSettled(sale.start(shop));`, `onPart: "loss"`), /Only events of a transaction's initiator class start it/],
    // The rules: own fields, physical state (responder only) and data; no requests, schedules or LVar thresholds.
    [sale(`sale.respond(pack.state.points.atLeast(1));`, `onPart: "loss"`), /not this class's/],
    [sale(`sale.respond(base.state.total.atLeast(1));`, `onPart: "loss"`), /their own class's fields/],
    [sale(`sale.respond(note.send({ n: 1 }));`, `onPart: "loss"`), /send no requests/],
    [sale(`sale.onFailed(pack.state.fails.set(pack.physical.trigger));`, `onPart: "loss"`), /read no physical state/],
    [sale(`sale.onSettled(pack.state.charge.add(sale.data.id));`, `onPart: "loss"`), /Property 'id' does not exist/],
  ];
  const wrong: string[] = [];
  for (const [body, pattern] of cases) {
    const { errors } = await read(game(body));
    if (!errors.length || !pattern.test(errors.join("\n"))) wrong.push(`${body}\n  => ${errors.join(" | ") || "accepted"}`);
  }
  assert.deepEqual(wrong, []);
});

test("a guest trades only with its hosts; a game with a full root in the default mode has transactions", async () => {
  const guest = (other: string) => game(`export const card = new DeviceClass("card", { state: object({
  n: local.number({ min: 0, max: 9 }, 0) }) }, { guest: { hosts: ["charger"] } });
export const t = transaction("t", { initiator: card, responder: ${other}, onPart: "loss" });
t.move(card.state.n, ${other}.state.${other === "charger" ? "till" : "points"}, 1);
${other === "charger" ? `const at = neighbor(charger);
card.registerEvent("pay", at, present(at), t.start(at));` : ""}`).replace("classes: [base, charger, ghost, pack]", "classes: [base, card, charger, ghost, pack]");
  assert.deepEqual((await read(guest("charger"))).errors, []);
  assert.match((await read(guest("pack"))).errors.join("\n"), /A guest class trades only with a class that hosts it/);
  // Only the sale's requests to the root are refused under a full root.
  const full = await refused(sale(buy), `, root: "full"`);
  assert.match(full, /1003 A request type needs a game with a partial root/);
  assert.doesNotMatch(full, /Transaction "sale"/);
});

test("a leg's amount is a literal or a data word; moveUpTo moves as much as fits, only within a visit", async () => {
  // A data word, over the radio too: the start gives it, the offer and the reports carry it.
  const { games, errors } = await read(game(`export const t = transaction("t", { initiator: pack, responder: charger,
  onPart: "loss", data: { a: event.u32(0, 9), n: event.u32(0, 50) } });
t.move(pack.state.points, charger.state.till, t.data.n);
pack.registerEvent("pay", shop, present(shop), t.start(shop, { a: 1, n: pack.state.receipt }));`));
  assert.deepEqual(errors, []);
  assert.deepEqual(part(games!, "pack").legs, [{ field: 3, amount: 0, gives: true, datum: 2 }]);

  // As much as fits needs both sides' states, which only a visit holds: one side is a guest.
  const card = (other: string, leg: string) => game(`export const card = new DeviceClass("card", { state: object({
  n: local.number({ min: 0, max: 9 }, 0) }) }, { guest: { hosts: ["charger"] } });
export const t = transaction("t", { initiator: card, responder: ${other}, onPart: "loss", data: { most: event.u32(0, 9) } });
${leg}`).replace("classes: [base, charger, ghost, pack]", "classes: [base, card, charger, ghost, pack]");
  const fits = await read(card("charger", "t.moveUpTo(charger.state.stock, card.state.n, t.data.most);"));
  assert.deepEqual(fits.errors, []);
  assert.deepEqual(named(fits.games!, "card").transactions![0].legs, [{ field: 0, amount: 0, gives: false, datum: 1, upTo: true }]);
  const refusedWith = async (source: string) => (await read(source)).errors.join("\n");
  assert.match(await refusedWith(game(`export const t = transaction("t", { initiator: pack, responder: charger, onPart: "loss",
  data: { most: event.u32(0, 9) } });
t.moveUpTo(pack.state.points, charger.state.till, t.data.most);`)), /only a visit can tell: one side must be a guest class/);
  assert.match(await refusedWith(card("charger", "t.moveUpTo(charger.state.stock, card.state.n, 3 as never);")),
    /moveUpTo takes its most as a data word/);
  assert.match(await refusedWith(card("charger", "t.moveUpTo(charger.state.stock, card.state.n, t.data.most);")
    .replace("most: event.u32(0, 9)", "most: event.u32(1, 9)")), /its data word's minimum must be 0/);
  // Each leg checks its own field, so two legs on one field could overdraw it together.
  assert.match(await refusedWith(card("charger", `t.move(card.state.n, charger.state.till, 1);
t.move(charger.state.stock, card.state.n, 1);`)), /"t" moves a field in one leg at most/);
});

test("the offer and the responder's ending must fit one frame", () => {
  const datum = (name: string): Capture => ({ name, code: 1, min: 0, max: 0xffff_ffff, count: 1, payloadWord: 1 });
  const physical = (count: number): Capture[] => Array.from({ length: count }, (_, i) =>
    ({ name: `physical.p${i}`, code: i + 5, min: 0, max: 0xffff_ffff, count: 1, payloadWord: i + 5, observe: { kind: "physical", code: i } }));
  const side = (role: "initiator" | "responder", data: number, reads: number): GameModel => ({
    classInfo: { name: role, code: 1, singleton: false }, fields: [], targets: [], predicates: [], operations: [],
    transactions: [{ name: "t", code: 1, role, onPart: "loss", giveUpAfter: 20_000, counterpart: 0, legs: [],
      data: Array.from({ length: data }, (_, i) => datum(`d${i}`)),
      ...(role === "responder" ? { respond: { predicates: [], apply: [], physical: physical(reads) } } : {}) }],
  });
  assert.equal(partialFrames.offerFixedBytes + 4 * 4, 45, "four u32 data values always fit an offer");
  assert.deepEqual(frameProblems([side("initiator", 4, 0)], "partial"), []);
  // 32 fixed bytes, the data among them, and 4 a u32 physical value: 348 fit one uplink event's 1,427 bytes (1,424),
  // 349 do not (1,428), as a full root gets the record whole.
  assert.deepEqual(frameProblems([side("responder", 4, 348)], "partial"), []);
  const [problem] = frameProblems([side("responder", 4, 349)], "partial");
  assert.match(problem.message, /The response of responder to transaction "t" in its ending \(R record\) may take 1428 bytes \(32 fixed \+ 1396/);
});

test("a responder does not hear its initiators: it resends an accept without knowing whether one is near", async () => {
  const { games, errors } = await read(game(sale(`pack.registerEvent("buy", shop, present(shop), sale.start(shop));`,
    `onPart: "loss"`)));
  assert.deepEqual(errors, []);
  const plan = neighborhoodPlan(games!, () => true);
  // Classes: base 0, charger 1, ghost 2, pack 3. The pack binds chargers, so chargers advertise; nobody hears packs.
  assert.deepEqual(plan.classes[1].listens, []);
  assert.deepEqual(plan.classes[3].listens.map(item => item.classIndex), [1]);
  assert.ok(plan.classes[1].advertise);
  assert.equal(plan.classes[3].advertise, undefined);
});

test("generated logic: each side registers its part, its rules are entries, and the start is native", async () => {
  const { games, errors } = await read(game(sale(`sale.respond(charger.physical.lid.atMost(0), charger.state.last.set(sale.data.id));
sale.onSettled(pack.state.receipt.set(sale.data.id));
sale.onFailed(pack.state.fails.add(1));
${buy}`)));
  assert.deepEqual(errors, []);
  const initiator = partialGameSource(named(games!, "pack"), []).split("\n");
  assert.ok(initiator.some(line => line.includes(", pushTimelineEvent: api.pushTimelineEvent, start: api.start };")));
  const tail = (lines: string[], from: string, count: number) => lines.slice(lines.indexOf(from), lines.indexOf(from) + count);
  assert.deepEqual(tail(initiator, "  api.transaction(1, 1, 0, 30000, 1);", 4), [
    "  api.transaction(1, 1, 0, 30000, 1);",
    "  api.leg(1, 1, 3, 10, 1, 0, 0);",
    "  api.leg(1, 1, 1, 100, 0, 0, 0);",
    "  api.transactionData(1, 1, 0, 255, 1);",
  ]);
  assert.ok(initiator.indexOf("  api.transactionData(1, 1, 0, 255, 1);") < initiator.findIndex(line => line.startsWith("  api.event(")));
  assert.deepEqual(tail(initiator, "  api.settled(2, 1);", 4), [
    "  api.settled(2, 1);",
    "  api.captureDefinition(2, 1, 0, 255, 1, 1);",
    "  api.failed(3, 1);",
    "  api.captureDefinition(3, 1, 0, 255, 1, 1);",
  ]);
  assert.ok(initiator.includes("  api.recordTime(1);"));
  assert.ok(initiator.includes("      n.start(1, n.capture(1, 0), [n.read(4)]);"));
  assert.deepEqual(tail(initiator, "    case 2:", 6), [
    "    case 2:", "      if (phase === 0) return true;", "      n.set(4, n.capture(1, 0));", "      return true;",
    "    case 3:", "      if (phase === 0) return true;",
  ]);

  const responder = partialGameSource(named(games!, "charger"), []).split("\n");
  assert.ok(!responder.some(line => line.includes("start: api.start")), "a responder that starts nothing keeps its n");
  assert.deepEqual(tail(responder, "  api.transaction(1, 2, 0, 30000, 3);", 4), [
    "  api.transaction(1, 2, 0, 30000, 3);",
    "  api.leg(1, 2, 3, 10, 0, 0, 0);",
    "  api.leg(1, 2, 2, 100, 1, 0, 0);",
    "  api.transactionData(1, 2, 0, 255, 1);",
  ]);
  assert.deepEqual(tail(responder, "  api.respond(1, 1);", 3), [
    "  api.respond(1, 1);",
    "  api.captureDefinition(1, 1, 0, 255, 1, 1);",
    "  api.observe(1, 2, 0, 1, 7, 0, 0, 0);",
  ]);
  assert.deepEqual(tail(responder, "    case 1:", 4), [
    "    case 1:", "      if (phase === 0) return n.capture(2, 0) <= 0;", "      n.set(0, n.capture(1, 0));", "      return true;",
  ]);
});

/** Class entries of a package: flags, the b5 mask and the logic. */
function packageClasses(bytes: Uint8Array) {
  const view = Buffer.from(bytes);
  let at = 0;
  const u = (width: 1 | 2 | 4) => { const value = view.readUIntLE(at, width); at += width; return value; };
  const str = (width: 1 | 2 | 4) => { const length = u(width); const text = view.toString("utf8", at, at + length); at += length; return text; };
  assert.equal(u(1), 71);
  str(2); u(4); u(1); u(1); u(1); u(4);
  for (let keys = u(2); keys; --keys) {
    u(4); str(1); u(1); u(4); u(4);
    for (let labels = u(1); labels; --labels) { str(1); u(4); }
  }
  for (let environment = u(1); environment; --environment) { u(4); u(1); u(4); u(4); }
  return Array.from({ length: u(2) }, () => {
    const name = str(2);
    const flags = u(1);
    if (flags & 8) {
      u(4);
      for (let values = u(1); values; --values) { u(4); u(1); u(4); }
    }
    const heard = flags & 16 ? u(4) : 0;
    for (let i = 0; i < 32; ++i) if ((heard >>> i) & 1) u(4);
    const responds = flags & 32 ? u(4) : 0;
    for (let keys = u(1); keys; --keys) u(2);
    return { name, flags, heard, responds, logic: str(4) };
  });
}

test("partial-packs: sale and trap build; the package marks responders; starting events never merge", async () => {
  const out = await mkdtemp(join(tmpdir(), "tet-transactions-gb-"));
  try {
    const result = await buildGame(join(packs, "tsconfig.json"), out, { timeoutMs: 2_000 });
    const errors = result.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
      .map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n"));
    assert.deepEqual(errors, []);
    // Classes: base 0, charger 1, ghost 2, pack 3. The charger responds to packs (sale), the pack to ghosts (trap); a
    // class hears only the classes it reads or binds.
    const classes = packageClasses(await readFile(join(out, "package.bin")));
    assert.deepEqual(classes.map(item => [item.name, item.flags & 32, item.responds]),
      [["base", 0, 0], ["charger", 32, 1 << 3], ["ghost", 0, 0], ["pack", 32, 1 << 2]]);
    assert.deepEqual(classes.map(item => [item.heard, item.flags & 8]), [[0, 0], [0, 8], [1 << 3, 0], [1 << 1, 8]]);

    const files = await readdir(out);
    assert.ok(files.includes("adapter-ghost-generic.js"));
    const lines = (name: string) => classes.find(item => item.name === name)!.logic.split("\n")
      .filter(line => /api\.(transaction|leg|transactionData|respond|settled|failed)\(|n\.start\(/.test(line));
    assert.deepEqual(lines("charger"), ["  api.transaction(1, 2, 0, 20000, 3);", "  api.leg(1, 2, 2, 10, 0, 0, 0);",
      "  api.leg(1, 2, 1, 100, 1, 0, 0);", "  api.respond(3, 1);"]);
    assert.deepEqual(lines("ghost"), ["  api.transaction(2, 1, 1, 20000, 3);", "  api.leg(2, 1, 1, 1, 1, 0, 0);",
      "      n.start(2, n.capture(1, 0), []);"]);
    assert.deepEqual(lines("pack"), ["  api.transaction(1, 1, 0, 20000, 1);", "  api.leg(1, 1, 4, 10, 1, 0, 0);",
      "  api.leg(1, 1, 3, 100, 0, 0, 0);", "  api.transaction(2, 2, 1, 20000, 2);", "  api.leg(2, 2, 7, 1, 0, 0, 0);",
      "  api.respond(9, 2);", "      n.start(1, n.capture(1, 0), []);"]);
  } finally { await rm(out, { recursive: true, force: true }); }
});
