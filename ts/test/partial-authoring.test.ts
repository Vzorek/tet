import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { readDeviceClasses } from "../analysis/device-class.js";
import { frameProblems, partialFrames, varintBytes } from "../analysis/partial-frames.js";
import { buildGame, runGameDefinition } from "../analysis/game-build.js";
import type { GameModel } from "../analysis/game-model.js";
import { timelineBudget, timelineShare } from "../analysis/timeline-budget.js";
import { formatDiagnostic, loadProject } from "../analysis/project.js";

// See docs/rules.md: the authoring API, partial/full derivation, the scope rule and the one-frame
// size check.
const authoring = fileURLToPath(new URL("../../games/authoring.d.ts", import.meta.url));
const imports = `import { definePackage, defineGame, deviceClass, event, observe, setup, all, sequence, Flag, Sum, keyed, Max, Bounded, number, gameTime, after } from ${JSON.stringify(fileURLToPath(new URL("../../games/authoring.js", import.meta.url)))};\n`;

async function scratch<T>(source: string, body: (project: string, dir: string) => Promise<T>): Promise<T> {
  const dir = await mkdtemp(join(tmpdir(), "tet-partial-authoring-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "game.ts"), imports + source);
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    return await body(join(dir, "tsconfig.json"), dir);
  } finally { await rm(dir, { recursive: true, force: true }); }
}

type Found = { code: number; category: ts.DiagnosticCategory; text: string; at: string };
async function build(source: string): Promise<{ found: Found[]; files: readonly string[]; formatted: string }> {
  return scratch(source, async (project, dir) => {
    const result = await buildGame(project, join(dir, "out"));
    const found = result.diagnostics.map(item => ({
      code: item.code, category: item.category, text: ts.flattenDiagnosticMessageText(item.messageText, "\n"),
      at: item.file && item.start !== undefined ? item.file.text.slice(item.start, item.start + item.length!) : "",
    }));
    return { found, files: result.files, formatted: result.diagnostics.map(item => formatDiagnostic(item)).join("") };
  });
}

async function model(source: string): Promise<GameModel[]> {
  return scratch(source, async project => {
    const { program, diagnostics } = loadProject(project);
    assert.deepEqual(diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
      .map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n")), []);
    const out: ts.Diagnostic[] = [];
    const games = readDeviceClasses(await runGameDefinition(program!, [authoring]), out);
    assert.ok(games);
    return games;
  });
}

const errors = (found: readonly Found[]) => found.filter(item => item.category === ts.DiagnosticCategory.Error);
const player = `const player = deviceClass({ name: "player", state: {
  local: { health: number({ min: 0, max: 100 }, 100) },
  neighborhood: { lit: number({ min: 0, max: 1 }, 0) },
} });
`;

/** The spec's flag-race example (docs/rules.md), without its device adapters. */
const flagRace = `const teamNames = ["red", "blue"] as const;
export const game = defineGame({ state: {
    local: { open: number({ min: 0, max: 1 }, 1) },
    global: { teams: keyed({ points: Sum() }, teamNames) },
  },
});
export const won = game.timelineEvent("won", { team: event.key(teamNames) }, { once: true });
export const claim = game.request("claim", { team: event.key(teamNames) });
game.on(claim, sequence(game.state.local.open.set(0), won.send({ team: claim.data.team })))
  .precondition(all(game.state.local.open.atLeast(1), game.state.global.teams.get(claim.data.team).points.atLeast(10)));
export const player = deviceClass({
  name: "player",
  params: { team: setup.key(teamNames) },
  state: {
    local: { finished: number({ min: 0, max: 1 }, 0) },
    neighborhood: { carrying: number({ min: 0, max: 1 }, 0) },
  },
});
player.on("pick", player.state.neighborhood.carrying.set(1));
const near = player.input("score", { lit: player.far.sum(player.state.neighborhood.carrying) });
player.on(near, game.state.global.teams.get(player.params.team).points.add(1))
  .precondition(all(near.lit.atLeast(1), player.state.local.finished.atMost(0)));
player.on("claim", claim.send({ team: player.params.team }))
  .precondition(game.state.global.teams.get(player.params.team).points.atLeast(10));
player.on(won, player.state.local.finished.set(1));
`;

test("the spec's example reads as a game with a partial root with a root class, a request, a timeline event and a reaction", async () => {
  const games = await model(`${flagRace}export default definePackage({ root: "partial", classes: [player] });\n`);
  const [playerGame, referee] = games;
  assert.equal(referee.package?.kind, "partial");
  assert.deepEqual(referee.package?.timelineEvents?.map(({ name, code, once, data }) =>
    ({ name, code, once, data: data.map(item => [item.name, item.min, item.max]) })),
  [{ name: "won", code: 1, once: true, data: [["team", 0, 1]] }]);
  const points = referee.targets.find(item => item.name === "teams.points")!;
  assert.deepEqual([points.kind, points.slots], ["counter", 2]);

  // The root rule: guards on root state and an LVar slot read from the request data, then state and one timeline event.
  const [rule] = referee.requests!;
  assert.equal(rule.name, "claim");
  assert.deepEqual(rule.predicates.map(index => referee.predicates[index - 1].source), ["field", "lvar"]);
  assert.deepEqual(referee.predicates[rule.predicates[1] - 1].slot, { value: 0, capture: 1, element: 0 });
  assert.deepEqual(rule.apply.map(item => item.kind), ["set", "push"]);
  assert.deepEqual(rule.apply[1].args, [{ value: 0, capture: 1, element: 0 }]);
  assert.deepEqual(referee.operations, []);

  // Device events: an unguarded event, a recorded read, a contribution at the device's team slot, a request.
  const events = Object.fromEntries(playerGame.operations.map(item => [item.name, item]));
  assert.deepEqual(events.pick.apply, [{ code: 2, kind: "set", value: 1 }]);
  assert.deepEqual(events.pick.reconcile, events.pick.apply);
  const contribute = events.score.apply[0];
  assert.equal(contribute.kind, "contribute");
  assert.deepEqual(contribute.slot, { value: 0, valueField: 1 });
  assert.deepEqual(events.claim.apply, [{ code: 1, kind: "send", value: 0, args: [{ value: 0, valueField: 1 }] }]);
  assert.deepEqual(playerGame.reactions?.map(item => [item.timelineEvent, item.apply]),
    [[1, [{ code: 3, kind: "set", value: 1 }]]]);

  // Every request type a device sends has a rule in the root class: a root that drops a 0xc1 frame of an unknown
  // type would leave the device's stop-and-wait outbox stuck.
  const sent = games.flatMap(game => [...game.operations, ...game.reactions ?? []].flatMap(item => item.apply))
    .filter(item => item.kind === "send").map(item => item.code);
  assert.ok(sent.length > 0 && sent.every(code => referee.requests!.some(rule => rule.code === code)));
});

test("a recorded read lowers to one payload word after the inputs; an LVar threshold to none", async () => {
  const games = await model(`const game = defineGame({ state: { global: { alarms: Sum(),
  best: Max({ min: 0, max: 300 }) } } });
${player}const seen = player.input("watch", { alarms: observe.global(game.state.global.alarms), amount: event.u32(1, 5),
  loudest: player.far.max(player.state.neighborhood.lit) });
player.on(seen, player.state.local.health.set(seen.amount))
  .precondition(all(seen.loudest.atLeast(1), game.state.global.best.atLeast(200)));
export default definePackage({ root: "partial", classes: [player] });
`);
  const game = games.find(item => item.classInfo?.name === "player")!;
  const [watch] = game.operations;
  assert.deepEqual(watch.captures?.map(({ name, payloadWord, count, min, max, observe }) => [name, payloadWord, count, min, max, observe?.kind]), [
    ["alarms", 2, 1, 0, 0xffff_ffff, "environment"],
    ["amount", 1, 1, 1, 5, undefined],
    ["loudest", 3, 1, 0, 1, "neighborhoodMax"],
  ]);
  const guards = watch.predicates!.map(index => game.predicates[index - 1]);
  assert.deepEqual(guards.map(item => [item.source, item.code, item.value]), [["capture", 3, 1], ["lvar", 2, 200]]);
  // Three recorded words in all: the input and the two reads; the threshold adds none.
  assert.equal(watch.captures!.filter(item => item.payloadWord).length, 3);
});

test("the game declares its root, full unless it says partial; the build never chooses it", async () => {
  // Without root, a game is full: what a partial root has works the same, requests included.
  const plain = await build(`${player}player.on("hit", player.state.local.health.subtract(1))
    .precondition(player.state.local.health.atLeast(1));
export default definePackage({ classes: [player] });\n`);
  assert.deepEqual(errors(plain.found), []);
  assert.equal(plain.found.filter(item => item.code === 1010).length, 0);

  // A request, a test of a value of the game and a Bounded value in one game with a full root.
  const both = await build(`const game = defineGame({ state: { local: { open: number({ min: 0, max: 1 }, 1) },
  global: { points: Sum(), hp: Bounded({ min: 0, max: 9 }, 9) } } });
const claim = game.request("claim", { n: event.u32(0, 9) });
game.on(claim, [game.state.local.open.set(0), game.state.global.hp.subtract(1)])
  .precondition(all(game.state.local.open.atLeast(1), game.state.global.points.atLeast(3)));
${player}player.on("score", game.state.global.points.add(1));
player.on("claim", claim.send({ n: 1 })).precondition(game.state.global.points.atLeast(3));
export default definePackage({ classes: [player] });\n`);
  assert.deepEqual(errors(both.found), []);

  // The same game with a partial root names each feature that needs a full one, and only those.
  const partial = await build(`const game = defineGame({ state: { local: { open: number({ min: 0, max: 1 }, 1) },
  global: { points: Sum(), hp: Bounded({ min: 0, max: 9 }, 9) } } });
const claim = game.request("claim", { n: event.u32(0, 9) });
game.on(claim, game.state.local.open.set(0)).precondition(all(game.state.local.open.atLeast(1), game.state.global.points.atLeast(3)));
${player}player.on("score", game.state.global.points.add(1)).precondition(game.state.global.points.atMost(8));
player.on("claim", claim.send({ n: 1 })).precondition(game.state.global.points.atLeast(3));
export default definePackage({ root: "partial", classes: [player] });\n`);
  assert.deepEqual(errors(partial.found).map(item => [item.code, item.at]), [
    [1011, "Bounded({ min: 0, max: 9 }, 9)"], [1011, "game.state.global.points.atMost(8)"]]);
  assert.match(partial.formatted, /A game with a partial root cannot have atMost of a value of the game/);
});

test("a value of the game is tested and changed in the same places under either root", async () => {
  for (const root of ["partial", "full"]) {
    const reacting = await build(`const game = defineGame({ state: { global: { points: Sum() } } });
const won = game.timelineEvent("won", { n: event.u32(0, 9) });
game.on("win", won.send({ n: 1 }));
${player}player.on(won, game.state.global.points.add(1));
export default definePackage({ root: "${root}", classes: [player] });\n`);
    assert.match(errors(reacting.found).map(item => item.text).join(), /A reaction to a timeline event neither tests nor changes a value of the game/, root);
    const asked = await build(`const game = defineGame({ state: { global: { points: Sum() } } });
const claim = game.request("claim", { n: event.u32(0, 9) });
game.on(claim, game.state.global.points.add(claim.data.n)).precondition(game.state.global.points.atLeast(1));
${player}player.on("claim", claim.send({ n: 1 }));
export default definePackage({ root: "${root}", classes: [player] });\n`);
    assert.deepEqual(errors(asked.found), [], root);
  }
});

test("a device's own Flag and Sum are numbers: its rules test them, neighbors and invariants read them, under either root", async () => {
  for (const root of ["partial", "full"]) {
    const out = await build(`const scout = deviceClass({ name: "scout", state: {
  local: { seen: Sum() },
  neighborhood: { lit: Flag() },
} });
scout.on("light", scout.state.neighborhood.lit.raise()).precondition(scout.state.neighborhood.lit.atMost(0));
scout.on("spot", scout.state.local.seen.add(1)).precondition(scout.state.local.seen.atMost(9));
scout.onEnter(scout.near.where(scout.state.neighborhood.lit.atLeast(1)), scout.state.local.seen.add(1));
${root === "full" ? 'scout.invariant("seen at most 99", state => state.seen <= 99 && state.lit <= 1);\n' : ""}export default definePackage({ root: "${root}", classes: [scout] });\n`);
    assert.deepEqual(errors(out.found).map(item => item.text), [], root);
    assert.ok(out.files.some(file => file.endsWith("package.bin")), root);
  }
});

test("root: \"partial\" refuses each full-root construct at the construct (GAME1011)", async () => {
  const refusals: [string, string, string][] = [
    ["global field", `const other = deviceClass({ name: "other", state: { global: { score: number(0) } } });
export default definePackage({ root: "partial", classes: [other] });`, "number(0)"],
    ["merge action", `${player}player.on("hit", player.state.local.health.subtract(1))
      .precondition(player.state.local.health.atLeast(1), player.state.local.health.subtractClamped(1));
export default definePackage({ root: "partial", classes: [player] });`, "player.state.local.health.subtractClamped(1)"],
    ["value", `const game = defineGame({ state: { global: { hp: Bounded({ min: 0, max: 9 }) } } });
${player}export default definePackage({ root: "partial", classes: [player] });`, "Bounded({ min: 0, max: 9 })"],
  ];
  for (const [label, source, at] of refusals) {
    const out = await build(source + "\n");
    const found = errors(out.found).filter(item => item.code === 1011);
    assert.ok(found.some(item => item.at === at), `${label}: ${out.formatted}`);
    assert.match(out.formatted, /error GAME1011: A game with a partial root cannot have/, label);
  }
});

test("reads and writes of another class's fields are refused in any game (GAME1011)", async () => {
  const other = `const other = deviceClass({ name: "other", state: { local: { score: number({ min: 0, max: 9 }, 0) } } });\n`;
  for (const [source, at, text] of [
    [`player.on("peek", player.state.local.health.set(1)).precondition(other.state.local.score.atLeast(1));`,
      "other.state.local.score.atLeast(1)", /reads another class's fields only through its neighbors/],
    [`player.on("poke", other.state.local.score.set(1));`, "other.state.local.score.set(1)",
      /changes another class's fields only in a transaction, or the root's by a request/],
    [`player.on("copy", player.state.local.health.set(other.state.local.score));`, "other.state.local.score",
      /reads another class's fields/],
  ] as const) {
    for (const root of ["partial", "full"]) {
      const out = await build(`${other}${player}${source}\nexport default definePackage({ root: "${root}", classes: [other, player] });\n`);
      const [error] = errors(out.found);
      assert.equal(error?.code, 1011, out.formatted);
      assert.equal(error.at, at);
      assert.match(error.text, text);
    }
  }
});

test("atMost and LVar thresholds stay where one writer or growth makes them last", async () => {
  // atMost: a device's own field, in games with a partial or a full root alike; a game with a full root runs it since step 8.
  const full = await build(`${player}player.on("low", player.state.local.health.add(1))
    .precondition(player.state.local.health.atMost(5));
export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player] });\n`);
  assert.deepEqual(errors(full.found).map(item => item.text), []);
  // Under "liveCorrections" a value of the game is tested, its merge changing the device's own state. atMost makes it a
  // shared value, which a later change can make false (docs/state.md#how-a-value-is-kept).
  const threshold = await build(`const game = defineGame({ state: { global: { alarms: Sum() } } });
${player}player.on("alarmed", player.state.local.health.set(1))
  .precondition(game.state.global.alarms.atMost(3), player.state.local.health.set(1));
export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player] });\n`);
  assert.deepEqual(errors(threshold.found).map(item => item.text), []);
  // And read.
  const read = await build(`const game = defineGame({ state: { global: { alarms: Sum() } } });
${player}const seen = player.input("watch", { alarms: observe.global(game.state.global.alarms) });
player.on(seen, player.state.local.health.set(seen.alarms)).precondition(player.state.local.health.atLeast(0));
export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player] });\n`);
  assert.deepEqual(errors(read.found).map(item => item.text), []);
  // With a partial root a value grows, so only atLeast tests it.
  const upper = await build(`const game = defineGame({ state: { global: { alarms: Sum() } } });
${player}player.on("calm", player.state.local.health.set(1)).precondition(game.state.global.alarms.atMost(3));
export default definePackage({ root: "partial", classes: [player] });\n`);
  assert.match(errors(upper.found).map(item => item.text).join("\n"), /A game with a partial root cannot have atMost of a value of the game/);
  // An entry on a device is read by a name or a param of the names.
  const slot = await build(`const teamNames = ["red", "blue"] as const;
const game = defineGame({ state: { global: { teams: keyed({ points: Sum() }, teamNames) } } });
const player = deviceClass({
  name: "player",
  params: { team: setup.key(teamNames) },
  state: { local: { health: number({ min: 0, max: 1 }, 0) } },
});
player.on("score", game.state.global.teams.get(player.state.local.health as any).points.add(1));
export default definePackage({ classes: [player] });\n`);
  assert.match(errors(slot.found).map(item => item.text).join("\n"),
    /An entry of "teams" is read by one of its names, by a param of setup.key of its names\./);
});

test("the observe API is typed by scope", async () => {
  const header = `const game = defineGame({ state: { global: { alarms: Sum() } } });
const p = deviceClass({ name: "p", state: {
  local: { mine: number({ min: 0, max: 100 }, 0) },
  neighborhood: {
    beacon: number({ min: 2, max: 9 }, 2),
    lit: Flag(),
  },
} });
`;
  const reads = `${header}const seen = p.input("watch", { loudest: p.far.max(p.state.neighborhood.beacon),
  lit: p.far.sum(p.state.neighborhood.lit), alarms: observe.global(game.state.global.alarms) });
p.on(seen, p.state.local.mine.add(seen.lit)).precondition(seen.alarms.atLeast(seen.loudest));\n`;
  const good = await build(`${reads}export default definePackage({ classes: [p] });\n`);
  // It reads. observe.global reads a value's exact number, which only a shared value has: a full root's.
  assert.deepEqual(errors(good.found).map(item => item.text), []);
  const partial = await build(`${reads}export default definePackage({ root: "partial", classes: [p] });\n`);
  assert.deepEqual(errors(partial.found).map(item => [item.code, item.text]), [[1011,
    'A game with a partial root cannot have observe.global of "alarms" of the game: it reads the exact number, which only a value the root keeps in order has.']]);
  for (const wrong of ["p.far.sum(p.state.local.mine)", "observe.global(p.state.neighborhood.lit)",
    "p.far.max(game.state.global.alarms)"]) {
    const out = await build(`${header}const seen = p.input("watch", { x: ${wrong} });
p.on(seen, p.state.local.mine.add(1)).precondition(seen.x.atLeast(1));
export default definePackage({ classes: [p] });\n`);
    assert.match(errors(out.found).map(item => item.text).join("\n"), /not assignable|observe.global reads a value of the game/, wrong);
  }
});

test("frame sizes are checked from declared ranges, with exact bytes (GAME1013)", async () => {
  assert.deepEqual([0, 127, 128, 16_383, 16_384, 2 ** 21 - 1, 2 ** 21, 2 ** 28 - 1, 2 ** 28, 0xffff_ffff].map(varintBytes),
    [1, 1, 2, 2, 3, 3, 4, 4, 5, 5]);
  // A class's beacon: an index byte and a worst-case value per neighborhood field. A class has at most 32 scalar
  // fields, 19 + 32 × 6 = 211 bytes, so a beacon always fits the datagram.
  const fields = Array.from({ length: 32 }, (_, i) => `n${i}: number(0)`).join(", ");
  const beacon = await build(`const crowd = deviceClass({ name: "crowd", state: { neighborhood: { ${fields} } } });
export default definePackage({ classes: [crowd] });\n`);
  assert.deepEqual(errors(beacon.found).map(item => item.text), []);

  // Request and timeline event data are event inputs, lists included, limited by the frame alone: at their widths 290
  // u32 values take 1,160 bytes, which fit.
  const request = await build(`const game = defineGame({ state: { local: { open: number(1) } } });
export const told = game.timelineEvent("told", { big: event.list(290, event.u32(0, 4294967295)) });
export const ask = game.request("ask", { big: event.list(290, event.u32(0, 4294967295)) });
game.on(ask, game.state.local.open.set(0));
${player}export default definePackage({ classes: [player] });\n`);
  assert.deepEqual(errors(request.found).filter(item => item.code === 1013 || item.code === 1005), []);
  // Past 32 names, as long as the frame holds them.
  const names = Array.from({ length: 40 }, (_, i) => `d${i}: event.u32(0, 1)`).join(", ");
  const many = await build(`const game = defineGame({ state: { local: { open: number(1) } } });
export const told = game.timelineEvent("told", { ${names} });
${player}export default definePackage({ classes: [player] });\n`);
  assert.deepEqual(errors(many.found).filter(item => item.code !== 1003), []);

  // The rows' exact boundaries, through a model.
  const data = (n: number) => Array.from({ length: n }, (_, i) => ({ name: `d${i}`, code: i + 1, min: 0, max: 0xffff_ffff,
    count: 1, payloadWord: i + 1 }));
  const game = (n: number): GameModel => ({
    classInfo: { name: "root", code: 1, root: true }, fields: [], targets: [], predicates: [], operations: [],
    requests: [{ name: "ask", code: 1, captures: data(n), predicates: [], apply: [] }],
    package: { keys: [], environment: [], adapters: [], timelineEvents: [{ name: "tell", code: 1, data: data(n), once: false }] },
  });
  // At 4 bytes a u32 value: request data ≤ 1,422 bytes (the device's 6-byte id and owner number in the header), a
  // journal L record's data ≤ 1,438, a timeline event's ≤ 1,350, which the timeline's game events share.
  assert.deepEqual(frameProblems([game(337)], "partial"), []);
  assert.deepEqual(frameProblems([game(338)], "partial").map(item => item.message), [
    'Timeline event "tell" in the timeline may take 1359 bytes (7 fixed + 1352 for its data); the timeline holds 1357 for game events.',
  ]);
  assert.deepEqual(frameProblems([game(356)], "partial").map(item => item.message), [
    'Timeline event "tell" in the timeline may take 1431 bytes (7 fixed + 1424 for its data); the timeline holds 1357 for game events.',
    'Request "ask" in a 0xc1 request frame may take 1449 bytes (25 fixed + 1424 for its data); one radio frame holds 1447.',
  ]);
  assert.deepEqual(frameProblems([game(360)], "partial").map(item => item.message), [
    'Timeline event "tell" in the timeline may take 1447 bytes (7 fixed + 1440 for its data); the timeline holds 1357 for game events.',
    'Timeline event "tell" in a device\'s journal (L record) may take 1449 bytes (9 fixed + 1440 for its data); one radio frame holds 1447.',
    'Request "ask" in a 0xc1 request frame may take 1465 bytes (25 fixed + 1440 for its data); one radio frame holds 1447.',
  ]);
});

test("the frame budget is the firmware's datagram", async () => {
  const read = (path: string) => readFile(fileURLToPath(new URL(`../../../${path}`, import.meta.url)), "utf8");
  const codec = await read("include/bricks/tet/codec.hpp");
  assert.equal(Number(/max_datagram_bytes = (\d+);/.exec(codec)?.[1]), partialFrames.datagramBytes);
  assert.match(codec, /link_datagram_bytes = max_datagram_bytes;/);
  // The firmware asserts that disnet's mesh over ESP-NOW carries exactly this.
  assert.match(await read("devices/semaphore/main/main.cpp"),
    /static_assert\(bricks::disnet::mesh::payload_bytes == bricks::tet::bayou::max_datagram_bytes\);/);
  // The fixed bytes per frame are the C++ frames' (each also a static_assert there).
  const frames = await readFile(fileURLToPath(new URL("../../../include/bricks/tet/partial/frames.hpp", import.meta.url)), "utf8");
  const constant = (name: string) => Number(new RegExp(`${name} = (\\d+);`).exec(frames)?.[1]);
  assert.deepEqual({
    eventFixedBytes: constant("event_fixed_bytes"), reactionFixedBytes: constant("reaction_fixed_bytes"),
    requestFixedBytes: constant("request_fixed_bytes"),
    beaconFixedBytes: constant("beacon_fixed_bytes"), offerFixedBytes: constant("offer_fixed_bytes"),
    answerFixedBytes: constant("answer_fixed_bytes"),
  }, { eventFixedBytes: partialFrames.eventFixedBytes, reactionFixedBytes: partialFrames.reactionFixedBytes,
    requestFixedBytes: partialFrames.requestFixedBytes,
    beaconFixedBytes: partialFrames.beaconFixedBytes, offerFixedBytes: partialFrames.offerFixedBytes,
    answerFixedBytes: partialFrames.answerFixedBytes });
  // An E record's write number and an ending's request sequence are as wide as the C++ writes them.
  const values = await readFile(fileURLToPath(new URL("../../../include/bricks/tet/shared/values.hpp", import.meta.url)), "utf8");
  assert.equal(Number(/write_number_bytes = (\d+);/.exec(values)?.[1]), partialFrames.writeNumberBytes);
  assert.equal(1 + constant("request_sequence_width") + 1 + 60, partialFrames.endingRecordFixedBytes);
});

test("requests, timeline events and reactions are declared where the spec puts them", async () => {
  const refused: [string, RegExp][] = [
    [`${player}export const done = player.timelineEvent("done", {});`, /(Property '(timelineEvent|request)' does not exist|Only the game has requests and timeline events)/],
    // A request type exists only with its root rule: on the root class, with an action.
    [`${player}export const req = player.request("req", { n: event.u32(0, 3) });
player.on(req, player.state.local.health.set(0));
player.on("x", req.send({ n: 1 }));`, /(Property '(timelineEvent|request)' does not exist|Only the game has requests and timeline events)/],
    [`const game = defineGame({ state: { local: { open: number(1) } } });
export const req = game.request("req", { n: event.u32(0, 3) });
${player}player.on("x", req.send({ n: 1 }));`, /Request "req" has no rule/],
    [`const game = defineGame({ state: { local: { open: number(1) } } });
export const done = game.timelineEvent("done", {});
${player}game.on("x", game.state.local.open.set(0)).precondition(game.state.local.open.atLeast(0), game.state.local.open.set(0));`,
    /The merge of event "x" would never run/],
    [`const game = defineGame({ state: { local: { open: number(1) } } });
export const done = game.timelineEvent("done", {});
export const req = game.request("req", { n: event.u32(0, 3) });
game.on(req, game.state.local.open.set(0));
${player}game.on("x", req.send({ n: 1 }));`, /Devices send requests; the game does not/],
    [`const game = defineGame({ state: { local: { open: number(1) } } });
export const done = game.timelineEvent("done", { n: event.u32(0, 3) });
${player}export const req = game.request("req", { n: event.u32(0, 3) });
game.on(req, sequence(done.send({ n: req.data.n }), done.send({ n: 1 })));`,
    /sends at most one timeline event per rule/],
    [`const game = defineGame({ state: { local: { open: number(1) } } });
export const done = game.timelineEvent("done", {});
${player}player.on("x", done.send({}));`, /Only the game's rules send timeline events/],
    [`const game = defineGame({ state: { local: { open: number(1) }, global: { alarms: Sum() } } });
export const done = game.timelineEvent("done", {});
${player}player.on(done, player.state.local.health.set(1)).precondition(game.state.global.alarms.atLeast(1));`, /A reaction to a timeline event neither tests nor changes a value of the game/],
  ];
  for (const [source, message] of refused) {
    const out = await build(`${source}\nexport default definePackage({ classes: [player] });\n`);
    assert.match(errors(out.found).map(item => item.text).join("\n"), message, source);
  }
});

test("the root class's own events are ordinary events that may push a timeline event", async () => {
  for (const root of ["partial", "full"]) {
    const games = await model(`const teams = { values: { red: 0, blue: 1 } } as const;
const game = defineGame({ state: {
  local: { open: number({ min: 0, max: 1 }, 1) },
  global: { points: Sum() },
} });
export const won = game.timelineEvent("won", { team: event.u32(0, 1), board: event.list(2, event.u32(0, 9)) }, { once: true });
const pressed = game.input("award", { team: event.u32(0, 1) });
game.on(pressed,
  sequence(game.state.local.open.set(0), game.state.global.points.add(1), won.send({ team: pressed.team, board: [1, pressed.team] })))
  .precondition(all(game.state.local.open.atMost(1), game.state.global.points.atLeast(3)));
${player}const seen = won.data;
player.on(won, player.state.local.health.set(seen.board.at(1))).precondition(player.state.local.health.atLeast(seen.team));
export default definePackage({ root: "${root}", classes: [player] });
`);
    const referee = games.find(item => item.classInfo?.name === "game")!;
    assert.equal(referee.package?.kind, root);
    const [award] = referee.operations;
    assert.deepEqual(award.predicates!.map(index => referee.predicates[index - 1].source), ["atMost", root === "full" ? "shared" : "lvar"]);
    assert.deepEqual(award.apply.map(item => item.kind), ["set", root === "full" ? "share" : "contribute", "push"]);
    // A list argument becomes one operand per element.
    assert.deepEqual(award.apply[2].args, [{ value: 1 }, { value: 0, capture: 1, element: 0 }, { value: 0, capture: 1, element: 0 }]);
    assert.deepEqual(award.reconcile, award.apply);
    const reaction = games.find(item => item.classInfo?.name === "player")!.reactions![0];
    assert.deepEqual(reaction.apply, [{ code: 1, kind: "set", value: 0, capture: 1, element: 1 }]);
  }
});

test("a reaction may schedule a later event from the game time recorded with the timeline event", async () => {
  const games = await model(`const game = defineGame({ state: { local: { open: number(1) } } });
export const done = game.timelineEvent("done", {});
export const req = game.request("req", { n: event.u32(0, 3) });
game.on(req, sequence(game.state.local.open.set(0), done.send({})));
${player}const later = player.timer("later");
player.on(later, player.state.local.health.set(0));
player.on(done, later.start(1000));
export default definePackage({ classes: [player] });
`);
  const [reaction] = games.find(item => item.classInfo?.name === "player")!.reactions!;
  assert.equal(reaction.timed, true);
  assert.deepEqual(reaction.apply.map(item => [item.kind, item.value]), [["schedule", 1000]]);
});

test("a partial-root package has no device limit: memory follows the LVar entries heard", async () => {
  const limited = await build(`${flagRace}export default definePackage({ maxBoards: 8, classes: [player] });\n`);
  assert.equal(limited.files.length, 0);
  assert.match(limited.formatted, /maxBoards/);
  const free = await build(`${flagRace}export default definePackage({ classes: [player] });\n`);
  assert.deepEqual(errors(free.found), [], free.formatted);
});

test("the timeline budget's constants are session_control.hpp's", async () => {
  const header = await readFile(fileURLToPath(new URL("../../../include/bricks/tet/session_control.hpp", import.meta.url)), "utf8");
  for (const line of ["register_header_bytes = 1 + 2 + 8 + 4 + device_id_bytes + 8 + 2 + 8 + 1;",
    "capacity = bayou::max_datagram_bytes - (register_header_bytes + 2 + 8);", "boundary_bytes = 1 + 5;",
    "restart_reserve = 3 * boundary_bytes;", "organizer_reserve = 2 * boundary_bytes;", "event_fixed_bytes = 1 + 5 + 1;"]) {
    assert.ok(header.includes(line), line);
  }
  assert.deepEqual([timelineBudget.capacity, timelineBudget.restartReserve, timelineBudget.organizerReserve,
    timelineBudget.eventFixedBytes, timelineShare], [1397, 18, 12, 7, 1357]);
  for (const line of ["scheduled_bytes = 1 + 5 + 5 + 2;", "step_bytes = 1 + 5 + 2;", "cancel_bytes = 1 + 5 + 2;",
    "prepared_bytes = 1 + 5 + 2;"]) {
    assert.ok(header.includes(line), line);
  }
  assert.deepEqual([timelineBudget.boundaryBytes, timelineBudget.scheduledBytes, timelineBudget.cancelBytes,
    timelineBudget.stepBytes, timelineBudget.preparedBytes], [6, 13, 8, 8, 8]);
});

test("the build reports the timeline's room and warns of overuse (GAME1015)", async () => {
  const timeline = (found: readonly Found[]) => found.filter(item => item.code === 1015).map(item => [item.category, item.text]);
  const { Message, Warning } = ts.DiagnosticCategory;
  // flag-race's "won" is proven once: the information line only.
  const once = await build(`${flagRace}export default definePackage({ classes: [player] });\n`);
  assert.deepEqual(timeline(once.found), [[Message, 'The timeline holds at least 169 timeline events of the widest type, "won" ' +
    "(8 bytes each), in 1357 bytes; each organizer pause and resume takes 12 of them."]]);

  // The game's schedule comes out of the same bytes: a prepared pause its entry, a cancel and the entry again, and a
  // mark (42); a start on demand its start and its mark (14).
  const scheduled = await build(`${flagRace}export default definePackage({ classes: [player], schedule: [
    { do: "pause", at: gameTime(900), prepared: true }, { do: "start", at: after(300) }] });\n`);
  assert.deepEqual(timeline(scheduled.found), [[Message, 'The timeline holds at least 162 timeline events of the widest type, ' +
    '"won" (8 bytes each), in 1301 bytes (1357 less up to 56 for the game\'s schedule); each organizer pause and resume ' +
    "takes 12 of them."]]);

  // A timeline event every claim may push has no bound: a warning at it.
  const root = `const game = defineGame({ state: { local: { n: number({ min: 0, max: 1000 }, 0) } } });
`;
  const every = await build(`${root}export const scored = game.timelineEvent("scored", { v: event.u32(0, 4294967295) });
export const req = game.request("req", { v: event.u32(0, 4294967295) });
game.on(req, sequence(game.state.local.n.add(1), scored.send({ v: req.data.v })));
${player}export default definePackage({ classes: [player] });\n`);
  const unbounded = timeline(every.found);
  assert.equal(unbounded.length, 2);
  assert.deepEqual(unbounded[0], [Message, 'The timeline holds at least 123 timeline events of the widest type, "scored" ' +
    "(11 bytes each), in 1357 bytes; each organizer pause and resume takes 12 of them."]);
  assert.equal(unbounded[1][0], Warning);
  assert.match(String(unbounded[1][1]), /^Timeline event "scored" may be pushed an unbounded number of times in one session \(.+\); once the timeline is full the root refuses further pushes and the game goes on without them\.$/);

  // Few fit: large data. Two of them, each proven once, may take more than the timeline holds together.
  const list = (n: number) => `event.list(${n}, event.u32(0, 4294967295))`;
  const wide = await build(`${root}export const big = game.timelineEvent("big", { l: ${list(200)} }, { once: true });
export const huge = game.timelineEvent("huge", { l: ${list(200)} }, { once: true });
export const a = game.request("a", { l: ${list(200)} });
game.on(a, sequence(game.state.local.n.set(1), big.send({ l: a.data.l }))).precondition(game.state.local.n.atMost(0));
export const b = game.request("b", { l: ${list(200)} });
game.on(b, sequence(game.state.local.n.set(1), huge.send({ l: b.data.l }))).precondition(game.state.local.n.atMost(0));
${player}export default definePackage({ classes: [player] });\n`);
  assert.deepEqual(errors(wide.found).map(item => item.text), []);
  assert.deepEqual(timeline(wide.found), [
    [Message, 'The timeline holds at least 1 timeline events of the widest type, "big" (807 bytes each), in 1357 bytes; ' +
      "each organizer pause and resume takes 12 of them."],
    [Warning, 'Only 1 timeline events of type "big" are guaranteed to fit the timeline (fewer than 16); ' +
      "once it is full the root refuses further pushes and the game goes on without them."],
    [Warning, "The timeline events the root may push take up to 1614 bytes in one session; the timeline holds 1357, so the root " +
      "may refuse some of them."],
  ]);
});
