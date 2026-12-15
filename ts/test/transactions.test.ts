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

// docs/rules.md: authoring, build rules, generated logic, frames and the package.

const here = dirname(fileURLToPath(import.meta.url));
const authoring = join(here, "../../games/authoring.d.ts");
const packs = join(here, "../../games/partial-packs");

/** A charger (index 0), a ghost (1) and a pack (2), with the game (3), around `body`; a partial root unless `options` says. */
function game(body: string, options = ""): string {
  return `import { absent, definePackage, defineGame, deviceClass, physical, event, all, sequence, setup, seconds, minutes, transaction, guards, run, literal, least, minus, Flag, Sum, indexed, device, number, ring } from ${JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"))};
export const game = defineGame({ state: {
  local: { sales: number({ min: 0, max: 100 }, 0) },
  global: { total: Sum() },
} });
export const note = game.request("note", { n: event.u32(0, 9) });
game.on(note, game.state.local.sales.add(1));
export const charger = deviceClass({
  name: "charger",
  physical: { lid: physical.Flag() },
  state: {
    local: {
      stock: number({ min: 0, max: 1000 }, 1000),
      till: number({ min: 0, max: 1000 }, 0),
      last: number({ min: 0, max: 255 }, 0),
      zflag: Flag(),
    },
    neighborhood: { open: number({ min: 0, max: 1 }, 1) },
  },
});
export const ghost = deviceClass({ name: "ghost", state: { local: { soul: number({ min: 0, max: 1 }, 1) } } });
export const pack = deviceClass({
  name: "pack",
  physical: { trigger: physical.Flag() },
  state: {
    local: {
      points: number({ min: 0, max: 100 }, 30),
      charge: number({ min: 0, max: 360 }, 0),
      receipt: number({ min: 0, max: 255 }, 0),
      fails: number({ min: 0, max: 100 }, 0),
      seen: device(),
      log: ring(4, { min: 0, max: 9 }),
    },
    neighborhood: { beam: number({ min: 0, max: 1 }, 0) },
  },
});
const shop = charger.near;
${body}
export default definePackage({ classes: [charger, ghost, pack]${options.includes("root:") ? "" : ', root: "partial"'}${options} });
`;
}

/**
 * The pack's purchase: 10 points for 100 charge, a write in each half for each way; what `request` and `response` add
 * to their halves, and the rule's `condition`s besides its neighbor.
 */
const buy = (request = "", response = "", options = `onPart: "assumeFailed", giveUpAfter: seconds(30)`,
  condition = "all(shop, pack.state.local.points.atLeast(10))") => `
pack.on("buy", transaction({ ${options} })
  .request([pack.state.local.points.subtract(10), pack.state.local.charge.add(100)${request}])
  .response(${response}[charger.state.local.till.add(10), charger.state.local.stock.subtract(100)])).precondition(${condition});`;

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

test("two devices of one class trade: the class has both parts, and each half names its own device's fields", async () => {
  const { games, errors } = await read(game(`pack.onEnter(pack.near, transaction({ onPart: "assumeFailed" })
  .request(pack.state.local.fails.atMost(9), [pack.state.local.points.subtract(5), pack.state.local.receipt.add(1)])
  .response(pack.state.local.fails.atMost(9), [pack.state.local.charge.add(5), pack.state.local.receipt.add(pack.state.local.fails)]));`));
  assert.deepEqual(errors, []);
  const parts = named(games!, "pack").transactions!.map(({ sourceNode: _, ...rest }) => rest);
  // Fields in name order: beam 0, charge 1, fails 2, log, points 3, receipt 4, seen.
  assert.deepEqual(parts.map(item => [item.role, item.code, item.counterpart, item.writes]), [
    ["initiator", 1, 2, true],
    ["responder", 1, 2, true],
  ]);
  // The response reads and writes the responder's own fields: no word of the initiator's carries them.
  assert.deepEqual(parts[1].data, []);
  const respond = parts[1].respond!;
  assert.deepEqual(respond.apply, [{ code: 2, kind: "add", value: 5 }, { code: 5, kind: "add", value: 0, valueField: 3 }]);
});

test("a transaction lowers to each side's part: role, mode, give-up time, counterpart, whether the response writes, data and rules", async () => {
  const { games, errors } = await read(game(`const sale = transaction({ onPart: "assumeFailed", giveUpAfter: seconds(30), offer: { receipt: pack.state.local.receipt } });
pack.on("buy", sale
  .request(pack.state.local.fails.atMost(9), [pack.state.local.points.subtract(10), pack.state.local.charge.add(100), pack.state.local.receipt.set(7)])
  .response(all(charger.state.neighborhood.open.atLeast(1), charger.physical.lid.atMost(0), charger.state.local.till.atMost(sale.offer.receipt)),
    [charger.state.local.till.add(10), charger.state.local.stock.subtract(100), charger.state.local.last.set(sale.offer.receipt)]))
  .precondition(all(shop, pack.state.local.points.atLeast(10)));`));
  assert.deepEqual(errors, []);
  // The response reads the pack's receipt in the offer, which passes the field on.
  const word = { name: "offer:receipt", code: 1, min: 0, max: 255, count: 1, payloadWord: 1, passOn: 5 };
  // Fields in name order: pack beam 0, charge 1, fails 2, points 3, receipt 4; charger last 0, open 1, stock 2, till 3.
  assert.deepEqual(part(games!, "pack"), {
    name: "pack.buy", code: 1, role: "initiator", onPart: "assumeFailed", giveUpAfter: 30_000, counterpart: 0,
    writes: true, data: [], offer: [word], answer: [],
    settled: { apply: [{ code: 4, kind: "subtract", value: 10 }, { code: 2, kind: "add", value: 100 }, { code: 5, kind: "set", value: 7 }] },
  });
  const responder = part(games!, "charger");
  assert.deepEqual({ ...responder, respond: undefined }, {
    name: "pack.buy", code: 1, role: "responder", onPart: "assumeFailed", giveUpAfter: 30_000, counterpart: 2,
    writes: true, data: [], offer: [word], answer: [],
    respond: undefined,
  });
  assert.equal(responder.respond!.predicates.length, 3);
  assert.deepEqual(responder.respond!.apply.map(item => item.kind), ["add", "subtract", "set"]);
  assert.deepEqual(responder.respond!.apply[2], { code: 1, kind: "set", value: 0, capture: 1, element: 0 });
  assert.deepEqual(responder.respond!.physical!.map(({ name, code, payloadWord, observe }) => ({ name, code, payloadWord, observe })),
    [{ name: "physical.lid", code: 2, payloadWord: 2, observe: { kind: "physical", code: 0 } }]);

  // The start is no update of the action: the request is held back. The event records its game time, and the request's
  // condition is one more of its own.
  const event = named(games!, "pack").operations.find(item => item.name === "buy")!;
  assert.deepEqual(event.apply, []);
  assert.deepEqual(event.start, { code: 1, owner: 1, args: [{ value: 0, valueField: 5 }] });
  assert.equal(event.timed, true);
  assert.equal(event.predicates!.length, 3, "its neighbor there, its precondition and the request's condition");
  assert.equal(named(games!, "ghost").transactions, undefined);
});

test("a request is the action held back: numbers of any reach, changed in any way", async () => {
  const { games, errors } = await read(game(`
pack.on("buy", transaction({ onPart: "assumeFailed" })
  .request(pack.state.local.points.atLeast(10), [pack.state.local.points.subtract(game.params.cost), pack.state.local.points.subtractClamped(5), pack.state.neighborhood.beam.set(1),
    pack.state.local.charge.add(shop.state.open)])
  .response(charger.state.neighborhood.open.atLeast(1), [charger.state.local.stock.subtract(100), charger.state.local.till.add(game.params.cost)])).precondition(shop);
const pay = transaction({ onPart: "assumeFailed", offer: { cost: game.params.cost } });
pack.on("pay", pay.request(pack.state.local.points.subtract(game.params.cost)).response(charger.state.local.till.add(pay.offer.cost))).precondition(shop);`)
    .replace("defineGame({", "defineGame({ params: { cost: setup.number({ min: 1, max: 9 }) },"));
  assert.deepEqual(errors, []);
  const pack = part(games!, "pack"), charger = part(games!, "charger");
  assert.deepEqual([pack.writes, charger.writes], [true, true]);
  assert.deepEqual(pack.settled!.apply.map(item => item.kind), ["subtract", "subtractClamped", "set", "add"]);
  assert.deepEqual(charger.respond!.apply.map(item => item.kind), ["subtract", "add"]);
  const pay = named(games!, "pack").transactions![1];
  assert.deepEqual(pay.offer.map(item => [item.min, item.max]), [[1, 9]]);
});

test("an encounter starts a transaction, given as its action or returned by its function", async () => {
  // The example of the form (docs/rules.md).
  const started = async (action: string) => {
    const { games, errors } = await read(`import { definePackage, defineGame, deviceClass, transaction, Flag, Sum, device, number, ring } from ${JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"))};
const game = defineGame({ });
const shop = deviceClass({ name: "shop", state: { local: { open: number({ min: 0, max: 1 }, 1),
  gold: number({ min: 0, max: 999 }, 0), potions: number({ min: 0, max: 9 }, 9) } } });
const player = deviceClass({ name: "player", state: { local: { gold: number({ min: 0, max: 99 }, 50),
  potions: number({ min: 0, max: 9 }, 0), refusals: number({ min: 0, max: 99 }, 0) } } });
player.onEnter(shop.near, ${action});
export default definePackage({ classes: [shop, player] });`);
    assert.deepEqual(errors, []);
    const { sourceNode: _, ...rest } = named(games!, "player").transactions![0];
    return rest;
  };
  const chain = `transaction({ onPart: "assumeFailed" })
  .request(player.state.local.gold.atLeast(10), [player.state.local.gold.subtract(10), player.state.local.potions.add(1)])
  .response(shop.state.local.open.atLeast(1), [shop.state.local.gold.add(10), shop.state.local.potions.subtract(1)])`;
  const plain = await started(chain);
  assert.deepEqual(plain.settled!.apply.map(item => item.kind), ["subtract", "add"]);
  assert.deepEqual(await started(`() => ${chain}`), plain);
});

test("a half may be a JS callback; its test of the neighbor's values runs before the offer, so nothing travels", async () => {
  const { games, errors } = await read(game(`pack.on("buy", transaction({ onPart: "assumeFailed" })
  .request(all(run(({ local }) => local.points > 9), shop.state.open.atLeast(1)), run(({ local, api }) => { local.points -= 10; }))
  .response(run(() => true), run(({ local }) => { local.till += 10; }))).precondition(shop);`));
  assert.deepEqual(errors, []);
  const pack = part(games!, "pack");
  assert.equal(pack.writes, true);
  assert.deepEqual(pack.settled!.apply.map(item => item.kind), ["callback"]);
  // The request's test is part of the event's, before the offer: no later rule reads the neighbor's value, so no word
  // carries it.
  assert.deepEqual([pack.data, pack.offer, pack.check], [[], [], undefined]);
  assert.equal(named(games!, "pack").operations.find(item => item.name === "buy")!.predicates!.length, 3,
    "its neighbor there, its precondition and the request's test");
  assert.deepEqual(named(games!, "charger").transactions![0].respond!.apply.map(item => item.kind), ["callback"]);
});

test("messages: the offer and the answer lower to words after the data, each read only by the other half", async () => {
  const { games, errors } = await read(game(`const quote = transaction({ onPart: "assumeFailed",
  offer: { points: pack.state.local.points },
  answer: { price: charger.state.local.last, open: event.flag(charger.state.local.stock.atLeast(100)) } });
pack.on("quote", quote
  .request(quote.answer.open.atLeast(1), pack.state.local.points.subtract(quote.answer.price))
  .response(quote.offer.points.atLeast(5), charger.state.local.till.add(charger.state.local.last))).precondition(shop);`));
  assert.deepEqual(errors, []);
  // Entries by name: the offer's after the data, then the answer's. A field passed on names its sender's field (index + 1):
  // pack points 3, charger last 0.
  const offer = [{ name: "offer:points", code: 1, min: 0, max: 100, count: 1, payloadWord: 1, passOn: 4 }];
  const answer = [{ name: "answer:open", code: 2, min: 0, max: 1, count: 1, payloadWord: 2 },
    { name: "answer:price", code: 3, min: 0, max: 255, count: 1, payloadWord: 3, passOn: 1 }];
  const pack = part(games!, "pack"), charger = part(games!, "charger");
  assert.deepEqual([pack.offer, pack.answer, charger.offer, charger.answer], [offer, answer, offer, answer]);
  // The request's amount is the answer's price: the initiator makes it at the accept (late), and tests the answer then.
  assert.equal(pack.check!.late, true);
  assert.equal(pack.check!.predicates.length, 1);
  // The responder makes the answer: a test as 1 or 0, a field passed on.
  assert.deepEqual(charger.reply!.map(item => [item.valueField, item.holds?.length]), [[undefined, 1], [1, undefined]]);

  const initiator = partialGameSource(named(games!, "pack"), []).split("\n").map(line => line.trim());
  assert.ok(initiator.includes(`api.transaction(1, 1, 2, 20000, 0, "quote");`), "loss, and the response writes");
  assert.deepEqual(initiator.filter(line => line.startsWith("api.transactionData(")),
    ["api.transactionData(1, 1, 0, 100, 1, 1, 4);", "api.transactionData(1, 1, 0, 1, 1, 2, 0);", "api.transactionData(1, 1, 0, 255, 1, 2, 1);"]);
  // Its test of the answer is the settled export's part 2: it takes its amount at the accept.
  assert.ok(initiator.some(line => /^api\.settled\(\d+, 1, 2\);$/.test(line)));
  assert.ok(initiator.some(line => /^n\.start\(1, n\.capture\(1, 0\), \[n\.read\(3, 6\)\]\);$/.test(line)));
  const responder = partialGameSource(named(games!, "charger"), []).split("\n").map(line => line.trim());
  assert.ok(responder.some(line => /^api\.respond\(\d+, 1, 1\);$/.test(line)));
  assert.ok(responder.some(line => /^n\.reply\(1, \[\(\(n\.read\(2\) >= 100\) \? 1 : 0\), n\.read\(0, 6\)\]\);$/.test(line)));
});

test("messages: the build refuses a half that reads its own message, an entry it cannot carry, and one nobody reads", async () => {
  const on = (options: string, chain: string) => `const t = transaction({ onPart: "assumeFailed", ${options} });
pack.on("t", t${chain}).precondition(shop);`;
  const cases: [string, RegExp][] = [
    [on(`offer: { p: pack.state.local.points }`, `.request(t.offer.p.atLeast(1), []).response(t.offer.p.atLeast(1), [])`),
      /A request reads the other side's message, t\.answer/],
    [on(`answer: { p: charger.state.local.last }`, `.request(t.answer.p.atLeast(1), []).response(t.answer.p.atLeast(1), [])`),
      /A response reads the other side's message, t\.offer/],
    [on(`answer: { p: charger.state.local.last }`, `.response([])`), /No request reads this answer/],
    [on(`offer: { p: pack.state.local.points }`, `.response([])`), /No response reads this offer/],
    [on(`offer: { p: charger.state.local.last }`, `.response(t.offer.p.atLeast(1), [])`), /An offer entry is a number field of the initiator \(pack\)/],
    // A device id: the types refuse it, and the build too.
    [on(`offer: { p: pack.state.local.seen }`, `.response(t.offer.p.atLeast(1), [])`), /not assignable to type 'ReadableU32Field \| MessageSpec'/],
    [on(`offer: { p: pack.state.local.seen as any }`, `.response(t.offer.p.atLeast(1), [])`), /An offer entry is a number field/],
    [`pack.on("x", note.send({ n: 1 }));\nexport const bad = game.request("bad", { n: event.u32(0, 9, 3) as any });\ngame.on(bad, []);`,
      /event\.u32\(min, max, value\) is an entry of a transaction's message/],
  ];
  const wrong: string[] = [];
  for (const [body, pattern] of cases) {
    const { errors } = await read(game(body));
    if (!errors.length || !pattern.test(errors.join("\n"))) wrong.push(`${body}\n  => ${errors.join(" | ") || "accepted"}`);
  }
  assert.deepEqual(wrong, []);
});

test("messages: an accept carries the answer, which must fit one frame", () => {
  const entry = (name: string): Capture => ({ name, code: 1, min: 0, max: 0xffff_ffff, count: 1, payloadWord: 1 });
  const initiator = (answer: number): GameModel => ({
    classInfo: { name: "initiator", code: 1, root: false }, fields: [], targets: [], predicates: [], operations: [],
    transactions: [{ name: "t", code: 1, role: "initiator", onPart: "assumeFailed", giveUpAfter: 20_000, counterpart: 0, writes: false,
      data: [entry("d0"), entry("d1"), entry("d2"), entry("d3")], offer: [entry("o0"), entry("o1"), entry("o2"), entry("o3")],
      answer: Array.from({ length: answer }, (_, i) => entry(`a${i}`)) }],
  });
  // 18 fixed bytes and 8 u32 words fit an offer; 14 fixed bytes and 4 u32 entries an accept.
  assert.equal(partialFrames.answerFixedBytes, 14);
  assert.deepEqual(frameProblems([initiator(4)], "partial"), []);
});

test("a chain two arms share is one transaction; its guards are the arm's", async () => {
  const { games, errors } = await read(game(`const sale = transaction({ onPart: "assumeFailed" })
  .request(pack.state.local.points.subtract(10)).response(charger.state.local.till.add(10));
pack.on("buy", guards().when(pack.state.local.fails.atLeast(5), [pack.state.local.fails.set(0), sale])
  .when(pack.state.local.fails.atMost(4), sale)).precondition(shop);
pack.on("other", transaction({ onPart: "assumeFailed" }).request(pack.state.local.points.subtract(1))).precondition(shop);`));
  assert.deepEqual(errors, []);
  assert.deepEqual(named(games!, "pack").transactions!.map(item => [item.name, item.code]), [["pack.buy", 1], ["pack.other", 2]]);
  assert.deepEqual(named(games!, "pack").operations.filter(item => item.start).map(item => item.start!.code), [1, 1, 2]);
});

test("atomic events: an output after a clamp reads the field before it, so reservations do not reach it", async () => {
  // Points are a giving leg of the sale; an open one reserves up to all of them, and the verifier
  // holds the reserve fixed while an input runs (`reserveVars`), so `subtractClamped` may stop anywhere above the
  // minimum. The send reads points before the event, so what it sends is what the field holds, clamp or not, sale or not.
  const tally = (update: string) => `pack.on("tally", sequence(${update}note.send({ n: pack.state.local.points })))
    .precondition(pack.state.local.points.atLeast(0));`;
  const sent = async (body: string) => {
    const { games, errors } = await read(game(body));
    assert.deepEqual(errors, []);
    const { classes } = await verifyScopedPackage(games!, { resourceLimit: 10_000_000 });
    return classes.flat().find(item => item.deviceClass === "pack" && item.operation === "tally")!.outputBounds.status;
  };
  const plain = await sent(tally(""));
  assert.equal(await sent(tally("pack.state.local.points.subtractClamped(100), ")), plain);
  assert.equal(await sent(`${buy()}\n${tally("pack.state.local.points.subtractClamped(100), ")}`), plain);
});

test("atomic events: an output after addClamped reads the field before it, room reserved or not", async () => {
  // Charge receives the sale's charge; an open one reserves room, so `addClamped` may stop
  // anywhere below the maximum. The send reads charge before the event.
  const fill = (update: string) => `export const level = game.request("level", { c: event.u32(300, 360) });
game.on(level, game.state.local.sales.add(1));
pack.on("fill", sequence(${update}level.send({ c: pack.state.local.charge }))).precondition(pack.state.local.charge.atLeast(0));`;
  const sent = async (body: string) => {
    const { games, errors } = await read(game(body));
    assert.deepEqual(errors, []);
    const { classes } = await verifyScopedPackage(games!, { resourceLimit: 10_000_000 });
    return classes.flat().find(item => item.deviceClass === "pack" && item.operation === "fill")!.outputBounds.status;
  };
  const plain = await sent(fill(""));
  assert.equal(plain, "disproven", "charge may be below the level's 300");
  assert.equal(await sent(fill("pack.state.local.charge.addClamped(400), ")), plain);
  assert.equal(await sent(`${buy()}\n${fill("pack.state.local.charge.addClamped(400), ")}`), plain);
});

test("addClamped lowers to its native call", async () => {
  const fill = (update: string) => `pack.on("fill", pack.state.local.charge.${update}(30)).precondition(pack.state.local.charge.atMost(359));`;
  const { games, errors } = await read(game(fill("addClamped")));
  assert.deepEqual(errors, []);
  const pack = named(games!, "pack");
  assert.deepEqual(pack.operations.find(item => item.name === "fill")!.apply, [{ code: 2, kind: "addClamped", value: 30 }]);
  const source = partialGameSource(pack, []);
  assert.match(source, /n\.addClamped\(1, 30\);/);
  assert.doesNotMatch(partialGameSource(named(games!, "charger"), []), /addClamped/);
  const { games: added } = await read(game(fill("add")));
  assert.doesNotMatch(partialGameSource(named(added!, "pack"), []), /addClamped/);
});

test("the defaults: giveUpAfter 20 s, no data, a responder that always accepts", async () => {
  const { games, errors } = await read(game(`pack.on("buy", transaction({ onPart: "assumeSucceeded" })
  .request(pack.state.local.points.subtract(10))).precondition(shop);`));
  assert.deepEqual(errors, []);
  assert.equal(part(games!, "pack").giveUpAfter, 20_000);
  assert.equal(part(games!, "pack").onPart, "assumeSucceeded");
  assert.deepEqual(part(games!, "charger").respond, { predicates: [], apply: [] });
  assert.equal(part(games!, "charger").writes, false, "a response that writes nothing holds nothing back");
});

test("transactions are coded in the order their classes and rules are read", async () => {
  const { games, errors } = await read(game(buy() + `
ghost.on("scare", transaction({ onPart: "assumeSucceeded" }).request(ghost.state.local.soul.subtract(1))
  .response(pack.state.local.points.add(1))).precondition(pack.far);`));
  assert.deepEqual(errors, []);
  assert.deepEqual(named(games!, "pack").transactions!.map(item => [item.name, item.code, item.role]),
    [["ghost.scare", 1, "responder"], ["pack.buy", 2, "initiator"]]);
  assert.deepEqual(named(games!, "ghost").transactions!.map(item => [item.name, item.code, item.role, item.counterpart]),
    [["ghost.scare", 1, "initiator", 2]]);
});

test("a half changes no value of the game under either root, but the event beside it may", async () => {
  for (const root of [`, root: "partial"`, `, root: "full"`]) {
    const inside = await read(game(buy(", game.state.global.total.add(1)"), root));
    assert.match(inside.errors.join("\n"), /A transaction's halves change their own two devices: change a value of the game beside it/, root);
    const beside = await read(game(`pack.on("buy", [transaction({ onPart: "assumeFailed" })
  .request(pack.state.local.points.subtract(10)).response(charger.state.local.till.add(10)), game.state.global.total.add(1)]).precondition(shop);`, root));
    assert.deepEqual(beside.errors, [], root);
  }
});

test("a response may write anything: held back, a timer's start records the time it accepted at", async () => {
  const { games, errors } = await read(game(`const bell = charger.timer("bell");
charger.on(bell, charger.state.local.last.set(1));
pack.on("buy", transaction({ onPart: "assumeFailed" }).request(pack.state.local.points.subtract(1))
  .response([charger.state.local.zflag.raise(), bell.start(seconds(2)),
    ${Array(13).fill("charger.state.local.zflag.raise()").join(", ")}])).precondition(shop);`));
  assert.deepEqual(errors, []);
  const charger = named(games!, "charger");
  assert.equal(part(games!, "charger").writes, true, "it holds its part back");
  const source = partialGameSource(charger, []);
  const respond = /api\.respond\((\d+), 1\);/.exec(source)!;
  assert.match(source, new RegExp(`api\\.recordTime\\(${respond[1]}\\);`), "the response records its game time");
  assert.match(source, /api\.field\(\[[\d,]+\], 6\);/, "the Flag is written whole");
});

test("the build refuses transactions outside the rules", async () => {
  const on = (chain: string, condition = "shop", options = `onPart: "assumeFailed"`) =>
    `pack.on("buy", transaction({ ${options} })${chain}).precondition(${condition});`;
  const move = ".request(pack.state.local.points.subtract(10)).response(charger.state.local.till.add(10))";
  const request = ".request(pack.state.local.points.subtract(10))";
  // Some are refused by the declarations' types already, before the analyzer.
  const cases: [string, RegExp][] = [
    [on(""), /This transaction does nothing/],
    [`transaction({ onPart: "assumeFailed" })${move};`, /not part of any event/],
    [on(move, "shop", `onPart: 1 as unknown as "assumeFailed"`), /onPart: "assumeFailed" or "assumeSucceeded"/],
    [on(move, "shop", `onPart: "assumeFailed", giveUpAfter: 500`), /giveUpAfter must be from 1000 through 3600000 ms/],
    [on(move, "shop", `onPart: "assumeFailed", giveUpAfter: minutes(61)`), /giveUpAfter must be from 1000/],
    [on(".request([])"), /This transaction does nothing/],
    // What a half holds back is amounts; a half of which nothing is held back may change anything.
    [on(".request(pack.state.local.seen.set(shop.id))"), /A request's changes are held back until the other side answers, as amounts/],
    [on(".request(pack.state.local.log.append(1))"), /A request's changes are held back/],
    // A response holds any write back, those that are no amounts up to 48 bytes: a Flag's raise takes 3.
    [on(`.response([${Array(17).fill("charger.state.local.zflag.raise()").join(", ")}])`), /A response holds back at most 48 bytes/],
    [on(".response([])"), /This transaction does nothing/],
    [on(".response([]).response([])" + request), /A transaction has one response/],
    [on(".request(guards().when(pack.state.local.points.atLeast(1), pack.state.local.points.subtract(1)))"), /A request does not branch/],
    [on(".response(charger.state.local.stock.subtract(1)).request(" + `transaction({ onPart: "assumeFailed" })${move})`), /A transaction starts no other/],
    // Only in a device's event, with its own neighbor, which must be there.
    [on(move, "pack.state.local.points.atLeast(1)"), /with the neighbor its rule names/],
    [on(move, "absent(shop)"), /must be there, so not with absent\(\)/],
    [`pack.on("buy", sequence(transaction({ onPart: "assumeFailed" })${move}, transaction({ onPart: "assumeFailed" })${move})).precondition(shop);`,
      /starts at most one transaction/],
    [`pack.on(game.timelineEvent("n", {}), transaction({ onPart: "assumeFailed" })${move});`, /Only a device's events start a transaction/],
    // The rules: own fields, physical state (the response only) and data; no requests, timers or LVar thresholds.
    [on(".response(ghost.state.local.soul.atLeast(1), charger.state.local.stock.add(1))"), /not this class's/],
    [on(".response(pack.state.local.points.add(1))"), /A response reads the other side only through the transaction.s offer/],
    [on(".response(game.state.global.total.atLeast(1), charger.state.local.stock.add(1))"), /A transaction's halves change their own two devices/],
    [on(".response(note.send({ n: 1 }))"), /send no requests/],
    [on(".request(pack.state.local.fails.set(pack.physical.trigger))"), /reads no physical state/],
    // The response reads the initiator only through the offer, of at most 4 entries.
    [on(".response(charger.state.local.till.atMost(pack.state.local.points), [])"), /reads the other side only through the transaction's offer/],
    [on(".response([])", "shop", `onPart: "assumeFailed", offer: { a: pack.state.local.points, b: pack.state.local.charge, c: pack.state.local.receipt, d: pack.state.local.fails, e: pack.state.neighborhood.beam }`),
      /has at most 4 entries/],
  ];
  const wrong: string[] = [];
  for (const [body, pattern] of cases) {
    const { errors } = await read(game(body));
    if (!errors.length || !pattern.test(errors.join("\n"))) wrong.push(`${body}\n  => ${errors.join(" | ") || "accepted"}`);
  }
  assert.deepEqual(wrong, []);
});

test("a guest trades with its host; a game with a full root in the default mode has transactions", async () => {
  const { errors } = await read(game(`export const card = deviceClass({ name: "card", guest: true, state: { local: {
  n: number({ min: 0, max: 9 }, 0) } } });
card.onEnter(charger, () => transaction({ onPart: "assumeFailed" }).request(card.state.local.n.subtract(1)).response(charger.state.local.till.add(1)));`)
    .replace("classes: [charger, ghost, pack]", "classes: [card, charger, ghost, pack]"));
  assert.deepEqual(errors, []);
  // The same sale, and the game's request, under a full root.
  assert.deepEqual((await read(game(buy(), `, root: "full"`))).errors, []);
});

test("a transfer as much as fits is a write in each half of the least of two numbers, within a visit or not", async () => {
  // The card takes as much of the charger's stock as it has room for; the charger says how many in its answer, and
  // gives the same least of the two, which it reads of the card in the visit.
  const fits = await read(game(`export const card = deviceClass({ name: "card", guest: true, state: { local: {
  n: number({ min: 0, max: 9 }, 0) } } });
const room = least(charger.state.local.stock, minus(card.state.local.n.max, card.state.local.n));
const t = transaction({ onPart: "assumeFailed", answer: { n: event.u32(0, 9, room) } });
card.onEnter(charger, () => t.request(card.state.local.n.add(t.answer.n)).response(charger.state.local.stock.subtract(room)));`)
    .replace("classes: [charger, ghost, pack]", "classes: [card, charger, ghost, pack]"));
  assert.deepEqual(fits.errors, []);
  const card = named(fits.games!, "card").transactions![0];
  assert.deepEqual([card.writes, card.check?.late], [true, true], "the request takes its amount from the answer");
});

test("the offer and the responder's ending must fit one frame", () => {
  const datum = (name: string): Capture => ({ name, code: 1, min: 0, max: 0xffff_ffff, count: 1, payloadWord: 1 });
  const physical = (count: number): Capture[] => Array.from({ length: count }, (_, i) =>
    ({ name: `physical.p${i}`, code: i + 5, min: 0, max: 0xffff_ffff, count: 1, payloadWord: i + 5, observe: { kind: "physical", code: i } }));
  const side = (role: "initiator" | "responder", data: number, reads: number): GameModel => ({
    classInfo: { name: role, code: 1, root: false }, fields: [], targets: [], predicates: [], operations: [],
    transactions: [{ name: "t", code: 1, role, onPart: "assumeFailed", giveUpAfter: 20_000, counterpart: 0, writes: false,
      data: Array.from({ length: data }, (_, i) => datum(`d${i}`)), offer: [], answer: [],
      ...(role === "responder" ? { respond: { predicates: [], apply: [], physical: physical(reads) } } : {}) }],
  });
  assert.equal(partialFrames.offerFixedBytes + 4 * 4, 34, "four u32 data values always fit an offer");
  assert.deepEqual(frameProblems([side("initiator", 4, 0)], "partial"), []);
  // 66 fixed bytes, the words among them, and 4 a u32 physical value: 340 fit one uplink event's 1,427 bytes (1,426),
  // 341 do not (1,430), as a full root gets the record whole.
  assert.deepEqual(frameProblems([side("responder", 4, 340)], "partial"), []);
  const [problem] = frameProblems([side("responder", 4, 341)], "partial");
  assert.match(problem.message, /The response of responder to transaction "t" in its ending \(R record\) may take 1430 bytes \(66 fixed \+ 1364/);
});

test("a responder does not hear its initiators: it resends an accept without knowing whether one is near", async () => {
  const { games, errors } = await read(game(buy()));
  assert.deepEqual(errors, []);
  const plan = neighborhoodPlan(games!);
  // Classes: charger 0, ghost 1, pack 2, the game 3. The pack binds chargers, so chargers advertise; nobody hears packs.
  assert.deepEqual(plan.classes[0].listens, []);
  assert.deepEqual(plan.classes[2].listens.map(item => item.classIndex), [0]);
  assert.ok(plan.classes[0].advertise);
  assert.equal(plan.classes[2].advertise, undefined);
});

test("generated logic: each side registers its part, its rules are entries, and the start is native", async () => {
  const { games, errors } = await read(game(buy(", pack.state.local.receipt.set(shop.state.open)",
    "charger.physical.lid.atMost(0), ").replace("charger.state.local.stock.subtract(100)]", "charger.state.local.stock.subtract(100), charger.state.local.last.set(charger.state.local.till)]")));
  assert.deepEqual(errors, []);
  const initiator = partialGameSource(named(games!, "pack"), []).split("\n");
  const tail = (lines: string[], from: string, count: number) => lines.slice(lines.indexOf(from), lines.indexOf(from) + count);
  // Loss, and the response writes (2): the responder holds its part back until the initiator confirms.
  assert.deepEqual(tail(initiator, `  api.transaction(1, 1, 2, 30000, 0, "buy");`, 2), [
    `  api.transaction(1, 1, 2, 30000, 0, "buy");`,
    "  api.transactionData(1, 1, 0, 1, 1);",
  ]);
  assert.ok(initiator.indexOf("  api.transactionData(1, 1, 0, 1, 1);") < initiator.findIndex(line => line.startsWith("  api.event(")));
  // A trade that fails runs nothing: the request is the initiator's only entry.
  assert.deepEqual(tail(initiator, "  api.settled(2, 1);", 2), [
    "  api.settled(2, 1);",
    "  api.captureDefinition(2, 1, 0, 1, 1, 1);",
  ]);
  assert.ok(!initiator.some(line => line.includes("api.failed(")));
  assert.ok(initiator.includes("  api.recordTime(1);"));
  assert.ok(initiator.includes("      n.start(1, n.capture(1, 0), [n.capture(2, 0)]);"));
  assert.deepEqual(tail(initiator, "    case 2:", 6), [
    "    case 2:", "      if (phase === 0) return true;", "      n.subtract(3, 10);", "      n.add(1, 100);", "      n.set(4, n.capture(1, 0));",
    "      return true;",
  ]);

  const responder = partialGameSource(named(games!, "charger"), []).split("\n");
  // A responder's side has no name: no render is told of its failure.
  assert.deepEqual(tail(responder, `  api.transaction(1, 2, 2, 30000, 2);`, 2), [
    `  api.transaction(1, 2, 2, 30000, 2);`,
    "  api.transactionData(1, 2, 0, 1, 1);",
  ]);
  assert.deepEqual(tail(responder, "  api.respond(1, 1);", 3), [
    "  api.respond(1, 1);",
    "  api.captureDefinition(1, 1, 0, 1, 1, 1);",
    "  api.observe(1, 2, 0, 1, 7, 0, 0, 0);",
  ]);
  assert.deepEqual(tail(responder, "    case 1:", 6), [
    "    case 1:", "      if (phase === 0) return n.capture(2, 0) <= 0;", "      n.add(3, 10);", "      n.subtract(2, 100);",
    "      n.set(0, n.read(3));", "      return true;",
  ]);
});

/** Class entries of a package: flags, the b5 mask and the logic. */
function packageClasses(bytes: Uint8Array) {
  const view = Buffer.from(bytes);
  let at = 0;
  const u = (width: 1 | 2 | 4) => { const value = view.readUIntLE(at, width); at += width; return value; };
  const str = (width: 1 | 2 | 4) => { const length = u(width); const text = view.toString("utf8", at, at + length); at += length; return text; };
  assert.equal(u(1), 71);
  u(2); str(2); u(4); u(1); u(1); u(4);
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
    const result = await buildGame(join(packs, "tsconfig.json"), out, { resourceLimit: 10_000_000 });
    const errors = result.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
      .map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n"));
    assert.deepEqual(errors, []);
    // Classes: charger 0, ghost 1, pack 2, tent 3, the game 4. The charger responds to packs (sale), the pack to ghosts (trap); a
    // class hears only the classes it reads or binds.
    const classes = packageClasses(await readFile(join(out, "package.bin")));
    assert.deepEqual(classes.map(item => [item.name, item.flags & 32, item.responds]),
      [["charger", 32, 1 << 2], ["ghost", 0, 0], ["pack", 32, 1 << 1], ["tent", 0, 0], ["game", 0, 0]]);
    assert.deepEqual(classes.map(item => [item.heard, item.flags & 8]), [[0, 8], [1 << 2, 0], [1 << 0, 8], [0, 0], [0, 0]]);

    const files = await readdir(out);
    assert.ok(files.includes("adapter-ghost-generic.js"));
    const lines = (name: string) => classes.find(item => item.name === name)!.logic.split("\n")
      .filter(line => /api\.(transaction|transactionData|respond|settled)\(|n\.start\(/.test(line))
      .map(line => line.trim());
    // The mode: loss 0 or doubling 1, plus 2 as each response writes; each request is a settled entry.
    assert.deepEqual(lines("charger"), ["api.transaction(2, 2, 2, 20000, 2);", "api.respond(3, 2);"]);
    assert.deepEqual(lines("ghost"), [`api.transaction(1, 1, 3, 20000, 2, "every~002");`, "api.settled(3, 1);",
      "n.start(1, n.capture(1, 0), []);"]);
    assert.deepEqual(lines("pack"), ["api.transaction(1, 2, 3, 20000, 1);", `api.transaction(2, 1, 2, 20000, 0, "buy");`,
      "api.respond(10, 1);", "api.settled(11, 2);", "n.start(2, n.capture(1, 0), []);"]);
  } finally { await rm(out, { recursive: true, force: true }); }
});
