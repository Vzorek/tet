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

// Step 3 of tet/docs/partial-root-games.md: recorded reads, LVar thresholds, `once` timeline events and root field reports
// (tet/docs/scoped-verification.md#games-with-a-partial-root-and-the-root-class). Every adversarial game below must come out
// disproven or unknown, never proven.
const imports = `import { definePackage, deviceClass, local, neighborhood, environment, event, observe, setup,
  all, sequence } from ${JSON.stringify(fileURLToPath(new URL("../../games/authoring.js", import.meta.url)))};\n`;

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

/** The spec's flag-race (tet/docs/partial-root-games.md#1-authoring-api), with room for one more root rule or event. */
const flagRace = (extra = "") => `const teams = { values: { red: 0, blue: 1 } } as const;
export const referee = deviceClass({
  name: "referee", singleton: true,
  state: {
    open: local.number({ min: 0, max: 1 }, 1),
    points: environment.KeyedCounter("team", teams),
  },
});
export const won = referee.timelineEvent("won", { team: event.u32(0, 1) }, { once: true });
export const claim = referee.request("claim", { team: event.u32(0, 1) });
referee.on(claim, sequence(referee.state.open.set(0), won.send({ team: claim.data.team })))
  .precondition(all(referee.state.open.atLeast(1), referee.state.points.at(claim.data.team).atLeast(10)));
export const player = deviceClass({
  name: "player",
  params: { team: setup.number({ min: 0, max: 1 }, teams) },
  state: {
    carrying: neighborhood.number({ min: 0, max: 1 }, 0),
    finished: local.number({ min: 0, max: 1 }, 0),
  },
});
player.on("pick", player.state.carrying.set(1));
const near = player.input("score", { lit: player.far.sum(player.state.carrying) });
player.on(near, referee.state.points.add(player.params.team, 1))
  .precondition(all(near.lit.atLeast(1), player.state.finished.atMost(0)));
player.on("claim", claim.send({ team: player.params.team }))
  .precondition(referee.state.points.at(player.params.team).atLeast(10));
player.on(won, player.state.finished.set(1));
${extra}
export default definePackage({ classes: [referee, player] });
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
    ["player.on won", "reaction", false], ["referee.claim", "request", false],
  ]);
  for (const item of built.byName.values()) {
    assert.equal(item.invariantPreservation.status, "proven", item.operation);
    assert.equal(item.outputBounds.status, "proven", item.operation);
  }
  // Thresholds on growing values are monotonic; an upper bound on a field is not.
  assert.equal(built.byName.get("player.claim")!.predicateMonotonicity.status, "proven");
  assert.equal(built.byName.get("referee.claim")!.predicateMonotonicity.status, "proven");
  assert.equal(built.byName.get("player.score")!.predicateMonotonicity.status, "disproven");
});

test("once is disproven for a rule that reopens open, however the write is spelled (GAME1012)", async () => {
  const reopeners: [string, string][] = [
    ["a request rule", `export const reopen = referee.request("reopen", { n: event.u32(0, 3) });
referee.on(reopen, referee.state.open.set(1));`],
    ["an organizer event", `referee.on("reset", referee.state.open.set(1));`],
    ["an alias", `const gate = referee.state.open;
const reopenAction = gate.set(1);
referee.on("reset", reopenAction);`],
    ["a spread", `const resets = [referee.state.open.set(1)];
referee.on("reset", sequence(...resets));`],
    ["an indirect add, guarded by atMost", `referee.on("reset", referee.state.open.add(1)).precondition(referee.state.open.atMost(0));`],
    ["request data", `export const reopen = referee.request("reopen", { value: event.u32(0, 1) });
referee.on(reopen, referee.state.open.set(reopen.data.value));`],
    ["an LVar threshold", `referee.on("overtime", referee.state.open.set(1)).precondition(referee.state.points.at(0).atLeast(20));`],
    ["a second emitter", `export const steal = referee.request("steal", { team: event.u32(0, 1) });
referee.on(steal, won.send({ team: steal.data.team }))
  .precondition(referee.state.points.at(steal.data.team).atLeast(30));`],
  ];
  for (const [label, extra] of reopeners) {
    const built = await build(flagRace(extra));
    const result = once(built, "won");
    assert.equal(result.status, "disproven", label);
    const [error] = built.errors.filter(item => item.code === 1012);
    assert.ok(error, label);
    assert.equal(error.at, 'referee.timelineEvent("won", { team: event.u32(0, 1) }, { once: true })');
    assert.match(error.text, /Timeline event "won" is declared once, but it is disproven/);
    // Every other field report stays honest too: open is no longer written once.
    if (label !== "a second emitter") {
      assert.notEqual(built.rootVerification!.fields.find(item => item.field === "open")!.writtenOnce.status, "proven", label);
    }
  }
});

test("once: the next emission's data are fresh, and a threshold the rule raises does not close it", async () => {
  // Same team twice cannot pass (step leaves it), but the other team's request can: x == team, then x + 1.
  const dataTrap = await build(`export const root = deviceClass({ name: "root", singleton: true, state: {
  step: local.number({ min: 0, max: 2 }, 0) } });
export const done = root.timelineEvent("done", {}, { once: true });
export const finish = root.request("finish", { team: event.u32(0, 1) });
root.on(finish, sequence(root.state.step.add(1), done.send({})))
  .precondition(all(root.state.step.atLeast(finish.data.team), root.state.step.atMost(finish.data.team)));
const player = deviceClass({ name: "player", state: { n: local.number({ min: 0, max: 1 }, 0) } });
export default definePackage({ classes: [root, player] });
`);
  const result = once(dataTrap, "done");
  assert.equal(result.status, "disproven");
  // Raising the bar by one does not hold while the LVar keeps growing between root inputs.
  const growthTrap = await build(`export const root = deviceClass({ name: "root", singleton: true, state: {
  bar: local.number({ min: 0, max: 1000 }, 5), alarms: environment.GCounter() } });
export const done = root.timelineEvent("done", {}, { once: true });
root.on("check", sequence(root.state.bar.add(1), done.send({})))
  .precondition(root.state.alarms.atLeast(root.state.bar));
const player = deviceClass({ name: "player", state: { n: local.number({ min: 0, max: 1 }, 0) } });
player.on("alarm", root.state.alarms.add(1));
export default definePackage({ classes: [root, player] });
`);
  assert.equal(once(growthTrap, "done").status, "disproven");
});

test("a recorded read is any value of the read field's range, never the value the field is known to hold", async () => {
  // Every device only ever sets beacon to 7, yet a neighbourhood max can be the declared minimum (none in reach).
  const built = await build(`const root = deviceClass({ name: "root", singleton: true, state: { best: environment.Max({ min: 0, max: 300 }) } });
const p = deviceClass({
  name: "p",
  params: { cap: setup.number({ min: 300, max: 300 }) },
  state: { beacon: neighborhood.number({ min: 2, max: 9 }, 7), n: local.number({ min: 0, max: 9 }, 0) },
});
p.on("shine", p.state.beacon.set(7));
const loudest = p.far.max(p.state.beacon), many = p.far.sum(p.state.beacon), best = observe.environment(root.state.best);
p.on("seven", p.state.n.set(1)).precondition(loudest.atLeast(7));
p.on("two", p.state.n.set(2)).precondition(loudest.atLeast(2));
p.on("any", p.state.n.set(3)).precondition(many.atLeast(0));
p.on("capped", p.state.n.set(4)).precondition(p.params.cap.atLeast(best));
export default definePackage({ classes: [root, p] });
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
  const game = (amount: string, team: string) => `const teams = { values: { red: 0, blue: 1 } } as const;
const root = deviceClass({ name: "root", singleton: true, state: {
  limit: local.number({ min: 1, max: 1 }, 1), best: environment.Max({ min: 0, max: 300 }) } });
export const seen = root.timelineEvent("seen", { team: event.u32(0, 1) });
export const report = root.request("report", { team: event.u32(0, 1) });
root.on(report, seen.send({ team: report.data.team })).precondition(root.state.limit.atLeast(report.data.team));
const p = deviceClass({
  name: "p",
  params: { cap: setup.number({ min: 300, max: 300 }) },
  state: { n: local.number({ min: 0, max: 600 }, 0) },
});
const input = p.input("record", { amount: event.u32(0, 600) });
p.on(input, sequence(p.state.n.set(input.amount), root.state.best.max(${amount})));
p.on("tell", report.send({ team: ${team} }));
const heard = p.input("capped", { best: observe.environment(root.state.best) });
p.on(heard, p.state.n.set(4)).precondition(p.params.cap.atLeast(heard.best));
p.on(seen, p.state.n.set(5)).precondition(p.params.cap.atLeast(seen.data.team));
export default definePackage({ classes: [root, p] });
`;
  const good = await build(game("300", "1"));
  assert.equal(good.byName.get("p.record")!.outputBounds.status, "proven");
  assert.equal(good.byName.get("p.capped")!.predicateAlwaysTrue.status, "proven");
  assert.equal(good.byName.get("root.report")!.predicateAlwaysTrue.status, "proven");

  // `.max(input.amount)` may exceed 300 and `team: n` may exceed 1: their readers then take any u32.
  const bad = await build(game("input.amount", "p.state.n"));
  assert.equal(bad.byName.get("p.record")!.outputBounds.status, "disproven");
  assert.equal(bad.byName.get("p.tell")!.outputBounds.status, "disproven");
  notProven(bad.byName.get("p.capped")!.predicateAlwaysTrue.status, "Max read");
  notProven(bad.byName.get("root.report")!.predicateAlwaysTrue.status, "request data");
  // The root's timeline event data stay in range, so the reaction's data keep theirs.
  assert.equal(bad.byName.get("p.on seen")!.predicateAlwaysTrue.status, "proven");
});

test("LVars are compared only with atLeast: upper bounds and reaction reads are refused, and unsupported in the IR", async () => {
  const header = `const teams = { values: { red: 0, blue: 1 } } as const;
const root = deviceClass({ name: "root", singleton: true, state: { open: local.number({ min: 0, max: 1 }, 1),
  alarms: environment.GCounter(), points: environment.KeyedCounter("team", teams) } });
export const done = root.timelineEvent("done", {}, { once: true });
const p = deviceClass({ name: "p", params: { team: setup.number({ min: 0, max: 1 }, teams) },
  state: { n: local.number({ min: 0, max: 9 }, 0) } });
`;
  for (const [source, message] of [
    [`root.on("calm", root.state.open.set(0)).precondition(root.state.alarms.atMost(3));`, /Property 'atMost' does not exist/],
    [`root.on("calm", root.state.open.set(0)).precondition(root.state.points.at(0).atMost(3));`, /Property 'atMost' does not exist/],
    [`p.on(done, p.state.n.set(1)).precondition(root.state.alarms.atLeast(1));`, /A reaction's guard cannot test an LVar/],
  ] as const) {
    const built = await build(`${header}${source}\nexport default definePackage({ classes: [root, p] });\n`);
    assert.match(built.errors.map(item => item.text).join("\n"), message, source);
  }

  // Past the build, an LVar read in a reaction's guard is unsupported, never modeled as a value.
  const games = await modelOf(`${header}root.on("end", sequence(root.state.open.set(0), done.send({})))
    .precondition(root.state.open.atLeast(1));
p.on(done, p.state.n.set(1));
export default definePackage({ classes: [root, p] });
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
  const source = (reaction: string) => `const root = deviceClass({ name: "root", singleton: true, state: { open: local.number({ min: 0, max: 1 }, 1) } });
export const done = root.timelineEvent("done", {});
root.on("end", sequence(root.state.open.set(0), done.send({}))).precondition(root.state.open.atLeast(1));
const p = deviceClass({ name: "p", state: { hp: local.number({ min: 0, max: 9 }, 9), x: local.number({ min: 0, max: 9 }, 0) } });
p.on("hit", p.state.x.set(1)).precondition(p.state.hp.atLeast(1), p.state.x.set(1));
${reaction}
export default definePackage({ root: "full", remoteReconciliation: "always", classes: [root, p] });
`;
  const quiet = await build(source("p.on(done, p.state.x.set(2));"));
  assert.equal(quiet.byName.get("p.hit")!.preconditionStability.status, "proven");
  const lethal = await build(source("p.on(done, p.state.hp.set(0));"));
  assert.equal(lethal.byName.get("p.hit")!.preconditionStability.status, "disproven");
  // The root class's own events have one writer in a game with a full root too.
  assert.equal(lethal.byName.get("root.end")!.replayed, false);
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
