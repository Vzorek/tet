import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { runInNewContext } from "node:vm";
import { beforeLate } from "./package-tail.js";
import { buildGame } from "../analysis/game-build.js";
import { formatDiagnostic } from "../analysis/project.js";

// Game invariants (docs/rules.md): what the build accepts, refuses and leaves
// out, and what the bundle it compiles finds over a root's snapshot rows.
const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));

async function build(source: string, root = "full", options: { resourceLimit?: number; setup?: string } = {}) {
  const dir = await mkdtemp(join(tmpdir(), "tet-invariants-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts", ...options.setup ? ["setup.ts"] : []] }));
    if (options.setup) {
      await writeFile(join(dir, "setup.ts"), `import { createSetup } from ${JSON.stringify(authoring)};
        import * as rules from "./game.js";
        ${options.setup}`);
    }
    await writeFile(join(dir, "game.ts"), `
      import { definePackage, deviceClass, setup, transaction, event, all, invariant, total, highest, lowest, count, exactlyOne, conserved, device, number } from ${JSON.stringify(authoring)};
      export const player = deviceClass({ name: "player", state: {
        local: { ecto: number({ min: 0, max: 100 }, 10), token: number({ min: 0, max: 1 }, 1), seen: device() },
        ${root === "full" ? "global" : "neighborhood"}: { score: number(0) },
      } });
      player.on("bust", player.state.local.ecto.add(1));
      ${source.replaceAll("ROOT", root)}
    `);
    const out = join(dir, "out");
    const result = await buildGame(join(dir, "tsconfig.json"), out, { resourceLimit: options.resourceLimit ?? 0 });
    // Not whether the classes fit a device, which only a build without the devices' engine says.
    const format = (category: number) => result.diagnostics.filter(item => item.category === category &&
      !String(item.messageText).startsWith("Not checked:")).map(item => formatDiagnostic(item)).join("");
    const bundle = result.files.find(file => file.endsWith("invariants.js"));
    const bytes = result.files.length ? await readFile(join(out, "package.bin")) : undefined;
    return { errors: format(1), warnings: format(0), bundle: bundle && await readFile(bundle, "utf8"), bytes, flow: result.flow ?? "" };
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
}

/** Runs the bundle over players `[id, ecto, score, seen, token]`, by the field names the bundle carries. */
function check(bundle: string, players: number[][], start: number[][] = players): unknown {
  const { names, classes, check: run } = runInNewContext(bundle) as {
    names: string[]; classes: { name: string; fields: (string | number)[] }[]; check: (game: unknown, start: (type: number, index: number) => number) => unknown;
  };
  assert.deepEqual(JSON.parse(JSON.stringify(classes)), [{ name: "player", fields: ["ecto", 0, "score", 1, "seen", 2, "token", 3] }, { name: "game", fields: [] }]);
  const game = (rows: number[][]) => ({ player: rows.map(([id, ...values]) =>
    ({ id, state: { ecto: values[0], score: values[1], seen: values[2], token: values[3] } })) });
  // Arrays of the bundle's realm, as plain data of this one.
  const initial = (_: number, index: number) => start.reduce((sum, [, ...values]) => sum + values[index], 0);
  const failed = JSON.parse(JSON.stringify(run(game(players), initial))) as [number, boolean, ...number[]][];
  return failed.map(([index, threw, ...ids]) => [names[index], ...threw ? ["threw"] : [], ...ids]);
}

const declared = `
  player.invariant("ecto under 50", state => state.ecto < 50);
  player.invariant("odd seen", state => { if (state.seen === 3) throw new Error("odd"); return true; });
  export default definePackage({ root: "ROOT", classes: [player], invariants: [
    invariant("ecto in play", total(player.state.local.ecto).atMost(60)),
    invariant("spread", highest(player.state.local.ecto).atMost(lowest(player.state.local.ecto))),
    invariant("two players", count(player).equals(2)),
    invariant("one token", exactlyOne(player.state.local.token)),
    invariant("tokens conserved", conserved(player.state.local.token)),
    invariant("someone scored", game => game.player.some(({ state }) => state.score > 0)),
  ] });`;

test("a full root's package carries its invariants, which check per device and game-wide", async () => {
  const { errors, warnings, bundle, bytes } = await build(declared);
  assert.equal(errors, "");
  assert.equal(warnings, "");
  // The package ends with the bundle as a str32, then an empty schedule.
  const head = beforeLate(bytes!);
  assert.equal(head.subarray(head.length - 1 - Buffer.byteLength(bundle!), -1).toString("utf8"), bundle);

  // Two players, the token held once, a score: everything holds.
  assert.deepEqual(check(bundle!, [[7, 10, 1, 0, 1], [8, 10, 0, 0, 0]]), []);
  // A third player, a hoarder of ectoplasm holding a second token, whose check of what it saw throws.
  assert.deepEqual(check(bundle!, [[7, 10, 1, 0, 1], [8, 10, 0, 0, 0], [9, 55, 0, 3, 1]],
    [[7, 10, 0, 0, 1], [8, 10, 0, 0, 0], [9, 10, 0, 0, 0]]), [
    ["ecto under 50", 9], ["odd seen", "threw", 9], ["ecto in play"], ["spread"], ["two players"], ["one token"],
    ["tokens conserved"],
  ]);
  // Nobody scored; an empty class has no extremes to differ.
  assert.deepEqual(check(bundle!, []), [["two players"], ["one token"], ["someone scored"]]);
});

test("invariants read setup values (params) beside state, per device and in aggregates", async () => {
  const { errors, bundle } = await build(`
    export const box = deviceClass({
      name: "box",
      params: { cap: setup.number({ min: 0, max: 100 }) },
      state: { local: { load: number({ min: 0, max: 100 }, 0) } },
    });
    box.invariant("under its cap", state => state.load <= state.cap);
    export default definePackage({ root: "ROOT", classes: [player, box], invariants: [
      invariant("caps cover the heaviest", highest(box.state.local.load).atMost(lowest(box.params.cap))),
    ] });`);
  assert.equal(errors, "");
  const { names, check: run } = runInNewContext(bundle!) as {
    names: string[]; check: (game: unknown, start: (type: number, index: number) => number) => unknown;
  };
  const failed = (boxes: [number, number][]) => {
    const game = { player: [], box: boxes.map(([cap, load], i) => ({ id: i + 1, state: { cap, load } })) };
    const out = JSON.parse(JSON.stringify(run(game, () => 0))) as [number, boolean, ...number[]][];
    return out.map(([index, , ...ids]) => [names[index], ...ids]);
  };
  assert.deepEqual(failed([[5, 4], [6, 5]]), []);
  assert.deepEqual(failed([[5, 6], [9, 5]]), [["under its cap", 1], ["caps cover the heaviest"]]);
});

test("conserved reads a setup value's start, not a state field's", async () => {
  const { errors, bundle } = await build(`
    export const box = deviceClass({
      name: "box",
      state: { local: { load: number({ min: 0, max: 100 }, 0) } },
      params: { cap: setup.number({ min: 0, max: 100 }) },
    });
    export default definePackage({ root: "ROOT", classes: [player, box], invariants: [
      invariant("caps conserved", conserved(box.params.cap)),
    ] });`);
  assert.equal(errors, "");
  const { classes } = runInNewContext(bundle!) as { classes: { name: string; fields: (string | number)[] }[] };
  const box = classes.findIndex(item => item.name === "box");
  const fields = classes[box].fields;
  assert.match(bundle!, new RegExp(`start\\(${box}, ${fields[fields.indexOf("cap") + 1]}\\)`));
});

test("a game with a partial root has no invariants: the build names them (GAME1011)", async () => {
  const { errors } = await build(declared.replace(/state\.score > 0/, "state.ecto > 0"), "partial");
  assert.match(errors, /GAME1011: A game with a partial root cannot have invariants: only a full root holds every device's state/);
});

test("malformed invariants are refused", async () => {
  const cases: [string, RegExp][] = [
    [`const limit = 50;
      player.invariant("outer", state => state.ecto < limit);`, /GAME1017: An invariant's function may use only its parameters, its own variables and the library mQuickJS provides; "limit" is declared outside it/],
    [`player.invariant("twice", state => state.ecto < 50);
      player.invariant("twice", state => state.ecto < 60);`, /GAME1017: Duplicate invariant "twice"/],
    [`export default definePackage({ root: "full", classes: [player], invariants: [
        invariant("not a field", total(player.state.local.ecto, player.params as never).atMost(1)) ] });`, /GAME1017: An invariant reads number and device id fields/],
    [`player.invariant("async", async state => state.ecto < 50);`, /Promise<boolean>/],
    [`export const card = deviceClass({ name: "card", guest: true, state: { local: { n: number(0) } } });
      card.onEnter(player, () => []);
      export default definePackage({ root: "full", classes: [player, card], invariants: [
        invariant("cards", count(card).atLeast(1)) ] });`, /GAME1017: Guest class "card" cannot be read by an invariant/],
    [`export const card = deviceClass({ name: "card", guest: true, state: { local: { n: number(0) } } });
      card.onEnter(player, () => []);
      export default definePackage({ root: "full", classes: [player, card], invariants: [
        invariant("cards", total(card.state.local.n).atMost(1)) ] });`, /GAME1017: Guest class "card" cannot be read by an invariant/],
    [`export const box = deviceClass({
        name: "box",
        params: { x: setup.number({ min: 0, max: 100 }) }, state: { local: { x: number(7) } } });
      export default definePackage({ root: "full", classes: [player, box], invariants: [
        invariant("x", total(box.state.local.x).atMost(9)) ] });`, /GAME1017: Class "box" has a setup value and a state field both named "x"/],
  ];
  for (const [source, message] of cases) {
    const { errors, bundle } = await build(source.includes("definePackage") ? source
      : `${source}\nexport default definePackage({ root: "full", classes: [player] });`);
    assert.match(errors, message);
    assert.equal(bundle, undefined);
  }
});

// What the build proves of conserved and exactlyOne against the rules, and of comparisons that never hold (GAME1035).
const shop = `
  export const shop = deviceClass({ name: "shop", state: { local: {
    gold: number({ min: 0, max: 1000 }, 100), bank: number({ min: 0, max: 1000 }, 0), price: number({ min: 1, max: 20 }, 10),
  } } });`;
const proving = { resourceLimit: 10_000_000 };

test("a rule that makes or destroys a conserved field alone breaks it; moving it between them does not", async () => {
  const { warnings } = await build(`${shop}
    player.on("dig", player.state.local.ecto.add(1));
    shop.on("save", [shop.state.local.gold.subtract(5), shop.state.local.bank.add(5)])
      .precondition(all(shop.state.local.gold.atLeast(5), shop.state.local.bank.atMost(995)));
    export default definePackage({ root: "full", classes: [player, shop], invariants: [
      invariant("ecto", conserved(player.state.local.ecto, shop.state.local.gold, shop.state.local.bank)),
    ] });`, "full", proving);
  assert.match(warnings, /game\.ts\(\d+,\d+\): warning GAME1035: Breaks invariant "ecto": bust changes the total of player\.ecto, shop\.gold, shop\.bank on one device alone/);
  assert.match(warnings, /game\.ts\(\d+,\d+\): warning GAME1035: Breaks invariant "ecto": dig changes the total/);
  assert.doesNotMatch(warnings, /GAME1035: Breaks invariant "ecto": save/);
});

test("a transaction whose halves move as much keeps a conserved total; one whose message entry stops short does not", async () => {
  const trade = (answer: string) => `${shop}
    export const buyer = deviceClass({ name: "buyer", state: { local: { coins: number({ min: 0, max: 100 }, 50) } } });
    const buy = transaction({ onPart: "assumeFailed", answer: { price: ${answer} } });
    buyer.onEnter(shop.near, buy
      .request(buy.answer.price.atLeast(1), buyer.state.local.coins.subtract(buy.answer.price))
      .response(shop.state.local.gold.add(shop.state.local.price)));
    export default definePackage({ root: "full", classes: [player, shop, buyer], invariants: [
      invariant("coins", conserved(buyer.state.local.coins, shop.state.local.gold)),
    ] });`;
  const balanced = await build(trade("shop.state.local.price"), "full", proving);
  const short = await build(trade("event.u32(0, 5, shop.state.local.price)"), "full", proving);
  assert.doesNotMatch(balanced.warnings, /coins/);
  assert.match(balanced.flow, /^trade buyer\.enter_shop keeps buyer\.coins \+ shop\.gold \(proven\)$/m);
  assert.equal(short.errors, "");
  assert.match(short.warnings, /GAME1035: Breaks invariant "coins": transaction buyer\.enter_shop, settled, changes the total of buyer\.coins, shop\.gold\. Let one half take what the other gives\. A message entry stops at its min and max/);
  assert.doesNotMatch(short.flow, /^trade /m);
});

test("exactlyOne: held by one device at the start, passed only in a transaction", async () => {
  const token = (field: string) => `player.state.local.${field}`;
  const { warnings } = await build(`
    player.on("drop", ${token("token")}.set(0)).precondition(${token("token")}.atLeast(1));
    player.onEnter(player.near, transaction({ onPart: "assumeFailed" })
      .request(${token("token")}.atLeast(1), ${token("token")}.subtract(1)).response(${token("token")}.add(1)));
    export default definePackage({ root: "full", classes: [player], invariants: [invariant("one", exactlyOne(${token("token")}))] });`,
  "full", proving);
  assert.match(warnings, /GAME1035: Breaks invariant "one": drop changes who holds player\.token on one device alone/);
  assert.doesNotMatch(warnings, /enter_player/);

  const nobody = await build(`
    export const king = deviceClass({ name: "king", state: { local: { crown: number({ min: 0, max: 5 }, 0) } } });
    export default definePackage({ root: "full", classes: [player, king], invariants: [invariant("king", exactlyOne(king.state.local.crown))] });`);
  assert.match(nobody.warnings, /warning GAME1035: Invariant "king" does not hold at the start: king\.crown starts at 0 on every device, so none holds it/);

  const fromSetup = (links: string) => build(`
    export const king = deviceClass({ name: "king", state: { local: { crown: number(setup.number({ min: 0, max: 1 })) } } });
    export default definePackage({ root: "full", classes: [player, king], invariants: [invariant("king", exactlyOne(king.state.local.crown))] });`,
  "full", { setup: `const setup = createSetup(rules, { number: 2, name: "court" });
    const king = setup.materialize(rules.king);
    ${links}
    export default setup;` });
  assert.doesNotMatch((await fromSetup(`king.linkByName("A", { crown: 1 }); king.linkByName("B", { crown: 0 });`)).warnings, /GAME1035/);
  assert.match((await fromSetup(`king.linkByName("A", { crown: 1 }); king.linkByName("B", { crown: 1 });`)).warnings,
    /GAME1035: Invariant "king" does not hold at the start of setup 2 \(court\): 2 of its devices of class king start with king\.crown other than 0/);
});

test("a comparison that holds for no devices is refused; a rule that breaks an invariant is only a warning", async () => {
  const { errors } = await build(`export default definePackage({ root: "full", classes: [player], invariants: [
    invariant("cap", total(player.state.local.ecto).atMost(-5)),
    invariant("fine", total(player.state.local.ecto).atMost(5)),
  ] });`);
  assert.match(errors, /error GAME1035: Invariant "cap" never holds: its left side is at least 0 and its right side -5/);
  assert.doesNotMatch(errors, /fine/);
});
