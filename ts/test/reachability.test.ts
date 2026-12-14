import assert from "node:assert/strict";
import { mkdir, mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildGame } from "../analysis/game-build.js";

// What can never happen (GAME1030), fields nothing reads or changes (GAME1031), responses that take one trade at a time
// (GAME1032), and a setup value read in two units (GAME1003): docs/errors.md.
const authoring = JSON.stringify(fileURLToPath(new URL("../../games/authoring.js", import.meta.url)));

/** The diagnostics of a scratch project of `files`, `game.ts` first, as `code category message`. */
async function build(files: Record<string, string>): Promise<string[]> {
  const dir = await mkdtemp(join(tmpdir(), "tet-reachability-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    for (const [name, text] of Object.entries(files)) {
      await mkdir(dirname(join(dir, name)), { recursive: true });
      await writeFile(join(dir, name), text.replaceAll("AUTHORING", authoring));
    }
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts", "setups/*.ts"] }));
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"), { resourceLimit: 10_000_000 });
    return result.diagnostics.map(item => `${item.code} ${ts.DiagnosticCategory[item.category].toLowerCase()} ` +
      `${item.file ? `${item.file.fileName.replace(/^.*\//, "")}:${item.file.getLineAndCharacterOfPosition(item.start!).line + 1} ` : ""}` +
      ts.flattenDiagnosticMessageText(item.messageText, " "));
  } finally { await rm(dir, { recursive: true, force: true }); }
}

const ours = (lines: readonly string[]) => lines.filter(line => /^103[012] /.test(line));

test("a timeline event, a request and fields that nothing uses are reported where they are declared", async () => {
  const lines = await build({ "game.ts": `import { definePackage, defineGame, deviceClass, event, number, setup, transaction, Flag } from AUTHORING;
export const game = defineGame({ params: { spare: setup.number({ min: 0, max: 9 }) }, state: { local: { asked: number({ min: 0, max: 9 }, 0) } } });
export const bell = game.timelineEvent("bell", { n: event.u32(0, 9) });
export const gong = game.timelineEvent("gong", { n: event.u32(0, 9) });
export const ask = game.request("ask", { n: event.u32(0, 9) });
game.on(ask, [game.state.local.asked.add(1), bell.send({ n: 1 })]);
export const player = deviceClass({ name: "player", state: { local: {
  score: number({ min: 0, max: 9 }, 0),
  shown: number({ min: 0, max: 9 }, 0),
  fixed: number({ min: 0, max: 9 }, 3),
  key: Flag(),
} } });
player.on(gong, player.state.local.score.add(1));
player.on("dig", player.state.local.shown.set(player.state.local.fixed)).precondition(player.state.local.score.atMost(5));
const sell = transaction({ onPart: "assumeFailed" });
player.on("buy", sell.request([]).response(player.state.local.key.atMost(0), player.state.local.key.raise()))
  .precondition(player.near);
export default definePackage({ root: "partial", classes: [player], adapters: { player: { generic: "./player.ts" } } });
`,
    "player.ts": `import { defineAdapter } from AUTHORING;
import type { player } from "./game.js";
defineAdapter<typeof player>(game => ({ on: { a: () => game.events.dig(), b: () => game.events.buy() }, render() {} }));
`,
  });
  assert.deepEqual(ours(lines), [
    '1030 warning game.ts:3 No class reacts to timeline event "bell": sending it changes nothing, and takes room in the ' +
      'timeline. React to it with cls.on(bell, action), or do not send it.',
    '1030 warning game.ts:4 Nothing sends timeline event "gong": no rule or schedule step sends it, so the reactions to it never run.',
    '1030 warning game.ts:5 No class sends request "ask", so the root\'s rule for it never runs.',
    '1031 message game.ts:10 Nothing changes field "fixed" of class "player": it keeps its start value. A param, or a literal, says so.',
    '1031 message game.ts:9 Nothing reads field "shown" of class "player": no rule, adapter, invariant or other class ' +
      "does, so only the admin's live view shows it.",
    '1031 message game.ts:2 Nothing reads field "asked" of class "game": no rule, adapter, invariant or other class ' +
      "does, so only the admin's live view shows it.",
    '1031 message game.ts:2 Nothing reads param "spare" of the game: no rule, adapter or invariant does, so the value a setup gives it changes nothing.',
    '1032 message game.ts:16 Class "player" takes trade "player.buy" one at a time: its response tests "key", which it ' +
      "also sets. While one trade's part is held, another's test must hold whether that part settles or not, so it is " +
      "refused until the first settles (docs/rules.md#transactions).",
  ]);
});

test("a guest's timer rule, an event no adapter fires and a class no setup links are reported", async () => {
  const lines = await build({
    "game.ts": `import { definePackage, deviceClass, seconds, number } from AUTHORING;
export const box = deviceClass({ name: "box", state: { local: { docked: number({ min: 0, max: 9 }, 0) } } });
export const truck = deviceClass({ name: "truck", guest: true, state: { local: { rests: number({ min: 0, max: 9 }, 0) } } });
export const lamp = deviceClass({ name: "lamp", state: { local: { lit: number({ min: 0, max: 9 }, 0) } } });
const rest = truck.timer("rest");
truck.on(rest, truck.state.local.rests.add(1));
truck.on("load", rest.start(seconds(60))).precondition(box.touch);
box.onEnter(truck, self => self.state.local.docked.add(1));
box.on("shut", box.state.local.docked.set(0)).precondition(box.state.local.docked.atLeast(box.state.local.docked));
lamp.on("light", lamp.state.local.lit.add(1)).precondition(lamp.state.local.lit.atMost(8));
export default definePackage({ root: "full", classes: [box, truck, lamp], deviceTypes: { reader: { hosts: ["nfc"] } },
  adapters: { box: { reader: "./box-reader.ts" }, truck: { reader: "./truck-reader.ts" },
    lamp: { generic: "./lamp-generic.ts", semaphore: "./lamp-semaphore.ts" } } });
`,
    "lamp-generic.ts": `import { defineAdapter } from AUTHORING;
import type { lamp } from "./game.js";
defineAdapter<typeof lamp>(game => ({ on: { tap: () => game.events.light() }, render() { return game.state.local.lit.get(); } }));
`,
    "lamp-semaphore.ts": `import { defineAdapter } from AUTHORING;
import type { lamp } from "./game.js";
defineAdapter<typeof lamp, "semaphore">(game => ({ on: {}, render() { game.state.local.lit.get(); } }));
`,
    "box-reader.ts": `import { defineAdapter } from AUTHORING;
import type { box } from "./game.js";
defineAdapter<typeof box>(game => ({ on: {}, render() { return game.state.local.docked.get(); } }));
`,
    "truck-reader.ts": `import { defineAdapter } from AUTHORING;
import type { truck } from "./game.js";
defineAdapter<typeof truck>(game => ({ on: { primary: () => game.events.load() }, render() { return game.state.local.rests.get(); } }));
`,
    "setups/one.ts": `import { createSetup } from AUTHORING;
import * as rules from "../game.js";
const setup = createSetup(rules, { number: 1 });
setup.materialize(rules.box).linkManually({ min: 1 }, {});
export default setup;
`,
  });
  assert.deepEqual(ours(lines), [
    '1030 warning game.ts:6 The rule of timer "rest" never runs: "truck" is a guest class, and on a card a timer never ' +
      'fires; a visit runs no rule that is due (docs/cards.md). Its adapter can still show when it ends, with game.scheduled("rest").',
    '1030 warning game.ts:9 No device adapter of class "box" (reader) fires event "shut": no device makes it, so it ' +
      "never happens. Return game.events.shut(...) from a button's handler.",
    '1030 message game.ts:10 On a device of type semaphore, class "lamp" never makes event "light": only its adapter for generic fires it.',
    '1030 warning game.ts:3 No setup links a card to guest class "truck", and no host provisions it: no card plays it. ' +
      "Link cards in a setup, with setup.materialize(truck), or let a host class provision it.",
    '1030 warning game.ts:4 No setup links a device to class "lamp": a device plays it only when the organizer gives it ' +
      "the class by hand. Link devices in a setup, with setup.materialize(lamp).",
  ]);
});

test("a setup value is not both the schedule's seconds and a timer's ms", async () => {
  const units = await build({ "game.ts": `import { definePackage, defineGame, deviceClass, setup, gameTime, number } from AUTHORING;
export const game = defineGame({ params: { round: setup.number({ min: 60, max: 900 }) } });
export const player = deviceClass({ name: "player", state: { local: { rings: number({ min: 0, max: 9 }, 0) } } });
const ring = player.timer("ring");
player.on(ring, player.state.local.rings.add(1));
player.on("go", ring.start(game.params.round));
export default definePackage({ root: "full", classes: [player], schedule: [{ do: "start", at: gameTime(game.params.round) }] });
` });
  assert.deepEqual(units.filter(line => line.startsWith("1003 ")), [
    '1003 error game.ts:6 Setup value "round" is a timer\'s delay here, in ms, and a time of the schedule, in seconds ' +
      "(game.ts:7): one of them is 1000 times off. Give each its own setup value.",
  ]);
});

test("a game that uses all it declares has none of these", async () => {
  const lines = await build({ "game.ts": `import { definePackage, defineGame, deviceClass, event, number } from AUTHORING;
export const game = defineGame({ state: { local: { asked: number({ min: 0, max: 9 }, 0) } } });
export const bell = game.timelineEvent("bell", { n: event.u32(0, 9) });
export const ask = game.request("ask", { n: event.u32(0, 9) });
game.on(ask, [game.state.local.asked.add(1), bell.send({ n: game.state.local.asked })]);
export const player = deviceClass({ name: "player", state: { local: { score: number({ min: 0, max: 9 }, 0) } } });
player.on(bell, player.state.local.score.add(1)).precondition(player.state.local.score.atMost(8));
player.on("dig", ask.send({ n: player.state.local.score }));
export default definePackage({ root: "partial", classes: [player] });
` });
  assert.deepEqual(ours(lines), []);
});
