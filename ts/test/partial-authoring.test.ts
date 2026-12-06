import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { readDeviceClasses } from "../analysis/device-class.js";
import { frameProblems, partialFrames, varintBytes } from "../analysis/partial-frames.js";
import { buildNativeGame } from "../analysis/native-game.js";
import type { NativeGame } from "../analysis/native-model.js";
import { timelineBudget, timelineShare } from "../analysis/timeline-budget.js";
import { formatDiagnostic, loadProject } from "../analysis/project.js";

// Step 2 of tet/docs/partial-root-games.md: the authoring API, partial/full derivation, the scope rule and the one-frame
// size check.
const authoring = fileURLToPath(new URL("../../native/authoring.d.ts", import.meta.url));
const imports = `import { definePackage, DeviceClass, object, local, neighborhood, global, environment, event, observe, setup,
  all, sequence, due } from ${JSON.stringify(fileURLToPath(new URL("../../native/authoring.js", import.meta.url)))};\n`;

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
async function build(source: string, allowPause?: boolean): Promise<{ found: Found[]; files: readonly string[]; formatted: string }> {
  return scratch(source, async (project, dir) => {
    const result = await buildNativeGame(project, join(dir, "out"), { backend: "runtime",
      ...(allowPause ? { runtimePackage: { name: "t", revision: 1, allowPause, pausedEvents: "discard" } } : {}) });
    const found = result.diagnostics.map(item => ({
      code: item.code, category: item.category, text: ts.flattenDiagnosticMessageText(item.messageText, "\n"),
      at: item.file && item.start !== undefined ? item.file.text.slice(item.start, item.start + item.length!) : "",
    }));
    return { found, files: result.files, formatted: result.diagnostics.map(item => formatDiagnostic(item)).join("") };
  });
}

async function model(source: string): Promise<NativeGame[]> {
  return scratch(source, async project => {
    const { program, diagnostics } = loadProject(project);
    assert.deepEqual(diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
      .map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n")), []);
    const out: ts.Diagnostic[] = [];
    const games = readDeviceClasses(program!, [authoring], out);
    assert.ok(games);
    return games;
  });
}

const errors = (found: readonly Found[]) => found.filter(item => item.category === ts.DiagnosticCategory.Error);
const player = `const player = new DeviceClass("player", { state: object({
  health: local.number({ min: 0, max: 100 }, 100), lit: neighborhood.number({ min: 0, max: 1 }, 0),
}) });
`;

/** The spec's flag-race example (tet/docs/partial-root-games.md#1-authoring-api), without its device adapters. */
const flagRace = `const teams = { values: { red: 0, blue: 1 } } as const;
export const referee = new DeviceClass("referee", {
  state: object({
    open: local.number({ min: 0, max: 1 }, 1),
    points: environment.KeyedCounter("team", teams),
  }),
}, { singleton: true });
export const won = referee.timelineEvent("won", { team: event.u32(0, 1) }, { once: true });
const claimed = event.capture({ team: event.u32(0, 1) });
export const claim = referee.request("claim", claimed,
  all(referee.state.open.atLeast(1), referee.state.points.at(claimed.team).atLeast(10)),
  sequence(referee.state.open.set(0), won.push({ team: claimed.team })));
export const player = new DeviceClass("player", {
  info: object({ team: local.number({ min: 0, max: 1 }, setup.fromBundle("team", teams)) }),
  state: object({
    carrying: neighborhood.number({ min: 0, max: 1 }, 0),
    finished: local.number({ min: 0, max: 1 }, 0),
  }),
});
player.registerEvent("pick", player.state.carrying.set(1));
const near = event.capture({ lit: observe.neighborhood.sum(player.state.carrying) });
player.registerEvent("score", near, all(near.lit.atLeast(1), player.state.finished.atMost(0)),
  referee.state.points.add(player.info.team, 1));
player.registerEvent("claim", referee.state.points.at(player.info.team).atLeast(10),
  claim.send({ team: player.info.team }));
player.on(won, player.state.finished.set(1));
`;

test("the spec's example reads as a game with a partial root with a root class, a request, a timeline event and a reaction", async () => {
  const games = await model(`${flagRace}export default definePackage({ classes: [referee, player] });\n`);
  const [playerGame, referee] = games;
  assert.equal(referee.package?.kind, "partial");
  assert.deepEqual(referee.package?.timelineEvents?.map(({ name, code, once, data }) =>
    ({ name, code, once, data: data.map(item => [item.name, item.min, item.max]) })),
  [{ name: "won", code: 1, once: true, data: [["team", 0, 1]] }]);
  const points = referee.targets.find(item => item.name === "points")!;
  assert.deepEqual([points.kind, points.key, points.min, points.max], ["keyed", "team", 0, 1]);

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
  const games = await model(`const root = new DeviceClass("root", { state: object({ alarms: environment.GCounter(),
  best: environment.Max({ min: 0, max: 300 }) }) }, { singleton: true });
${player}const seen = event.capture({ alarms: observe.environment(root.state.alarms), amount: event.u32(1, 5),
  loudest: observe.neighborhood.max(player.state.lit) });
player.registerEvent("watch", seen, all(seen.loudest.atLeast(1), root.state.best.atLeast(200)),
  player.state.health.set(seen.amount));
export default definePackage({ classes: [root, player] });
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

test("without root the build derives the kind and says which, naming the first full-root construct", async () => {
  const partial = await build(`${player}player.registerEvent("hit", player.state.health.atLeast(1), player.state.health.subtract(1));
export default definePackage({ classes: [player] });\n`);
  const [info] = partial.found.filter(item => item.code === 1010);
  assert.equal(info.category, ts.DiagnosticCategory.Message);
  assert.match(info.text, /game with a partial root/);
  assert.deepEqual(errors(partial.found), []);
  assert.match(partial.formatted, /message GAME1010: This package is a game with a partial root/);

  const full = await build(`const other = new DeviceClass("other", { state: object({ score: global.number(0) }) });
${player}player.registerEvent("hit", player.state.health.atLeast(1), player.state.health.subtract(1), player.state.health.subtract(1));
export default definePackage({ remoteReconciliation: "always", classes: [other, player] });\n`);
  const [derived] = full.found.filter(item => item.code === 1010);
  assert.match(derived.text, /a game with a full root: it has global field "score"/);
  assert.equal(derived.at, "global.number(0)");
  assert.deepEqual(errors(full.found), []);

  // Partial-root-only constructs in a game derived to need a full root are errors, naming what made it full.
  const mixed = await build(`${player}player.registerEvent("hit", player.state.health.atLeast(1), player.state.health.subtract(1), player.state.health.subtract(1));
player.registerEvent("heal", player.state.health.add(1));
export default definePackage({ remoteReconciliation: "always", classes: [player] });\n`);
  assert.deepEqual(errors(mixed.found).map(item => [item.at, item.text]), [[
    'player.registerEvent("heal", player.state.health.add(1))',
    'Event "heal" without a merge action needs remoteReconciliation: "never" or a game with a partial root: under remoteReconciliation: "always" the root replays whole events, and a refused one needs a merge action.',
  ]]);

  // Declared roots print no derivation.
  for (const root of ["partial", "full"]) {
    const declared = await build(`${player}player.registerEvent("hit", player.state.health.atLeast(1), player.state.health.subtract(1), player.state.health.subtract(1));
export default definePackage({ root: "${root}"${root === "full" ? ', remoteReconciliation: "always"' : ""}, classes: [player] });\n`);
    assert.equal(declared.found.filter(item => item.code === 1010).length, 0, root);
  }
});

test("root: \"partial\" refuses each full-root construct at the construct (GAME1011)", async () => {
  const refusals: [string, string, string][] = [
    ["global field", `const other = new DeviceClass("other", { state: object({ score: global.number(0) }) });
export default definePackage({ root: "partial", classes: [other] });`, "global.number(0)"],
    ["merge action", `${player}player.registerEvent("hit", player.state.health.atLeast(1), player.state.health.subtract(1), player.state.health.subtractClamped(1));
export default definePackage({ root: "partial", classes: [player] });`, "player.state.health.subtractClamped(1)"],
    ["allowPause", `${player}export default definePackage({ root: "partial", allowPause: true, pausedEvents: "discard", classes: [player] });`, "true"],
    ["pausedEvents", `${player}export default definePackage({ root: "partial", allowPause: true, pausedEvents: "discard", classes: [player] });`, '"discard"'],
    ["guest class", `${player}const card = new DeviceClass("card", { state: object({ n: local.number(0) }) }, { guest: { hosts: ["player"] } });
export default definePackage({ root: "partial", classes: [player, card] });`, '{ hosts: ["player"] }'],
    ["root neighborhood field", `const root = new DeviceClass("root", { state: object({ open: local.number(1), here: neighborhood.number(0) }) }, { singleton: true });
export const done = root.timelineEvent("done", {});
${player}export default definePackage({ root: "partial", classes: [root, player] });`, "neighborhood.number(0)"],
  ];
  for (const [label, source, at] of refusals) {
    const out = await build(source + "\n");
    const found = errors(out.found).filter(item => item.code === 1011);
    assert.ok(found.some(item => item.at === at), `${label}: ${out.formatted}`);
    assert.match(out.formatted, /error GAME1011: A game with a partial root cannot have/, label);
  }
  // The build option counts too.
  const pausable = await build(`${player}export default definePackage({ root: "partial", classes: [player] });\n`, true);
  assert.match(errors(pausable.found).map(item => item.text).join("\n"), /cannot have the build option --allow-pause/);
});

test("reads and writes of another class's fields are refused in any game (GAME1011)", async () => {
  const other = `const other = new DeviceClass("other", { state: object({ score: local.number({ min: 0, max: 9 }, 0) }) });\n`;
  for (const [source, at, text] of [
    [`player.registerEvent("peek", other.state.score.atLeast(1), player.state.health.set(1));`,
      "other.state.score.atLeast(1)", /reads another class's fields only through observe or an LVar threshold/],
    [`player.registerEvent("poke", other.state.score.set(1));`, "other.state.score.set(1)",
      /changes another class's fields only by contributing to an LVar or sending a request/],
    [`player.registerEvent("copy", player.state.health.set(other.state.score));`, "other.state.score",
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
  const full = await build(`${player}player.registerEvent("low", player.state.health.atMost(5), player.state.health.add(1), player.state.health.add(1));
export default definePackage({ root: "full", remoteReconciliation: "always", classes: [player] });\n`);
  assert.deepEqual(errors(full.found).map(item => item.text), []);
  // An LVar threshold in a device event of a game with a full root stays partial-root only.
  const threshold = await build(`const root = new DeviceClass("root", { state: object({ alarms: environment.GCounter() }) }, { singleton: true });
${player}player.registerEvent("alarmed", root.state.alarms.atLeast(3), player.state.health.set(1), player.state.health.set(1));
export default definePackage({ root: "full", remoteReconciliation: "always", classes: [root, player] });\n`);
  assert.match(errors(threshold.found).map(item => item.text).join("\n"),
    /An LVar threshold guard needs a game with a partial root; this package declares root: "full"/);
  // LVar reads are atLeast only: the type has no atMost.
  const upper = await build(`const root = new DeviceClass("root", { state: object({ alarms: environment.GCounter() }) }, { singleton: true });
${player}player.registerEvent("calm", root.state.alarms.atMost(3), player.state.health.set(1));
export default definePackage({ classes: [root, player] });\n`);
  assert.match(errors(upper.found).map(item => item.text).join("\n"), /Property 'atMost' does not exist/);
  // A KeyedCounter slot on a device is a literal or an info field initialised from its key.
  const slot = await build(`const teams = { values: { red: 0, blue: 1 } } as const;
const root = new DeviceClass("root", { state: object({ points: environment.KeyedCounter("team", teams) }) }, { singleton: true });
const player = new DeviceClass("player", {
  info: object({ team: local.number({ min: 0, max: 1 }, setup.fromBundle("team", teams)) }),
  state: object({ health: local.number({ min: 0, max: 1 }, 0) }),
});
player.registerEvent("score", root.state.points.add(player.state.health, 1));
export default definePackage({ classes: [root, player] });\n`);
  assert.match(errors(slot.found).map(item => item.text).join("\n"),
    /A slot of KeyedCounter "points" is a literal from 0 through 1 or an info field initialised from setup key "team"\./);
});

test("the observe API is typed by scope", async () => {
  const header = `const root = new DeviceClass("root", { state: object({ alarms: environment.GCounter() }) }, { singleton: true });
const p = new DeviceClass("p", { state: object({
  beacon: neighborhood.number({ min: 2, max: 9 }, 2), lit: neighborhood.Flag(), mine: local.number({ min: 0, max: 100 }, 0),
}) });
`;
  const good = await build(`${header}const seen = event.capture({ loudest: observe.neighborhood.max(p.state.beacon),
  lit: observe.neighborhood.sum(p.state.lit), alarms: observe.environment(root.state.alarms) });
p.registerEvent("watch", seen, seen.alarms.atLeast(seen.loudest), p.state.mine.add(seen.lit));
export default definePackage({ classes: [root, p] });\n`);
  // It reads, and a partial-root package with it builds for the partial-root runtime (package ABI 2).
  assert.deepEqual(errors(good.found).map(item => item.text), []);
  for (const wrong of ["observe.neighborhood.sum(p.state.mine)", "observe.environment(p.state.lit)",
    "observe.neighborhood.max(root.state.alarms)"]) {
    const out = await build(`${header}const seen = event.capture({ x: ${wrong} });
p.registerEvent("watch", seen, seen.x.atLeast(1), p.state.mine.add(1));
export default definePackage({ classes: [root, p] });\n`);
    assert.match(errors(out.found).map(item => item.text).join("\n"), /not assignable/, wrong);
  }
});

test("frame sizes are checked from declared ranges, with exact bytes (GAME1013), and record words (GAME1005)", async () => {
  assert.deepEqual([0, 127, 128, 16_383, 16_384, 2 ** 21 - 1, 2 ** 21, 2 ** 28 - 1, 2 ** 28, 0xffff_ffff].map(varintBytes),
    [1, 1, 2, 2, 3, 3, 4, 4, 5, 5]);
  // A request of 255 u32 words takes 1,275 bytes, within the frame, and as many words as a record holds.
  const asking = (words: number) => build(`const root = new DeviceClass("root", { state: object({ open: local.number(1) }) }, { singleton: true });
export const ask = root.request("ask", event.capture({ big: event.list(${words}, event.u32(0, 4294967295)) }), root.state.open.set(0));
${player}export default definePackage({ classes: [root, player] });\n`);
  assert.deepEqual(errors((await asking(255)).found).map(item => item.text), []);
  // One more is a word too many, though the bytes would fit.
  const [tooMany] = errors((await asking(256)).found);
  assert.equal(tooMany.code, 1005);
  assert.equal(tooMany.text, "Request \"ask\" records 256 words; a device's record holds at most 255");
  // A class's beacon: an index byte and a worst-case value per neighborhood field. A class has at most 32 scalar
  // fields, 19 + 32 × 6 = 211 bytes, so a beacon always fits the datagram.
  const fields = Array.from({ length: 32 }, (_, i) => `n${i}: neighborhood.number(0)`).join(", ");
  const beacon = await build(`const crowd = new DeviceClass("crowd", { state: object({ ${fields} }) });
export default definePackage({ classes: [crowd] });\n`);
  assert.deepEqual(errors(beacon.found).map(item => item.text), []);

  // Request and timeline event data are event inputs, lists included, limited only by the frame.
  const request = await build(`const root = new DeviceClass("root", { state: object({ open: local.number(1) }) }, { singleton: true });
export const told = root.timelineEvent("told", { big: event.list(290, event.u32(0, 4294967295)) });
export const ask = root.request("ask", event.capture({ big: event.list(290, event.u32(0, 4294967295)) }), root.state.open.set(0));
${player}export default definePackage({ classes: [root, player] });\n`);
  assert.deepEqual(errors(request.found).filter(item => item.code === 1013).map(item => [item.at.split("(")[0], item.text]), [
    ["root.timelineEvent", 'Timeline event "told" in the timeline may take 1457 bytes (7 fixed + 1450 for its data); the timeline holds 1363 for game events.'],
    ["root.timelineEvent", 'Timeline event "told" in a device\'s journal (L record) may take 1462 bytes (12 fixed + 1450 for its data); one radio frame holds 1447.'],
    ["root.request", 'Request "ask" in a 0xc1 request frame may take 1470 bytes (20 fixed + 1450 for its data); one radio frame holds 1447.'],
  ]);
  // Past 32 names, as long as the frame holds them.
  const names = Array.from({ length: 40 }, (_, i) => `d${i}: event.u32(0, 1)`).join(", ");
  const many = await build(`const root = new DeviceClass("root", { state: object({ open: local.number(1) }) }, { singleton: true });
export const told = root.timelineEvent("told", { ${names} });
${player}export default definePackage({ classes: [root, player] });\n`);
  assert.deepEqual(errors(many.found).filter(item => item.code !== 1003), []);

  // The rows' exact boundaries, through a model.
  const data = (n: number) => Array.from({ length: n }, (_, i) => ({ name: `d${i}`, code: i + 1, min: 0, max: 0xffff_ffff,
    count: 1, payloadWord: i + 1 }));
  const game = (n: number): NativeGame => ({
    classInfo: { name: "root", code: 1, singleton: true }, fields: [], targets: [], predicates: [], operations: [],
    requests: [{ name: "ask", code: 1, captures: data(n), predicates: [], apply: [] }],
    package: { keys: [], environment: [], adapters: [], timelineEvents: [{ name: "tell", code: 1, data: data(n), once: false }] },
  });
  // Request data ≤ 1,427 bytes (the device's 6-byte id in the header), a journal L record's data ≤ 1,435 (a timeline
  // event's, ≤ 1,356, is the timeline's check). Each also says the timeline event cannot fit the timeline, whose game
  // events share 1,363 bytes.
  assert.deepEqual(frameProblems([game(285)], "partial").map(item => item.message), [
    'Timeline event "tell" in the timeline may take 1432 bytes (7 fixed + 1425 for its data); the timeline holds 1363 for game events.',
  ]);
  assert.deepEqual(frameProblems([game(286)], "partial").map(item => item.message), [
    'Timeline event "tell" in the timeline may take 1437 bytes (7 fixed + 1430 for its data); the timeline holds 1363 for game events.',
    'Request "ask" in a 0xc1 request frame may take 1450 bytes (20 fixed + 1430 for its data); one radio frame holds 1447.',
  ]);
  assert.deepEqual(frameProblems([game(288)], "partial").map(item => item.message), [
    'Timeline event "tell" in the timeline may take 1447 bytes (7 fixed + 1440 for its data); the timeline holds 1363 for game events.',
    'Timeline event "tell" in a device\'s journal (L record) may take 1452 bytes (12 fixed + 1440 for its data); one radio frame holds 1447.',
    'Request "ask" in a 0xc1 request frame may take 1460 bytes (20 fixed + 1440 for its data); one radio frame holds 1447.',
  ]);
  // In a game with a full root a reaction must fit the 8-word slot (GAME1005).
  const full = { ...game(7), requests: [] };
  const device: NativeGame = { classInfo: { name: "player", code: 2, singleton: false }, fields: [], targets: [], predicates: [],
    operations: [], reactions: [{ timelineEvent: 1, predicates: [], apply: [] }], package: full.package };
  assert.deepEqual(frameProblems([full, device], "full").map(item => [item.code, item.message]), [[1005,
    'The reaction of player to "tell" is a history operation of 9 words (its code, the timeline event number and 7 data ' +
    "words); in a game with a full root a slot holds 8."]]);
  // A reaction that schedules records its game time too.
  const six = { ...game(6), requests: [] };
  const timed: NativeGame = { ...device, package: six.package, reactions: [{ timelineEvent: 1, predicates: [], apply: [], timed: true }] };
  assert.deepEqual(frameProblems([six, timed], "full").map(item => item.message), [
    'The reaction of player to "tell" is a history operation of 9 words (its code, the timeline event number and 6 data ' +
    "words, one its recorded game time); in a game with a full root a slot holds 8."]);
});

test("the frame budget is the firmware's datagram", async () => {
  const read = (path: string) => readFile(fileURLToPath(new URL(`../../../${path}`, import.meta.url)), "utf8");
  const codec = await read("include/bricks/tet/bayou/codec.hpp");
  assert.equal(Number(/max_datagram_bytes = (\d+);/.exec(codec)?.[1]), partialFrames.datagramBytes);
  assert.match(await read("include/bricks/tet/bayou/owner_link.hpp"), /link_datagram_bytes = max_datagram_bytes;/);
  // The firmware asserts that its Flood over ESP-NOW carries exactly this.
  assert.match(await read("firmware/main/main.cpp"),
    /static_assert\(Router::max_payload_size == bricks::tet::bayou::max_datagram_bytes\);/);
  // The fixed bytes per frame are the C++ frames' (each also a static_assert there).
  const frames = await readFile(fileURLToPath(new URL("../../../include/bricks/tet/partial/frames.hpp", import.meta.url)), "utf8");
  const constant = (name: string) => Number(new RegExp(`${name} = (\\d+);`).exec(frames)?.[1]);
  assert.deepEqual({
    eventFixedBytes: constant("event_fixed_bytes"), reactionFixedBytes: constant("reaction_fixed_bytes"),
    requestFixedBytes: constant("request_fixed_bytes"),
    beaconFixedBytes: constant("beacon_fixed_bytes"),
  }, { eventFixedBytes: partialFrames.eventFixedBytes, reactionFixedBytes: partialFrames.reactionFixedBytes,
    requestFixedBytes: partialFrames.requestFixedBytes,
    beaconFixedBytes: partialFrames.beaconFixedBytes });
});

test("requests, timeline events and reactions are declared where the spec puts them", async () => {
  const refused: [string, RegExp][] = [
    [`${player}export const done = player.timelineEvent("done", {});`, /Declare requests and timeline events on the singleton/],
    // A request type exists only with its root rule: on the root class, with an action.
    [`${player}const ask = event.capture({ n: event.u32(0, 3) });
export const req = player.request("req", ask, player.state.health.set(0));
player.registerEvent("x", req.send({ n: 1 }));`, /Declare requests and timeline events on the singleton/],
    [`const root = new DeviceClass("root", { state: object({ open: local.number(1) }) }, { singleton: true });
const ask = event.capture({ n: event.u32(0, 3) });
// @ts-expect-error A request without its rule's action.
export const req = root.request("req", ask);
${player}player.registerEvent("x", req.send({ n: 1 }));`, /request requires a name, an event.capture binding, an optional guard and an action/],
    [`const root = new DeviceClass("root", { state: object({ open: local.number(1) }) }, { singleton: true });
export const done = root.timelineEvent("done", {});
${player}root.registerEvent("x", root.state.open.atLeast(0), root.state.open.set(0), root.state.open.set(0));`,
    /The root class's events take no merge/],
    [`const root = new DeviceClass("root", { state: object({ open: local.number(1) }) }, { singleton: true });
export const done = root.timelineEvent("done", {});
const ask = event.capture({ n: event.u32(0, 3) });
export const req = root.request("req", ask, root.state.open.set(0));
${player}root.registerEvent("x", req.send({ n: 1 }));`, /Events and reactions of non-root classes send requests; the root class does not/],
    [`const root = new DeviceClass("root", { state: object({ open: local.number(1) }) }, { singleton: true });
export const done = root.timelineEvent("done", { n: event.u32(0, 3) });
${player}const ask = event.capture({ n: event.u32(0, 3) });
export const req = root.request("req", ask, sequence(done.push({ n: ask.n }), done.push({ n: 1 })));`,
    /pushes at most one timeline event per rule/],
    [`const root = new DeviceClass("root", { state: object({ open: local.number(1) }) }, { singleton: true });
export const done = root.timelineEvent("done", {});
${player}player.registerEvent("x", done.push({}));`, /Only the root class's events and request rules push timeline events/],
    [`const root = new DeviceClass("root", { state: object({ open: local.number(1), alarms: environment.GCounter() }) }, { singleton: true });
export const done = root.timelineEvent("done", {});
${player}player.on(done, root.state.alarms.atLeast(1), player.state.health.set(1));`, /A reaction's guard cannot test an LVar/],
  ];
  for (const [source, message] of refused) {
    const out = await build(`${source}\nexport default definePackage({ classes: [${source.includes('"root"') ? "root, " : ""}player] });\n`);
    assert.match(errors(out.found).map(item => item.text).join("\n"), message, source);
  }
});

test("the root class's own events are ordinary events that may push a timeline event", async () => {
  for (const root of ["partial", "full"]) {
    const games = await model(`const teams = { values: { red: 0, blue: 1 } } as const;
const referee = new DeviceClass("referee", { state: object({
  open: local.number({ min: 0, max: 1 }, 1), points: environment.GCounter(),
}) }, { singleton: true });
export const won = referee.timelineEvent("won", { team: event.u32(0, 1), board: event.list(2, event.u32(0, 9)) }, { once: true });
const pressed = event.capture({ team: event.u32(0, 1) });
referee.registerEvent("award", pressed, all(referee.state.open.atMost(1), referee.state.points.atLeast(3)),
  sequence(referee.state.open.set(0), referee.state.points.add(1), won.push({ team: pressed.team, board: [1, pressed.team] })));
${player}const seen = won.data;
player.on(won, player.state.health.atLeast(seen.team), player.state.health.set(seen.board.at(1)));
export default definePackage({ root: "${root}", classes: [referee, player] });
`);
    const referee = games.find(item => item.classInfo?.name === "referee")!;
    assert.equal(referee.package?.kind, root);
    const [award] = referee.operations;
    assert.deepEqual(award.predicates!.map(index => referee.predicates[index - 1].source), ["atMost", "lvar"]);
    assert.deepEqual(award.apply.map(item => item.kind), ["set", "contribute", "push"]);
    // A list argument becomes one operand per element.
    assert.deepEqual(award.apply[2].args, [{ value: 1 }, { value: 0, capture: 1, element: 0 }, { value: 0, capture: 1, element: 0 }]);
    assert.deepEqual(award.reconcile, award.apply);
    const reaction = games.find(item => item.classInfo?.name === "player")!.reactions![0];
    assert.deepEqual(reaction.apply, [{ code: 1, kind: "set", value: 0, capture: 1, element: 1 }]);
  }
});

test("a reaction may schedule a later event from the game time recorded with the timeline event", async () => {
  const games = await model(`const root = new DeviceClass("root", { state: object({ open: local.number(1) }) }, { singleton: true });
export const done = root.timelineEvent("done", {});
const ask = event.capture({ n: event.u32(0, 3) });
export const req = root.request("req", ask, sequence(root.state.open.set(0), done.push({})));
${player}player.registerEvent("later", due(), player.state.health.set(0));
player.on(done, player.schedule("later", 1000));
export default definePackage({ classes: [root, player] });
`);
  const [reaction] = games.find(item => item.classInfo?.name === "player")!.reactions!;
  assert.equal(reaction.timed, true);
  assert.deepEqual(reaction.apply.map(item => [item.kind, item.value]), [["schedule", 1000]]);
  // Its guard still has no timers.
  const out = await build(`const root = new DeviceClass("root", { state: object({ open: local.number(1) }) }, { singleton: true });
export const done = root.timelineEvent("done", {});
${player}player.on(done, due(), player.state.health.set(0));
export default definePackage({ classes: [root, player] });
`);
  assert.match(errors(out.found).map(item => item.text).join("\n"), /due\(\) guards only events, not reactions or request rules/);
});

test("a partial-root package has no device limit: memory follows the LVar entries heard", async () => {
  const limited = await build(`${flagRace}export default definePackage({ maxBoards: 8, classes: [referee, player] });\n`);
  assert.equal(limited.files.length, 0);
  assert.match(limited.formatted, /maxBoards/);
  const free = await build(`${flagRace}export default definePackage({ classes: [referee, player] });\n`);
  assert.deepEqual(errors(free.found), [], free.formatted);
});

test("the timeline budget's constants are run_control.hpp's", async () => {
  const header = await readFile(fileURLToPath(new URL("../../../include/bricks/tet/run_control.hpp", import.meta.url)), "utf8");
  for (const line of ["capacity = bayou::max_datagram_bytes - (2 + 4 * 8 + 2 + 8);", "boundary_bytes = 1 + 5;",
    "restart_reserve = 3 * boundary_bytes;", "organizer_reserve = 2 * boundary_bytes;", "event_fixed_bytes = 1 + 5 + 1;"]) {
    assert.ok(header.includes(line), line);
  }
  assert.deepEqual([timelineBudget.capacity, timelineBudget.restartReserve, timelineBudget.organizerReserve,
    timelineBudget.eventFixedBytes, timelineShare], [1403, 18, 12, 7, 1363]);
});

test("the build reports the timeline's room and warns of overuse (GAME1015)", async () => {
  const timeline = (found: readonly Found[]) => found.filter(item => item.code === 1015).map(item => [item.category, item.text]);
  const { Message, Warning } = ts.DiagnosticCategory;
  // flag-race's "won" is proven once: the information line only.
  const once = await build(`${flagRace}export default definePackage({ classes: [referee, player] });\n`);
  assert.deepEqual(timeline(once.found), [[Message, 'The timeline holds at least 170 timeline events of the widest type, "won" ' +
    "(8 bytes each), in 1363 bytes; each organizer pause and resume takes 12 of them."]]);

  // A timeline event every claim may push has no bound: a warning at it.
  const root = `const root = new DeviceClass("root", { state: object({ n: local.number({ min: 0, max: 1000 }, 0) }) }, { singleton: true });
const ask = event.capture({ v: event.u32(0, 4294967295) });\n`;
  const every = await build(`${root}export const scored = root.timelineEvent("scored", { v: event.u32(0, 4294967295) });
export const req = root.request("req", ask, sequence(root.state.n.add(1), scored.push({ v: ask.v })));
${player}export default definePackage({ classes: [root, player] });\n`);
  const unbounded = timeline(every.found);
  assert.equal(unbounded.length, 2);
  assert.deepEqual(unbounded[0], [Message, 'The timeline holds at least 113 timeline events of the widest type, "scored" ' +
    "(12 bytes each), in 1363 bytes; each organizer pause and resume takes 12 of them."]);
  assert.equal(unbounded[1][0], Warning);
  assert.match(String(unbounded[1][1]), /^Timeline event "scored" may be pushed an unbounded number of times in one run \(.+\); once the timeline is full the root refuses further pushes and the game goes on without them\.$/);

  // Few fit: large data. Two of them, each proven once, may take more than the timeline holds together.
  const list = (n: number) => `event.list(${n}, event.u32(0, 4294967295))`;
  const wide = await build(`${root}const asked = event.capture({ l: ${list(150)} });
export const big = root.timelineEvent("big", { l: ${list(150)} }, { once: true });
export const huge = root.timelineEvent("huge", { l: ${list(150)} }, { once: true });
export const a = root.request("a", asked, root.state.n.atMost(0), sequence(root.state.n.set(1), big.push({ l: asked.l })));
export const b = root.request("b", asked, root.state.n.atMost(0), sequence(root.state.n.set(1), huge.push({ l: asked.l })));
${player}export default definePackage({ classes: [root, player] });\n`);
  assert.deepEqual(errors(wide.found).map(item => item.text), []);
  assert.deepEqual(timeline(wide.found), [
    [Message, 'The timeline holds at least 1 timeline events of the widest type, "big" (757 bytes each), in 1363 bytes; ' +
      "each organizer pause and resume takes 12 of them."],
    [Warning, 'Only 1 timeline events of type "big" are guaranteed to fit the timeline (fewer than 16); ' +
      "once it is full the root refuses further pushes and the game goes on without them."],
    [Warning, "The timeline events the root may push take up to 1514 bytes in one run; the timeline holds 1363, so the root " +
      "may refuse some of them."],
  ]);
});
