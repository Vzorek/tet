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

// A game with a full root and a root class (docs/full-root.md;
// test/full_root_schwi_tests.cpp): the root class runs on the partial-root runtime (ABI 2 logic), the device class in its
// history (ABI 1), turning each timeline event into an operation of its own history. Histories take no requests.
const games = fileURLToPath(new URL("../../games/", import.meta.url));
const project = join(games, "full-claims", "tsconfig.json");
const tsconfig = `{"extends":"../../tsconfig.json","compilerOptions":{"noEmit":true},"include":["game.ts"],"exclude":[]}`;

test("full-claims builds its root class for the partial-root runtime and its players' reactions for Bayou", async () => {
  const dir = await mkdtemp(join(tmpdir(), "tet-full-claims-"));
  try {
    const result = await buildGame(project, dir);
    assert.deepEqual(result.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)), []);
    assert.deepEqual(result.files.map(file => basename(file)).sort(), ["adapter-game-generic.js", "adapter-player-generic.js",
      "class-1.js", "class-2.js", "package.bin"]);

    // Header: 'G', name, revision, corrections "liveCorrections" (bits 1–2), full root, ABI 1.
    const bytes = Buffer.from(await readFile(join(dir, "package.bin")));
    const name = "full-claims";
    const header = 1 + 2 + name.length + 4;
    assert.deepEqual([...bytes.subarray(header, header + 3)], [4, 1, 1]);

    // Classes in name order: player 1, the game 2. The organizer's call reads the claims LVar and pushes a timeline event.
    const player = await readFile(join(dir, "class-1.js"), "utf8");
    const game = await readFile(join(dir, "class-2.js"), "utf8");
    assert.match(game, /api\.configure\(true, 2, 2\);/);
    assert.match(game, /return n\.lvar\(0, 0\) >= 3 && n\.read\(0\) <= 999;/);
    assert.match(game, /n\.pushTimelineEvent\(1, \[n\.read\(0\)\]\);/);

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

test("a request builds under either root, but not under liveCorrections, whose histories do not run it (GAME1016)", async () => {
  const dir = await mkdtemp(join(games, ".full-claims-requests-"));
  const source = (options: string) => `import { definePackage, defineGame, deviceClass, event, sequence, Sum, number } from "../authoring.js";
const game = defineGame({ state: { local: { asked: number({ min: 0, max: 9 }, 0) } } });
const ping = game.timelineEvent("ping", { n: event.u32(0, 9) });
const ask = game.request("ask", { n: event.u32(0, 9) });
game.on(ask, sequence(game.state.local.asked.add(1), ping.send({ n: ask.data.n })))
  .precondition(game.state.local.asked.atMost(8));
const player = deviceClass({ name: "player", state: { local: { score: number({ min: 0, max: 9 }, 0) } } });
player.on("press", sequence(player.state.local.score.add(1), ask.send({ n: player.state.local.score })))
  .precondition(player.state.local.score.atMost(8));
export default definePackage({ ${options}, classes: [player] });
`;
  try {
    await writeFile(join(dir, "tsconfig.json"), tsconfig);
    await writeFile(join(dir, "game.ts"), source(`root: "full", corrections: "liveCorrections"`));
    const live = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"));
    const errors = live.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)).join("\n");
    assert.match(errors, /error GAME1016: Sending a request needs corrections: "pausedCorrectionsOnly"/);
    assert.match(errors, /error GAME1016: A request type needs corrections: "pausedCorrectionsOnly"/);
    assert.deepEqual(live.files, []);

    // The same request builds with either kind of root.
    for (const root of ["partial", "full"]) {
      await writeFile(join(dir, "game.ts"), source(`root: "${root}"`));
      const built = await buildGame(join(dir, "tsconfig.json"), join(dir, `out-${root}`));
      assert.deepEqual(built.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)), [], root);
      assert.ok(built.files.length > 0, root);
    }
  } finally { await rm(dir, { recursive: true, force: true }); }
});

test("a device class with timeline events in a game with a full root keeps one hidden word, so at most 63 fields", () => {
  const field = (index: number) => ({ name: `f${index}`, scope: "local", section: "state", codecKind: "number", min: 0,
    max: 1, value: 0, initializer: { kind: "literal", value: 0 } });
  const game = (fields: number) => ({
    classInfo: { name: "player", code: 1, root: false }, fields: Array.from({ length: fields }, (_, i) => field(i)),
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
      [`game.on("bump", game.state.global.alarms.add(1));`, /Root event game\.bump changes a value of the game/],
      [`player.on("alarmed", player.state.local.score.set(1)).precondition(game.state.global.alarms.atLeast(3), player.state.local.score.set(1));`,
        /test of a value of the game/],
    ] as const;
    for (const [line, text] of cases) {
      await writeFile(join(dir, "game.ts"), `import { definePackage, defineGame, deviceClass, event, Sum, number } from "../authoring.js";
const game = defineGame({ state: { local: { seen: number({ min: 0, max: 9 }, 0) }, global: { alarms: Sum() } } });
const ping = game.timelineEvent("ping", { n: event.u32(0, 9) });
const player = deviceClass({ name: "player", state: { local: { score: number({ min: 0, max: 9 }, 0) } } });
player.on("press", player.state.local.score.add(1)).precondition(player.state.local.score.atMost(8), player.state.local.score.add(1));
${line}
export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player] });
`);
      await writeFile(join(dir, "tsconfig.json"), tsconfig);
      const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"));
      const messages = result.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)).join("\n");
      assert.match(messages, text);
      assert.deepEqual(result.files, []);
    }
  } finally { await rm(dir, { recursive: true, force: true }); }
});
