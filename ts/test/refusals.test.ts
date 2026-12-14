import assert from "node:assert/strict";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { readDeviceClasses } from "../analysis/device-class.js";
import { runGameDefinition } from "../analysis/game-build.js";
import { InvalidDefinition } from "../analysis/game-model.js";

// The build's refusals that an author meets, each with a game that type-checks and the message it gets (docs/errors.md,
// GAME1003 and the codes of the class reader). One table, so that a reworded or lost refusal shows here.

const authoring = fileURLToPath(new URL("../../games/authoring.d.ts", import.meta.url));
const library = JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"));

/** A charger, a ghost and a pack with the game, around `body`; `options` are more of definePackage's, a partial root unless they say. */
function game(body: string, options = ""): string {
  return `import { definePackage, defineGame, deviceClass, physical, event, random, all, sequence, setup, seconds, minutes, transaction, guards, run, literal, runtime, elapsed, gameTime, after, log, time, oneOf, Flag, Sum, device, number, ring } from ${library};
export const game = defineGame({ params: { when: runtime.number({ min: 0, max: 9999 }, 60) }, state: {
  local: { sales: number({ min: 0, max: 100 }, 0) },
  global: { total: Sum() },
} });
export const won = game.timelineEvent("won", { n: event.u32(0, 9) });
export const note = game.request("note", { n: event.u32(0, 9) });
game.on(note, game.state.local.sales.add(1));
export const charger = deviceClass({
  name: "charger",
  state: {
    local: { stock: number({ min: 0, max: 1000 }, 1000), till: number({ min: 0, max: 1000 }, 0) },
    neighborhood: { open: number({ min: 0, max: 1 }, 1) },
  },
});
export const ghost = deviceClass({ name: "ghost", state: { local: { soul: number({ min: 0, max: 1 }, 1) } } });
export const pack = deviceClass({
  name: "pack",
  physical: { trigger: physical.Flag() },
  state: {
    local: { points: number({ min: 0, max: 100 }, 30), charge: number({ min: 0, max: 360 }, 0), seen: device() },
    neighborhood: { beam: number({ min: 0, max: 1 }, 0) },
  },
});
const shop = charger.near;
${body}
${body.includes("const more") ? "" : "const more = [] as const;"}
export default definePackage({ classes: [charger, ghost, pack, ...more]${options.includes("root:") ? "" : ', root: "partial"'}${options} });
`;
}

/** Runs each source's definition and reads its classes, in one directory and from one program, which the next reuses. */
async function reader(): Promise<{ refusal(source: string): Promise<string>; close(): Promise<void> }> {
  const dir = await mkdtemp(join(tmpdir(), "tet-refusals-"));
  const file = join(dir, "game.ts");
  let previous: ts.Program | undefined;
  return {
    async refusal(source) {
      await writeFile(file, source);
      const program = ts.createProgram({ rootNames: [file], oldProgram: previous, options: { strict: true, noEmit: true,
        target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.NodeNext, skipLibCheck: true } });
      previous = program;
      const types = ts.getPreEmitDiagnostics(program).map(item => `TS: ${ts.flattenDiagnosticMessageText(item.messageText, " ")}`);
      if (types.length) return types.join("\n");
      const diagnostics: ts.Diagnostic[] = [];
      try {
        readDeviceClasses(await runGameDefinition(program, [authoring]), diagnostics);
      } catch (error) {
        if (!(error instanceof InvalidDefinition)) throw error;
        return `GAME${error.code}: ${error.message}`;
      }
      const errors = diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error);
      return errors.map(item => `GAME${item.code}: ${ts.flattenDiagnosticMessageText(item.messageText, " ")}`).join("\n") || "built";
    },
    close: () => rm(dir, { recursive: true, force: true }),
  };
}

/** What an author writes (the body around the base game, and definePackage's options), and what the build says. */
const refusals: [what: string, body: string, options: string, says: RegExp][] = [
  // The package.
  ["merges applied too soon", "", `, root: "full", autoMergeAfter: 1500`,
    /^GAME1003: Package autoMergeAfter is whole seconds from seconds\(1\) to minutes\(1440\)\.$/],
  ["two games", "const other = defineGame({ state: { local: { n: number(0) } } }); void other;", "",
    /^GAME1003: A project declares its game once\.$/],
  ["a class named game", `const named = deviceClass({ name: "game" }); void named;`, "",
    /^GAME1003: A device class is not named "game": that is the game itself\.$/],
  ["a class not in the package", `const spare = deviceClass({ name: "spare" }); spare.on("x", []);`, "",
    /^GAME1003: List each device class in the game package's classes\.$/],
  ["a game reacting to its own timeline event", "game.on(won, game.state.local.sales.add(1));", "",
    /^GAME1003: A class of devices reacts to a timeline event, not the game, which sends it\.$/],
  ["a duplicate timeline event", `const again = game.timelineEvent("won", {}); void again;`, "",
    /^GAME1003: Duplicate timeline event "won": a game declares each timeline event once\.$/],
  ["a duplicate request", `const again = game.request("note", {}); game.on(again, []);`, "",
    /^GAME1003: Duplicate request "note": a game declares each request once\.$/],
  // Neighborhood timing and distances.
  ["advertising too often", "", ", neighborhood: { advertiseEvery: 500 }",
    /^GAME1003: A class advertises at most once a second: advertiseEvery must be at least 1000 ms\.$/],
  ["leaving at once", "", ", neighborhood: { leaveAfter: 0 }", /^GAME1003: leaveAfter must be more than 0 ms\.$/],
  ["touch farther than near", "", ", neighborhood: { distance: { generic: { touch: -80, near: -70 } } }",
    /^GAME1003: Device type "generic": the touch threshold \(-80 dBm\) must be above near \(-70 dBm\)\.$/],
  // Rules.
  ["two random captures in one rule", `const a = random.capture({ x: random.u32(1, 6) }), b = random.capture({ y: random.u32(1, 6) });
pack.on("roll", [pack.state.local.points.add(a.x), pack.state.local.charge.add(b.y)]);`, "", /^GAME1003: A rule draws from one random\.capture\.$/],
  ["an async JS callback", `pack.on("cb", run(async ({ local }) => { local.points = 1; }));`, "",
    /^GAME1019: A JS callback runs at once: it is neither async nor a generator\.$/],
  ["elapsed in a request's rule", `const ask = game.request("ask", {}); game.on(ask, game.state.local.sales.add(1)).precondition(elapsed(1000));`, "",
    /^GAME1003: elapsed\(\) guards only events and reactions: the record of a request or a transaction holds no game time\.$/],
  // Transactions.
  ["a transaction that gives up too soon", `pack.on("buy", transaction({ onPart: "assumeFailed", giveUpAfter: 10 })
  .request([pack.state.local.points.subtract(10)]).response([charger.state.local.till.add(10)])).precondition(shop);`, "",
    /^GAME1003: A transaction's giveUpAfter must be from \d+ through \d+ ms\.$/],
  ["a message entry whose range is backwards", `const sale = transaction({ onPart: "assumeFailed", offer: { n: event.u32(9, 1, pack.state.local.points) } });
pack.on("buy", sale.request([pack.state.local.points.subtract(1)]).response(charger.state.local.till.add(sale.offer.n))).precondition(shop);`, "",
    /^GAME1003: A message entry's minimum is above its maximum\.$/],
  ["a transaction that does nothing", `pack.on("buy", transaction({ onPart: "assumeFailed" }).request([]).response([])).precondition(shop);`, "",
    /^GAME1003: This transaction does nothing: give its request or its response an action\.$/],
  // The schedule.
  ["a schedule time in ms", "", `, schedule: [{ do: "start", at: gameTime(seconds(900)) }]`,
    /^GAME1003: A schedule time is whole seconds: write 900, not seconds\(900\) or minutes\(15\), which give ms\.$/],
  // State.
  ["a prepared provisioning step", "", `, schedule: [{ do: "provision", at: gameTime(10), prepared: true }]`,
    /^GAME1003: Only a start or a pause is prepared: it is the one entry a device applies by its own clock\.$/],
  ["a schedule step that sends no timeline event", "", `, schedule: [{ send: pack.state.local.points.add(1), at: gameTime(10) }]`,
    /^GAME1003: A schedule step sends a timeline event of the game: alarm\.send\(\{ \.\.\. \}\)\.$/],
  // Guests: classes of cards.
  ["a guest with a tick", `const card = deviceClass({ name: "card", guest: true, state: { local: { n: number({ min: 0, max: 9 }, 0) } } });
card.onEnter(pack, () => []);
card.every(seconds(1), card.state.local.n.add(1));
const more = [card] as const;`, "", /^GAME1003: A guest class has no ticks: it runs only during a visit, on its host\.$/],
  ["a guest with onLeave", `const card = deviceClass({ name: "card", guest: true, state: { local: { n: number({ min: 0, max: 9 }, 0) } } });
card.onEnter(pack, () => []);
card.onLeave(pack, () => card.state.local.n.add(1));
const more = [card] as const;`, "", /^GAME1003: A guest class has no onLeave: its onEnter decides the visit, and starts a transaction to change its host\.$/],
  // Timers and requests.
  ["a request's rule starting a timer", `const ask = game.request("ask", {});
const tick = game.timer("tick");
game.on(tick, game.state.local.sales.add(1));
game.on(ask, tick.start(1000));`, "", /^GAME1003: Request rules start no timer: their record holds no game time to count from; they may cancel one\.$/],
  // Counts of devices.
  ["a count of devices tested by a reaction", `const scorer = deviceClass({ name: "scorer", state: { local: { n: number({ min: 0, max: 9 }, 0) }, global: { score: number({ min: 0, max: 100 }, 0) } } });
scorer.on(won, scorer.state.local.n.add(1)).precondition(scorer.all.count().atLeast(1));
const more = [scorer] as const;`, `, root: "full"`,
    /^GAME1003: Only events and ticks test counts of devices: not reactions, request or transaction rules, or guests\.$/],
  ["a sum over a class with no global numbers", "pack.on(\"x\", pack.state.local.points.add(1)).precondition(ghost.all.count().atLeast(1));", `, root: "full"`,
    /^GAME1003: all reads numbers in the global state of class "ghost", which has none\.$/],
  // Transactions' messages.
  ["an offer no response reads", `const sale = transaction({ onPart: "assumeFailed", offer: { n: pack.state.local.points } });
pack.on("buy", sale.request(pack.state.local.points.subtract(1)).response(charger.state.local.till.add(1))).precondition(shop);`, "",
    /^GAME1003: No response reads this offer: test it in the response, or write an amount from it\.$/],
  ["an answer no request reads", `const sale = transaction({ onPart: "assumeFailed", answer: { n: charger.state.local.till } });
pack.on("buy", sale.request(pack.state.local.points.subtract(1)).response(charger.state.local.till.add(1))).precondition(shop);`, "",
    /^GAME1003: No request reads this answer: test it in the request, or write an amount from it\.$/],
  ["a guest with a runtime param", `const card = deviceClass({ name: "card", guest: true, params: { rate: runtime.number({ min: 0, max: 9 }, 1) },
  state: { local: { n: number({ min: 0, max: 9 }, 0) } } });
card.onEnter(pack, () => card.state.local.n.add(card.params.rate));
const more = [card] as const;`, "", /^GAME1003: A guest class has no runtime params: a card hears no change\.$/],
  ["a guest testing a value of the game", `const card = deviceClass({ name: "card", guest: true, state: { local: { n: number({ min: 0, max: 9 }, 0) } } });
card.onEnter(pack, () => guards().when(game.state.global.total.atLeast(1), card.state.local.n.add(1)));
const more = [card] as const;`, "", /^GAME1003: A guest class neither tests nor changes a value of the game: its visit is its host's event, which may\.$/],
  ["a schedule time from a runtime param", "", `, schedule: [{ do: "start", at: gameTime(game.params.when) }]`,
    /^GAME1003: A schedule time is a literal or a setup param of the game, not a runtime one\.$/],
  ["a count of devices of a class not in the package", `const spare = deviceClass({ name: "spare", state: { global: { n: number({ min: 0, max: 9 }, 0) } } });
pack.on("x", pack.state.local.points.add(1)).precondition(spare.all.count().atLeast(1));`, `, root: "full"`,
    /^GAME1003: (all reads the devices of a class of this package|List each device class in the game package's classes)\.$/],
  ["a count of devices over wide numbers", `const wide = deviceClass({ name: "wide", state: { global: { n: number({ min: 0, max: 4294967295 }, 0) } } });
wide.on("x", wide.state.global.n.add(1));
pack.on("x", pack.state.local.points.add(1)).precondition(wide.all.count().atLeast(1));
const more = [wide] as const;`, `, root: "full"`, /^GAME1003: all reads numbers up to \d+: "n" of class "wide" may hold 4294967295\.$/],
  ["setup labels for one value twice", `const labelled = deviceClass({ name: "labelled", params: { team: setup.number({ min: 0, max: 2 }, { values: { red: 0, blue: 0 } }) },
  state: { local: { n: number({ min: 0, max: 9 }, 0) } } });
labelled.on("x", labelled.state.local.n.add(labelled.params.team));
const more = [labelled] as const;`, "", /^GAME1003: Setup labels must name distinct values\.$/],
  ["an input and a random draw in one event", `const tap = pack.input("tap", { n: event.u32(0, 1) });
const roll = random.capture({ x: random.u32(1, 6) });
pack.on(tap, pack.state.local.points.add(roll.x));`, "",
    /^GAME1003: An event with an input draws from it: put the random\.u32 among the input's values\.$/],
  ["a request that branches", `pack.on("buy", transaction({ onPart: "assumeFailed" })
  .request(guards().when(pack.physical.trigger.atLeast(1), pack.state.local.points.subtract(1))).response(charger.state.local.till.add(1))).precondition(shop);`, "",
    /^GAME1003: A request does not branch: choose between transactions, guards\(\)\.when\(condition, transaction\(\.\.\.\)\)\.$/],
  // Neighbors.
  ["a rule that binds two neighbors", `pack.on("x", pack.state.local.points.add(1)).precondition(all(shop, ghost.near));`, "",
    /^GAME1003: A rule binds one neighbor: this one is another class, range or where than its first\.$/],
  ["an event with an input that binds a neighbor", `const tap = pack.input("tap", { n: event.u32(0, 1) });
pack.on(tap, pack.state.local.points.add(tap.n)).precondition(shop);`, "",
    /^GAME1003: An event with an input or random draws binds no neighbor: read its neighbors with max, sum or count, or bind one in an event without\.$/],
  ["the game near a device", "game.on(\"x\", game.state.local.sales.add(1)).precondition(shop);", "",
    /^GAME1011: The game takes no part in neighborhood interactions: no device is near the root\.$/],
  ["a transaction without its neighbor", `pack.on("buy", transaction({ onPart: "assumeFailed" })
  .request(pack.state.local.points.subtract(1)).response(charger.state.local.till.add(1)));`, "",
    /^GAME1003: A transaction is with the neighbor its rule names: give it as a condition, \.precondition\(charger\.near\)\.$/],
  ["a transaction's rule that sends a request", `pack.on("buy", transaction({ onPart: "assumeFailed" })
  .request(pack.state.local.points.subtract(1)).response([charger.state.local.till.add(1), note.send({ n: 1 })])).precondition(shop);`, "",
    /^GAME1003: A transaction's rules send no requests: a settling step cannot wait for room in the outbox\.$/],
  // Counts of devices.
  ["a count of devices narrowed by a value that is not a literal", `const scorer = deviceClass({ name: "scorer", state: { local: { n: number({ min: 0, max: 9 }, 0) }, global: { score: number({ min: 0, max: 100 }, 0) } } });
scorer.on("x", scorer.state.local.n.add(1)).precondition(scorer.all.where(scorer.state.global.score.atLeast(scorer.state.local.n)).count().atLeast(1));
const more = [scorer] as const;`, `, root: "full"`, /^GAME1003: The where operand must be a literal integer from 0 through 4294967295\.$/],
  // Sizes.
  ["too many arms", `const arms = Array.from({ length: 33 }, (_, i) => i)
  .reduce((g, i) => g.when(pack.state.local.points.atLeast(i), pack.state.local.charge.add(1)), guards());
pack.on("x", arms.else([]));`, "", /^GAME1003: An action has at most 32 arms\.$/],
];

test("each refusal an author meets says what the table says", async () => {
  const read = await reader();
  try {
    const wrong: string[] = [];
    for (const [what, body, options, says] of refusals) {
      const said = await read.refusal(game(body, options));
      if (!says.test(said)) wrong.push(`${what}: ${said}`);
    }
    assert.deepEqual(wrong, []);
  } finally {
    await read.close();
  }
});
