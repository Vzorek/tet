import assert from "node:assert/strict";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildGame, runGameDefinition, type BuildResult } from "../analysis/game-build.js";
import type { GameModel } from "../analysis/game-model.js";
import { verifyScopedPackage, type ScopedOperationVerification } from "../analysis/scoped-verification.js";

// See docs/rules.md: recorded reads, LVar thresholds, `once` timeline events and root field reports
// (docs/compiler.md). Every adversarial game below must come out
// disproven or unknown, never proven.
const imports = `import { definePackage, defineGame, deviceClass, event, observe, setup, all, sequence, Sum, keyed, Max, number } from ${JSON.stringify(fileURLToPath(new URL("../../games/authoring.js", import.meta.url)))};\n`;

type Built = BuildResult & { errors: { code: number; text: string; at: string }[]; byName: Map<string, ScopedOperationVerification> };
async function build(source: string): Promise<Built> {
  const dir = await mkdtemp(join(tmpdir(), "tet-partial-verification-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "game.ts"), imports + source);
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"), { resourceLimit: 10_000_000 });
    const errors = result.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error).map(item => ({
      code: item.code, text: ts.flattenDiagnosticMessageText(item.messageText, "\n"),
      at: item.file && item.start !== undefined ? item.file.text.slice(item.start, item.start + item.length!) : "",
    }));
    const byName = new Map((result.verification ?? []).map(item => [`${item.deviceClass}.${item.operation}`, item]));
    return { ...result, errors, byName };
  } finally { await rm(dir, { recursive: true, force: true }); }
}
const once = (built: Built, name: string) => built.rootVerification!.timelineEvents.find(item => item.timelineEvent === name)!.once;
const notProven = (status: string, label: string) => assert.notEqual(status, "proven", label);

/** The spec's flag-race (docs/rules.md), with room for one more root rule or event. */
const flagRace = (extra = "") => `const teamNames = ["red", "blue"] as const;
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
${extra}
export default definePackage({ root: "partial", classes: [player] });
`;

test("flag-race: won is proven once by open; open is written once and decreases; stability is against other devices", async () => {
  const built = await build(flagRace());
  assert.deepEqual(built.errors.filter(item => item.code !== 1003), []);
  assert.deepEqual(built.rootVerification!.timelineEvents.map(item => [item.timelineEvent, item.emitters, item.once.status]),
    [["won", ["claim"], "proven"]]);
  assert.deepEqual(built.rootVerification!.fields.map(item => [item.field, item.neverDecreases.status, item.writtenOnce.status]),
    [["open", "disproven", "proven"]]);
  // No GAME1001/1003 stability warnings: in a game with a partial root only other devices' operations are concurrent,
  // and their results have no reader but tick merging.
  assert.deepEqual(built.diagnostics.filter(item => item.code === 1001 || (item.code === 1003 &&
    item.category === ts.DiagnosticCategory.Warning)), []);
  const roles = [...built.byName.values()].map(item => [`${item.deviceClass}.${item.operation}`, item.role, item.replayed]);
  assert.deepEqual(roles, [
    ["player.claim", "event", false], ["player.pick", "event", false], ["player.score", "event", false],
    ["player.on won", "reaction", false], ["game.claim", "request", false],
  ]);
  for (const item of built.byName.values()) {
    assert.equal(item.invariantPreservation.status, "proven", item.operation);
    assert.equal(item.outputBounds.status, "proven", item.operation);
  }
  // Thresholds on growing values are monotonic; an upper bound on a field is not.
  assert.equal(built.byName.get("player.claim")!.predicateMonotonicity.status, "proven");
  assert.equal(built.byName.get("game.claim")!.predicateMonotonicity.status, "proven");
  assert.equal(built.byName.get("player.score")!.predicateMonotonicity.status, "disproven");
});

test("once is disproven for a rule that reopens open, however the write is spelled (GAME1012)", async () => {
  const reopeners: [string, string][] = [
    ["a request rule", `export const reopen = game.request("reopen", { n: event.u32(0, 3) });
game.on(reopen, game.state.local.open.set(1));`],
    ["an organizer event", `game.on("reset", game.state.local.open.set(1));`],
    ["an alias", `const gate = game.state.local.open;
const reopenAction = gate.set(1);
game.on("reset", reopenAction);`],
    ["a spread", `const resets = [game.state.local.open.set(1)];
game.on("reset", sequence(...resets));`],
    ["an indirect add, guarded by atMost", `game.on("reset", game.state.local.open.add(1)).precondition(game.state.local.open.atMost(0));`],
    ["request data", `export const reopen = game.request("reopen", { value: event.u32(0, 1) });
game.on(reopen, game.state.local.open.set(reopen.data.value));`],
    ["an LVar threshold", `game.on("overtime", game.state.local.open.set(1)).precondition(game.state.global.teams.get("red").points.atLeast(20));`],
    ["a second emitter", `export const steal = game.request("steal", { team: event.key(teamNames) });
game.on(steal, won.send({ team: steal.data.team }))
  .precondition(game.state.global.teams.get(steal.data.team).points.atLeast(30));`],
  ];
  for (const [label, extra] of reopeners) {
    const built = await build(flagRace(extra));
    const result = once(built, "won");
    assert.equal(result.status, "disproven", label);
    const [error] = built.errors.filter(item => item.code === 1012);
    assert.ok(error, label);
    assert.equal(error.at, 'game.timelineEvent("won", { team: event.key(teamNames) }, { once: true })');
    assert.match(error.text, /Timeline event "won" is declared once, but it is disproven/);
    // Every other field report stays honest too: open is no longer written once.
    if (label !== "a second emitter") {
      assert.notEqual(built.rootVerification!.fields.find(item => item.field === "open")!.writtenOnce.status, "proven", label);
    }
  }
});

test("once: the next emission's data are fresh, and a threshold the rule raises does not close it", async () => {
  // Same team twice cannot pass (step leaves it), but the other team's request can: x == team, then x + 1.
  const dataTrap = await build(`export const game = defineGame({ state: { local: {
  step: number({ min: 0, max: 2 }, 0) } } });
export const done = game.timelineEvent("done", {}, { once: true });
export const finish = game.request("finish", { team: event.u32(0, 1) });
game.on(finish, sequence(game.state.local.step.add(1), done.send({})))
  .precondition(all(game.state.local.step.atLeast(finish.data.team), game.state.local.step.atMost(finish.data.team)));
const player = deviceClass({ name: "player", state: { local: { n: number({ min: 0, max: 1 }, 0) } } });
export default definePackage({ root: "partial", classes: [player] });
`);
  const result = once(dataTrap, "done");
  assert.equal(result.status, "disproven");
  // Raising the bar by one does not hold while the LVar keeps growing between root inputs.
  const growthTrap = await build(`export const game = defineGame({ state: {
    local: { bar: number({ min: 0, max: 1000 }, 5) },
    global: { alarms: Sum() },
  } });
export const done = game.timelineEvent("done", {}, { once: true });
game.on("check", sequence(game.state.local.bar.add(1), done.send({})))
  .precondition(game.state.global.alarms.atLeast(game.state.local.bar));
const player = deviceClass({ name: "player", state: { local: { n: number({ min: 0, max: 1 }, 0) } } });
player.on("alarm", game.state.global.alarms.add(1));
export default definePackage({ root: "partial", classes: [player] });
`);
  assert.equal(once(growthTrap, "done").status, "disproven");
});

test("a recorded read is any value of the read field's range, never the value the field is known to hold", async () => {
  // Every device only ever sets beacon to 7, yet a neighbourhood max can be the declared minimum (none in reach).
  const built = await build(`const game = defineGame({ state: { global: { best: Max({ min: 0, max: 300 }) } } });
const p = deviceClass({
  name: "p",
  params: { cap: setup.number({ min: 300, max: 300 }) },
  state: { local: { n: number({ min: 0, max: 9 }, 0) }, neighborhood: { beacon: number({ min: 2, max: 9 }, 7) } },
});
p.on("shine", p.state.neighborhood.beacon.set(7));
const loudest = p.far.max(p.state.neighborhood.beacon), many = p.far.sum(p.state.neighborhood.beacon), best = observe.global(game.state.global.best);
p.on("seven", p.state.local.n.set(1)).precondition(loudest.atLeast(7));
p.on("two", p.state.local.n.set(2)).precondition(loudest.atLeast(2));
p.on("any", p.state.local.n.set(3)).precondition(many.atLeast(0));
p.on("capped", p.state.local.n.set(4)).precondition(p.params.cap.atLeast(best));
export default definePackage({ root: "partial", classes: [p] });
`);
  const result = (name: string) => built.byName.get(`p.${name}`)!;
  assert.equal(result("seven").predicateAlwaysTrue.status, "disproven");
  // The declared range holds a neighbourhood max at 2 or more, but elision never relies on a recorded read's range.
  assert.equal(result("two").predicateAlwaysTrue.status, "proven");
  assert.equal(result("two").predicateElided, false);
  assert.equal(result("any").predicateElided, true);
  // A Max reads within its range while every contribution is proven to stay in it (no contributions here).
  assert.equal(result("capped").predicateAlwaysTrue.status, "proven");
});

test("a Max or a request read over its declared range only while every sender is proven to stay in it", async () => {
  const game = (amount: string, team: string) => `const teamNames = ["red", "blue"] as const;
const game = defineGame({ state: {
  local: { limit: number({ min: 1, max: 1 }, 1) },
  global: { best: Max({ min: 0, max: 300 }) },
} });
export const seen = game.timelineEvent("seen", { team: event.u32(0, 1) });
export const report = game.request("report", { team: event.u32(0, 1) });
game.on(report, seen.send({ team: report.data.team })).precondition(game.state.local.limit.atLeast(report.data.team));
const p = deviceClass({
  name: "p",
  params: { cap: setup.number({ min: 300, max: 300 }) },
  state: { local: { n: number({ min: 0, max: 600 }, 0) } },
});
const input = p.input("record", { amount: event.u32(0, 600) });
p.on(input, sequence(p.state.local.n.set(input.amount), game.state.global.best.max(${amount})));
p.on("tell", report.send({ team: ${team} }));
const heard = p.input("capped", { best: observe.global(game.state.global.best) });
p.on(heard, p.state.local.n.set(4)).precondition(p.params.cap.atLeast(heard.best));
p.on(seen, p.state.local.n.set(5)).precondition(p.params.cap.atLeast(seen.data.team));
export default definePackage({ root: "partial", classes: [p] });
`;
  const good = await build(game("300", "1"));
  assert.equal(good.byName.get("p.record")!.outputBounds.status, "proven");
  assert.equal(good.byName.get("p.capped")!.predicateAlwaysTrue.status, "proven");
  assert.equal(good.byName.get("game.report")!.predicateAlwaysTrue.status, "proven");

  // `.max(input.amount)` may exceed 300 and `team: n` may exceed 1: their readers then take any u32.
  const bad = await build(game("input.amount", "p.state.local.n"));
  assert.equal(bad.byName.get("p.record")!.outputBounds.status, "disproven");
  assert.equal(bad.byName.get("p.tell")!.outputBounds.status, "disproven");
  notProven(bad.byName.get("p.capped")!.predicateAlwaysTrue.status, "Max read");
  notProven(bad.byName.get("game.report")!.predicateAlwaysTrue.status, "request data");
  // The root's timeline event data stay in range, so the reaction's data keep theirs.
  assert.equal(bad.byName.get("p.on seen")!.predicateAlwaysTrue.status, "proven");
});

test("LVars are compared only with atLeast: upper bounds and reaction reads are refused, and unsupported in the IR", async () => {
  const header = `const teamNames = ["red", "blue"] as const;
const game = defineGame({ state: {
  local: { open: number({ min: 0, max: 1 }, 1) },
  global: {
    alarms: Sum(),
    teams: keyed({ points: Sum() }, teamNames),
  },
} });
export const done = game.timelineEvent("done", {}, { once: true });
const p = deviceClass({ name: "p", params: { team: setup.key(teamNames) },
  state: { local: { n: number({ min: 0, max: 9 }, 0) } } });
`;
  for (const [source, message] of [
    [`game.on("calm", game.state.local.open.set(0)).precondition(game.state.global.alarms.atMost(3));`, /A game with a partial root cannot have atMost of a value of the game/],
    [`game.on("calm", game.state.local.open.set(0)).precondition(game.state.global.teams.get("red").points.atMost(3));`, /A game with a partial root cannot have atMost of a value of the game/],
    [`p.on(done, p.state.local.n.set(1)).precondition(game.state.global.alarms.atLeast(1));`, /A reaction to a timeline event neither tests nor changes a value of the game/],
  ] as const) {
    const built = await build(`${header}${source}\nexport default definePackage({ root: "partial", classes: [p] });\n`);
    assert.match(built.errors.map(item => item.text).join("\n"), message, source);
  }

  // Past the build, an LVar read in a reaction's guard is unsupported, never modeled as a value.
  const games = await modelOf(`${header}game.on("end", sequence(game.state.local.open.set(0), done.send({})))
    .precondition(game.state.local.open.atLeast(1));
p.on(done, p.state.local.n.set(1));
export default definePackage({ root: "partial", classes: [p] });
`);
  const player = games.find(item => item.classInfo?.name === "p")!;
  player.predicates.push({ name: "sneaky", source: "lvar", code: 1, value: 1 });
  player.reactions![0].predicates = [player.predicates.length];
  const { classes, root } = await verifyScopedPackage(games, { resourceLimit: 10_000_000 });
  const reaction = classes[games.indexOf(player)].find(item => item.role === "reaction")!;
  assert.equal(reaction.invariantPreservation.status, "unknown");
  assert.equal(reaction.predicateAlwaysTrue.status, "unknown");
  assert.equal(root!.timelineEvents[0].once.status, "proven");
});

test("a device event of a game with a full root is unstable when a reaction may change what its guard reads", async () => {
  const source = (reaction: string) => `const game = defineGame({ state: { local: { open: number({ min: 0, max: 1 }, 1) } } });
export const done = game.timelineEvent("done", {});
game.on("end", sequence(game.state.local.open.set(0), done.send({}))).precondition(game.state.local.open.atLeast(1));
const p = deviceClass({ name: "p", state: { local: { hp: number({ min: 0, max: 9 }, 9), x: number({ min: 0, max: 9 }, 0) } } });
p.on("hit", p.state.local.x.set(1)).precondition(p.state.local.hp.atLeast(1), p.state.local.x.set(1));
${reaction}
export default definePackage({ root: "full", corrections: "liveCorrections", classes: [p] });
`;
  const quiet = await build(source("p.on(done, p.state.local.x.set(2));"));
  assert.equal(quiet.byName.get("p.hit")!.preconditionStability.status, "proven");
  const lethal = await build(source("p.on(done, p.state.local.hp.set(0));"));
  assert.equal(lethal.byName.get("p.hit")!.preconditionStability.status, "disproven");
  // The root class's own events have one writer in a game with a full root too.
  assert.equal(lethal.byName.get("game.end")!.replayed, false);
});

async function modelOf(source: string): Promise<GameModel[]> {
  const { readDeviceClasses } = await import("../analysis/device-class.js");
  const { loadProject } = await import("../analysis/project.js");
  const dir = await mkdtemp(join(tmpdir(), "tet-partial-verification-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "game.ts"), imports + source);
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    const { program } = loadProject(join(dir, "tsconfig.json"));
    const games = readDeviceClasses(await runGameDefinition(program!, [fileURLToPath(new URL("../../games/authoring.d.ts", import.meta.url))]), []);
    assert.ok(games);
    return games;
  } finally { await rm(dir, { recursive: true, force: true }); }
}
