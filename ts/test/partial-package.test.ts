import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { adapterTables } from "../analysis/adapter-bundle.js";
import { buildNativeGame } from "../analysis/native-game.js";
import { formatDiagnostic } from "../analysis/project.js";

// Step 4 of tet/docs/partial-root-games.md: a partial-root package that uses the partial-root runtime's constructs is emitted for it, with
// execution ABI 2 and the generated exports `rule`, `on`, `observe`, `message`, `contribute`, `lvar`, `request` and
// `notify`. The golden package is shared with the C++ tests (`package_tests`, `partial_js_tests`), which decode it and run
// its classes.
const golden = fileURLToPath(new URL("../../../test/fixtures/package-v4-partial-golden.hex", import.meta.url));
const authoring = fileURLToPath(new URL("../../native/authoring.js", import.meta.url));

/** Every partial-root runtime construct the build emits: a root class with a rule and an organizer event, LVars, a reaction. */
export const partialGoldenSource = `import { definePackage, DeviceClass, object, local, neighborhood, environment, event, observe, setup,
  all, sequence, due } from ${JSON.stringify(authoring)};
const teams = { values: { red: 0, blue: 1 } } as const;
export const referee = new DeviceClass("referee", {
  state: object({
    open: local.number({ min: 0, max: 1 }, 1),
    points: environment.KeyedCounter("team", teams),
    best: environment.Max({ min: 0, max: 300 }),
  }),
}, { singleton: true });
export const won = referee.notification("won", { team: event.u32(0, 1), tally: event.list(2, event.u32(0, 1000)) });
export const bonus = referee.notification("bonus", { team: event.u32(0, 1) });
const claimed = event.capture({ team: event.u32(0, 1) });
export const claim = referee.request("claim", claimed,
  all(referee.state.open.atLeast(1), referee.state.points.at(claimed.team).atLeast(10)),
  sequence(referee.state.open.set(0), won.notify({ team: claimed.team, tally: [7, 300] })));
const award = event.capture({ team: event.u32(0, 1) });
referee.registerEvent("award", award, referee.state.open.atMost(1),
  sequence(referee.state.points.add(award.team, 5), bonus.notify({ team: award.team })));
export const player = new DeviceClass("player", {
  info: object({ team: local.number({ min: 0, max: 1 }, setup.fromBundle("team", teams)) }),
  state: object({
    carrying: neighborhood.number({ min: 0, max: 1 }, 0),
    finished: local.number({ min: 0, max: 1 }, 0),
    cheer: local.number({ min: 0, max: 1 }, 0),
    picks: local.GCounter(),
  }),
});
player.registerEvent("pick", sequence(player.state.carrying.set(1), player.state.picks.add(1)));
const near = event.capture({ lit: observe.neighborhood.sum(player.state.carrying),
  mine: observe.environment(referee.state.points, player.info.team), speed: event.u32(1, 300) });
player.registerEvent("score", near, all(near.lit.atLeast(1), player.state.finished.atMost(0)),
  sequence(referee.state.points.add(player.info.team, 1), referee.state.best.max(near.speed)));
player.registerEvent("claim", referee.state.points.at(player.info.team).atLeast(10), claim.send({ team: player.info.team }));
player.on(won, sequence(player.state.finished.set(1), player.schedule("celebrate", 1000)));
player.registerEvent("celebrate", due(), player.state.cheer.set(1));
export default definePackage({ classes: [referee, player] });
`;

/**
 * A plain JS device adapter: event codes are build order (celebrate 1, claim 2, pick 3, score 4); score's input is its
 * speed.
 */
const playerAdapter = `(function(n) {
  n.adapter(function(event) {
    if (event === "pick") return [3];
    if (event === "score") return [4, 120];
    if (event === "claim") return [2];
    if (event === "forge") return [4, 120, 1];
    return [];
  });
  n.renderer(function() { return "finished " + n.read(3); });
})(__mjaculusModules["tet-bayou"]);
`;

/** The root's organizer buttons: award (event 1) to a team; its renderer shows whether the game is open. */
const refereeAdapter = `(function(n) {
  n.adapter(function(event) {
    if (event === "award-red") return [1, 0];
    if (event === "award-blue") return [1, 1];
    return [];
  });
  n.renderer(function() { return "open " + n.read(0); });
})(__mjaculusModules["tet-bayou"]);
`;

async function buildGolden(source = partialGoldenSource) {
  const dir = await mkdtemp(join(tmpdir(), "tet-partial-package-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "game.ts"), source);
    await writeFile(join(dir, "player.js"), playerAdapter);
    await writeFile(join(dir, "referee.js"), refereeAdapter);
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    const result = await buildNativeGame(join(dir, "tsconfig.json"), join(dir, "out"), { backend: "runtime", runtimePackage: {
      name: "partial-golden", revision: 1, adapters: [{ className: "player", deviceType: "generic", path: join(dir, "player.js") },
        { className: "referee", deviceType: "generic", path: join(dir, "referee.js") }],
    } });
    const errors = result.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error);
    const report = result.diagnostics.map(item => formatDiagnostic(item)).join("");
    const files = new Map(await Promise.all(result.files.map(async file =>
      [file.slice(join(dir, "out").length + 1), await readFile(file)] as const)));
    return { errors, report, files };
  } finally { await rm(dir, { recursive: true, force: true }); }
}

test("a partial-root package with partial-root runtime constructs builds with ABI 2 and matches the shared golden bytes", async () => {
  const { errors, report, files } = await buildGolden();
  // Compare messages, never the diagnostics: their source nodes make assert's diff of a failure grow without bound.
  assert.deepEqual(errors.map(item => formatDiagnostic(item)), []);
  const bytes = files.get("package.bin")!;
  if (process.env.TET_UPDATE_GOLDEN) await writeFile(golden, bytes.toString("hex") + "\n");
  assert.equal(bytes.toString("hex"), (await readFile(golden, "utf8")).trim());

  // Header: 'G', v4, name, revision, not pausable, partial root, ABI 2; no device limit follows.
  const name = "partial-golden";
  assert.deepEqual([...bytes.subarray(0, 2)], [0x47, 4]);
  const header = 2 + 2 + name.length + 4;
  assert.deepEqual([...bytes.subarray(header, header + 3)], [0, 0, 2]);

  // Classes in name order: player is class 1, referee class 2. Each line below was checked against the source.
  const player = files.get("class-1.js")!.toString("utf8");
  const referee = files.get("class-2.js")!.toString("utf8");
  const has = (code: string, ...lines: string[]) => assert.ok(code.includes(lines.join("\n  ")), lines.join("\n"));
  has(player, "api.configure(true, 1, 2);");
  // Targets in declaration order: referee.best (Max 0..300), referee.points (KeyedCounter, slots 0 and 1) and the
  // player's local GCounter picks. The player class contributes to all three, so it keeps a component word for each.
  has(player, "api.target([0,0,300,0,0,0,131073,1,0,4], 1, 0, 1, true);",
    "api.target([1,0,4294967295,0,0,0,131075,1,0,4], 3, 0, 2, true);",
    "api.target([2,0,4294967295,0,0,0,65541,0,0,1], 2, 0, 1, true);");
  // The referee contributes to points (award) but never to best: no component for best.
  has(referee, "api.target([0,0,300,0,0,0,131073,1,0,4], 1, 0, 1, false);",
    "api.target([1,0,4294967295,0,0,0,131075,1,0,4], 3, 0, 2, true);");
  // score: the device adapter's speed is word 1; the device records its reads after it, the sum of carrying and the
  // team's points, the slot from info field 0 (team).
  has(player, "api.captureDefinition(4, 3, 1, 300, 1, 1);",
    "api.observe(4, 1, 0, 4294967295, 3, 65538, 0, 0);",
    "api.observe(4, 2, 0, 4294967295, 1, 131075, 1, 0);");
  // The reaction to won: its data in capture-name order (tally, then team), then the game time its schedule uses.
  has(player, "api.on(5, 2);", "api.captureDefinition(5, 1, 0, 1000, 2, 1);", "api.captureDefinition(5, 2, 0, 1, 1, 3);",
    "api.recordTime(5);");
  // The claim it sends, then every notification of the package, which it decodes from 0xc4 frames.
  has(player, "api.message(0, 1, 0, 1, 1);", "api.message(1, 1, 0, 1, 1);", "api.message(1, 2, 0, 1000, 2);",
    "api.message(1, 2, 0, 1, 1);");
  // claim: an LVar threshold in the guard (no payload word), then the request.
  assert.ok(player.includes("if (phase === 0) return n.lvar(1, n.read(0)) >= 10;\n      n.request(1, [n.read(0)]);"));
  assert.ok(player.includes("n.contribute(1, n.read(0), 1);\n      n.contribute(0, 0, n.capture(3, 0));"));
  assert.ok(player.includes("return n.capture(1, 0) >= 1 && n.read(3) <= 0;"));
  assert.ok(player.includes("n.set(4, n.eventTime()); n.add(4, 1000);"));
  // The referee: award is an organizer event, then the rule for claim (request type 1).
  has(referee, "api.event(1, true, 0, 255, 0, 255, 0);", "api.captureDefinition(1, 1, 0, 1, 1, 1);",
    "api.rule(2, 1);", "api.captureDefinition(2, 1, 0, 1, 1, 1);");
  has(referee, "api.message(1, 1, 0, 1, 1);", "api.message(1, 2, 0, 1000, 2);", "api.message(1, 2, 0, 1, 1);");
  assert.ok(referee.includes("return n.read(0) >= 1 && n.lvar(1, n.capture(1, 0)) >= 10;"));
  assert.ok(referee.includes("n.notify(2, [7, 300, n.capture(1, 0)]);"));
  assert.ok(referee.includes("return n.read(0) <= 1;"));
});

test("device adapters supply only their own inputs: the device records reads (observe) itself", async () => {
  const { files } = await buildGolden();
  assert.ok(files.has("adapter-player-generic.js"));
  const game = { classInfo: { name: "p", code: 1, singleton: false }, fields: [], targets: [], predicates: [], operations: [{
    name: "watch", predicate: 0, apply: [], reconcile: [], captures: [
      { name: "a", code: 1, min: 0, max: 9, count: 1, payloadWord: 2, observe: { kind: "neighborhoodSum" as const, code: 65537 } },
      { name: "b", code: 2, min: 0, max: 9, count: 2, payloadWord: 1 },
    ] }] };
  assert.deepEqual(adapterTables(game).events, { watch: [1, 2] });
});

test("games with a full root and the reference backend still refuse the partial-root runtime's constructs", async () => {
  const full = await buildGolden(partialGoldenSource.replace("classes: [referee, player] }", 'root: "full", classes: [referee, player] }'));
  assert.match(full.report, /needs a game with a partial root; this package declares root: "full"/);
  assert.equal(full.files.size, 0);
});
