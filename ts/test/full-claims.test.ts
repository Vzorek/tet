import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { deviceLimitProblems } from "../analysis/device-limits.js";
import { buildGame } from "../analysis/game-build.js";
import type { GameModel } from "../analysis/game-model.js";
import { formatDiagnostic } from "../analysis/project.js";

// A game with a full root and a root class (tet/docs/partial-root-games.md#timeline-events-in-games-with-a-full-root;
// tet/test/full_root_schwi_tests.cpp): the root class runs on the partial-root runtime (ABI 2 logic), the device class in its
// history (ABI 1), turning each timeline event into an operation of its own history. A game with a full root has no requests.
const games = fileURLToPath(new URL("../../games/", import.meta.url));
const project = join(games, "full-claims", "tsconfig.json");
const tsconfig = `{"extends":"../../tsconfig.json","compilerOptions":{"noEmit":true},"include":["game.ts"],"exclude":[]}`;

test("full-claims builds its root class for the partial-root runtime and its players' reactions for Bayou", async () => {
  const dir = await mkdtemp(join(tmpdir(), "tet-full-claims-"));
  try {
    const result = await buildGame(project, dir);
    assert.deepEqual(result.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)), []);
    assert.deepEqual(result.files.map(file => basename(file)).sort(), ["adapter-player-generic.js",
      "adapter-referee-generic.js", "class-1.js", "class-2.js", "package.bin"]);

    // Header: 'G', name, revision, not pausable with remoteReconciliation "always" (bits 1–2), full root, ABI 1.
    const bytes = Buffer.from(await readFile(join(dir, "package.bin")));
    const name = "full-claims";
    const header = 1 + 2 + name.length + 4;
    assert.deepEqual([...bytes.subarray(header, header + 3)], [4, 1, 1]);

    // Classes in name order: player 1, referee 2. The organizer's call reads the claims LVar and pushes a timeline event.
    const player = await readFile(join(dir, "class-1.js"), "utf8");
    const referee = await readFile(join(dir, "class-2.js"), "utf8");
    assert.match(referee, /api\.configure\(true, 2, 2\);/);
    assert.match(referee, /return n\.lvar\(0, 0\) >= 3 && n\.read\(0\) <= 999;/);
    assert.match(referee, /n\.pushTimelineEvent\(1, \[n\.read\(0\)\]\);/);

    // The claim is a stable contribution; the reaction is event 2, the timeline event number first, its guard inside. The
    // player registers the timeline event's layout and sends nothing.
    assert.match(player, /api\.configure\(true, 1\);/);
    assert.match(player, /api\.event\(1, false, 1, 0, 1, 255, 0\);/);
    assert.match(player, /api\.captureDefinition\(2, 65535, 1, 65535, 1, 1\);\n\s*api\.captureDefinition\(2, 1, 0, 1000, 1, 1\);\n\s*api\.reaction\(2, 1\);/);
    assert.match(player, /api\.message\(1, 1, 0, 1000, 1\);/);
    assert.doesNotMatch(player, /api\.message\(0,|request/);
    // The guards of its arms are evaluated in its action, where one that reads a container past its size is only false.
    assert.match(player, /case 2:\n\s*if \(phase === 0\) return true;\n\s*if \(true\) \{\n\s*if \(holds\(n\.read\(0, 2, 0\) === 9\)\) \{/);
    assert.match(player, /else if \(holds\(n\.read\(0\) <= 999\)\) \{/);
  } finally { await rm(dir, { recursive: true, force: true }); }
});

test("a game with a full root refuses requests: sending one and declaring one are partial-root only (GAME1003)", async () => {
  const dir = await mkdtemp(join(games, ".full-claims-requests-"));
  // The event of the game with a full root keeps a merge, which a game with a partial root refuses.
  const source = (root: "partial" | "full") => `import { definePackage, DeviceClass, object, local, event, sequence } from "../authoring.js";
const referee = new DeviceClass("referee", { state: object({ asked: local.number({ min: 0, max: 9 }, 0) }) }, { singleton: true });
const ping = referee.timelineEvent("ping", { n: event.u32(0, 9) });
const asked = event.capture({ n: event.u32(0, 9) });
const ask = referee.request("ask", asked, referee.state.asked.atMost(8),
  sequence(referee.state.asked.add(1), ping.push({ n: asked.n })));
const player = new DeviceClass("player", { state: object({ score: local.number({ min: 0, max: 9 }, 0) }) });
player.registerEvent("press", player.state.score.atMost(8), sequence(player.state.score.add(1), ask.send({ n: player.state.score }))${
  root === "full" ? ", player.state.score.add(1)" : ""});
export default definePackage({ root: "${root}", classes: [referee, player] });
`;
  try {
    await writeFile(join(dir, "tsconfig.json"), tsconfig);
    await writeFile(join(dir, "game.ts"), source("full"));
    const full = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"));
    const errors = full.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)).join("\n");
    assert.match(errors, /error GAME1003: Sending a request needs a game with a partial root; this package declares root: "full"/);
    assert.match(errors, /error GAME1003: A request type needs a game with a partial root; this package declares root: "full"/);
    assert.deepEqual(full.files, []);

    // The same request in a game with a partial root builds.
    await writeFile(join(dir, "game.ts"), source("partial"));
    const partial = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"));
    assert.deepEqual(partial.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)), []);
    assert.ok(partial.files.length > 0);
  } finally { await rm(dir, { recursive: true, force: true }); }
});

test("a device class with timeline events in a game with a full root keeps one hidden word, so at most 63 fields", () => {
  const field = (index: number) => ({ name: `f${index}`, scope: "local", section: "state", codecKind: "number", min: 0,
    max: 1, value: 0, initializer: { kind: "literal", value: 0 } });
  const game = (fields: number) => ({
    classInfo: { name: "player", code: 1, singleton: false }, fields: Array.from({ length: fields }, (_, i) => field(i)),
    targets: [], predicates: [], operations: [], package: { timelineEvents: [{ name: "ping", code: 1, data: [] }] },
  }) as unknown as GameModel;
  assert.deepEqual(deviceLimitProblems(game(63)), []);
  assert.deepEqual(deviceLimitProblems(game(64)).map(problem => problem.message),
    ["Class player has 64 scalar fields (one more holds the timeline event number); a device accepts at most 63"]);
});

test("the root class of a game with a full root may not contribute, and its histories keep refusing partial-root-only reads", async () => {
  const dir = await mkdtemp(join(games, ".full-claims-refused-"));
  try {
    const cases = [
      [`root.registerEvent("bump", root.state.alarms.add(1));`, /Root event root\.bump contributes to an LVar/],
      [`player.registerEvent("alarmed", root.state.alarms.atLeast(3), player.state.score.set(1), player.state.score.set(1));`,
        /LVar threshold/],
    ] as const;
    for (const [line, text] of cases) {
      await writeFile(join(dir, "game.ts"), `import { definePackage, DeviceClass, object, local, environment, event } from "../authoring.js";
const root = new DeviceClass("root", { state: object({ alarms: environment.GCounter(), seen: local.number({ min: 0, max: 9 }, 0) }) }, { singleton: true });
const ping = root.timelineEvent("ping", { n: event.u32(0, 9) });
const player = new DeviceClass("player", { state: object({ score: local.number({ min: 0, max: 9 }, 0) }) });
player.registerEvent("press", player.state.score.atMost(8), player.state.score.add(1), player.state.score.add(1));
${line}
export default definePackage({ root: "full", remoteReconciliation: "always", classes: [root, player] });
`);
      await writeFile(join(dir, "tsconfig.json"), tsconfig);
      const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"));
      const messages = result.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)).join("\n");
      assert.match(messages, text);
      assert.deepEqual(result.files, []);
    }
  } finally { await rm(dir, { recursive: true, force: true }); }
});
