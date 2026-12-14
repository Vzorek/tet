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

async function build(source: string, root = "full") {
  const dir = await mkdtemp(join(tmpdir(), "tet-invariants-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    await writeFile(join(dir, "game.ts"), `
      import { definePackage, deviceClass, setup, invariant, total, highest, lowest, count, exactlyOne, conserved, device, number } from ${JSON.stringify(authoring)};
      export const player = deviceClass({ name: "player", state: {
        local: { ecto: number({ min: 0, max: 100 }, 10), token: number({ min: 0, max: 1 }, 0), seen: device() },
        ${root === "full" ? "global" : "neighborhood"}: { score: number(0) },
      } });
      player.on("bust", player.state.local.ecto.add(1)).precondition(player.state.local.ecto.atMost(99));
      ${source.replaceAll("ROOT", root)}
    `);
    const out = join(dir, "out");
    const result = await buildGame(join(dir, "tsconfig.json"), out, { resourceLimit: 0 });
    // Not whether the classes fit a device, which only a build without the devices' engine says.
    const format = (category: number) => result.diagnostics.filter(item => item.category === category &&
      !String(item.messageText).startsWith("Not checked:")).map(item => formatDiagnostic(item)).join("");
    const bundle = result.files.find(file => file.endsWith("invariants.js"));
    const bytes = result.files.length ? await readFile(join(out, "package.bin")) : undefined;
    return { errors: format(1), warnings: format(0), bundle: bundle && await readFile(bundle, "utf8"), bytes };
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
