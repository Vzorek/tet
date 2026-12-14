import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { adapterTables } from "../analysis/adapter-core.js";
import { buildGame } from "../analysis/game-build.js";
import { formatVersion } from "../analysis/format.js";
import { formatDiagnostic } from "../analysis/project.js";
import { partialGoldenSource } from "./partial-golden-source.js";

// See docs/rules.md: a partial-root package that uses the partial-root runtime's constructs is emitted for it, with
// the format version and the generated exports `rule`, `on`, `observe`, `message`, `contribute`, `lvar`, `request` and
// `pushTimelineEvent`. The golden package is shared with the C++ tests (`package_tests`, `partial_js_tests`), which decode it and run
// its classes.
const golden = fileURLToPath(new URL("../../../test/fixtures/package-partial-golden.hex", import.meta.url));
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
  n.renderer(function(event, api) { api.text("finished " + n.read(3)); });
})(__mjaculusModules["tet-bayou"]);
`;

/** The root's organizer buttons: award (event 1) to a team; its renderer shows whether the game is open. */
const refereeAdapter = `(function(n) {
  n.adapter(function(event) {
    if (event === "award-red") return [1, 0];
    if (event === "award-blue") return [1, 1];
    return [];
  });
  n.renderer(function(event, api) { api.text("open " + n.read(0)); });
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
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"), { package: {
      name: "partial-golden", revision: 1, adapters: [{ className: "player", deviceType: "generic", path: join(dir, "player.js") },
        { className: "game", deviceType: "generic", path: join(dir, "referee.js") }],
    } });
    const errors = result.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error);
    const report = result.diagnostics.map(item => formatDiagnostic(item)).join("");
    const files = new Map(await Promise.all(result.files.map(async file =>
      [file.slice(join(dir, "out").length + 1), await readFile(file)] as const)));
    return { errors, report, files };
  } finally { await rm(dir, { recursive: true, force: true }); }
}

test("a partial-root package with partial-root runtime constructs builds with the format version and matches the shared golden bytes", async () => {
  const { errors, report, files } = await buildGolden();
  // Compare messages, never the diagnostics: their source nodes make assert's diff of a failure grow without bound.
  assert.deepEqual(errors.map(item => formatDiagnostic(item)), []);
  const bytes = files.get("package.bin")!;
  if (process.env.TET_UPDATE_GOLDEN) await writeFile(golden, bytes.toString("hex") + "\n");
  assert.equal(bytes.toString("hex"), (await readFile(golden, "utf8")).trim());

  // Header: 'G', the format version, name, revision, the pause byte, partial root; no device limit follows.
  const name = "partial-golden";
  assert.equal(bytes[0], 0x47);
  assert.equal(bytes.readUInt16LE(1), formatVersion);
  const header = 1 + 2 + 2 + name.length + 4;
  assert.deepEqual([...bytes.subarray(header, header + 2)], [0, 0]);

  // Classes in name order: player is class 1, the game class 2. Each line below was checked against the source.
  const player = files.get("class-1.js")!.toString("utf8");
  const game = files.get("class-2.js")!.toString("utf8");
  const has = (code: string, ...lines: string[]) => assert.ok(code.includes(lines.join("\n")), lines.join("\n"));
  has(player, `api.configure(true, 1, ${formatVersion});`);
  // The player's local Sum picks is a u32 field, after its other fields and before celebrate's due time.
  has(player, "api.field([4,0,4294967295,0,0,0,65541,0,0,1,4,4]);");
  // Targets in declaration order: game.best (Max 0..300) and game.teams.points (a Sum, slots 0 and 1). The player
  // class contributes to both, so it keeps a component word for each. Each carries its width and offset last: the Max
  // by its range (u16), the entries' Sum u32 a slot, after the fields.
  has(player, "api.target([0,0,300,0,0,0,131074,1,0,4,2,12], 1, 1, true);",
    "api.target([1,0,4294967295,0,0,0,131075,1,0,4,4,14], 2, 2, true);");
  // The game contributes to points (award) but never to best: no component for best.
  has(game, "api.target([0,0,300,0,0,0,131074,1,0,4,0,0], 1, 1, false);",
    "api.target([1,0,4294967295,0,0,0,131075,1,0,4,4,1], 2, 2, true);");
  // score: the device adapter's speed is word 1; the device records its read after it, the sum of carrying. The team's
  // points are no recorded read: a partial root has no exact read of a value of the game (docs/state.md).
  has(player, "api.captureDefinition(4, 2, 1, 300, 1, 1);",
    "api.observe(4, 1, 0, 4294967295, 3, 65538, 0, 2);",
    "api.on(5, 2);");
  // The reaction to won: its data in capture-name order (tally, then team), then the game time its schedule uses.
  has(player, "api.on(5, 2);", "api.captureDefinition(5, 1, 0, 1000, 2, 1);", "api.captureDefinition(5, 2, 0, 1, 1, 1);",
    "api.recordTime(5);");
  // The claim it sends, then every timeline event of the package, whose timeline events it applies.
  has(player, "api.message(0, 1, 0, 1, 1);", "api.message(1, 1, 0, 1, 1);", "api.message(1, 2, 0, 1000, 2);",
    "api.message(1, 2, 0, 1, 1);");
  // claim: an LVar threshold in the guard (no payload word), then the request.
  assert.ok(player.includes("if (phase === 0) return n.lvar(1, n.read(0)) >= 10;\nn.request(1, [n.read(0)]);"));
  assert.ok(player.includes("n.contribute(1, n.read(0), 1);\nn.contribute(0, 0, n.capture(2, 0));"));
  assert.ok(player.includes("return n.capture(1, 0) >= 1 && n.read(3) <= 0;"));
  assert.ok(player.includes("n.set(1, 1);\nn.add(4, 1);"));
  assert.ok(player.includes("n.set(5, n.eventTime()); n.add(5, 1000);"));
  // The game: award is an organizer event, then the rule for claim (request type 1).
  has(game, "api.event(1, true, 0, 255, 0, 255, 0);", "api.captureDefinition(1, 1, 0, 1, 1, 1);",
    "api.rule(2, 1);", "api.captureDefinition(2, 1, 0, 1, 1, 1);");
  has(game, "api.message(1, 1, 0, 1, 1);", "api.message(1, 2, 0, 1000, 2);", "api.message(1, 2, 0, 1, 1);");
  assert.ok(game.includes("return n.read(0) >= 1 && n.lvar(1, n.capture(1, 0)) >= 10;"));
  assert.ok(game.includes("n.pushTimelineEvent(2, [7, 300, n.capture(1, 0)]);"));
  assert.ok(game.includes("return n.read(0) <= 1;"));
});

test("device adapters supply only their own inputs: the device records reads (observe) itself", async () => {
  const { files } = await buildGolden();
  assert.ok(files.has("adapter-player-generic.js"));
  const game = { classInfo: { name: "p", code: 1, root: false }, fields: [], targets: [], predicates: [], operations: [{
    name: "watch", predicate: 0, apply: [], reconcile: [], captures: [
      { name: "a", code: 1, min: 0, max: 9, count: 1, payloadWord: 2, observe: { kind: "neighborhoodSum" as const, code: 65537 } },
      { name: "b", code: 2, min: 0, max: 9, count: 2, payloadWord: 1 },
    ] }] };
  assert.deepEqual(adapterTables(game).events, { watch: [1, 2] });
});

test("the golden game builds with a full root too: a partial root is a full root with features turned off", async () => {
  const full = await buildGolden(partialGoldenSource.replace('root: "partial"', 'root: "full"'));
  // Its request rule tests a value of the game, as under a partial root.
  assert.doesNotMatch(full.report, /error (GAME|TS)/);
  assert.ok(full.files.size > 0);
});
