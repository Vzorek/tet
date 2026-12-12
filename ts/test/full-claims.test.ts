import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { buildGame } from "../analysis/game-build.js";
import { formatDiagnostic } from "../analysis/project.js";

// A game with a full root and a root class (docs/full-root.md): both classes run on the partial-root runtime (ABI 2
// logic), the device class reacting to the root's timeline events. A game with a full root has no requests.
const games = fileURLToPath(new URL("../../games/", import.meta.url));
const project = join(games, "full-claims", "tsconfig.json");
const tsconfig = `{"extends":"../../tsconfig.json","compilerOptions":{"noEmit":true},"include":["game.ts"],"exclude":[]}`;

test("full-claims builds its root class and its players' reactions for the partial-root runtime", async () => {
  const dir = await mkdtemp(join(tmpdir(), "tet-full-claims-"));
  try {
    const result = await buildGame(project, dir);
    assert.deepEqual(result.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)), []);
    assert.deepEqual(result.files.map(file => basename(file)).sort(), ["adapter-game-generic.js", "adapter-player-generic.js",
      "class-1.js", "class-2.js", "package.bin"]);

    // Header: 'G', name, revision, not pausable with corrections "liveCorrections" (bits 1–2), full root, ABI 2.
    const bytes = Buffer.from(await readFile(join(dir, "package.bin")));
    const name = "full-claims";
    const header = 1 + 2 + name.length + 4;
    assert.deepEqual([...bytes.subarray(header, header + 3)], [4, 1, 2]);

    // Classes in name order: player 1, the game 2. The organizer's call tests the claims, a value of the game, and pushes
    // a timeline event.
    const player = await readFile(join(dir, "class-1.js"), "utf8");
    const game = await readFile(join(dir, "class-2.js"), "utf8");
    assert.match(game, /api\.configure\(true, 2, 2\);/);
    assert.match(game, /return !\(n\.read\(0, 5, 3\) < 3\) && n\.read\(0\) <= 999;/);
    assert.match(game, /n\.pushTimelineEvent\(1, \[n\.read\(0\)\]\);/);

    // The claim changes a value of the game; the reaction is event 2, with the timeline event's data and one arm a
    // guard. The player registers the timeline event's layout and sends nothing.
    assert.match(player, /api\.configure\(true, 1, 2\);/);
    assert.match(player, /api\.on\(2, 1\);\n\s*api\.captureDefinition\(2, 1, 0, 1000, 1, 1\);/);
    assert.match(player, /api\.message\(1, 1, 0, 1000, 1\);/);
    assert.doesNotMatch(player, /api\.message\(0,|request/);
    // A guard that reads a container past its size is only false.
    assert.match(player, /if \(phase === 0\) return n\.read\(0, 2, 0\) === 9;/);
    assert.match(player, /if \(phase === 0\) return n\.read\(0\) <= 999;/);
  } finally { await rm(dir, { recursive: true, force: true }); }
});

test("a game with a full root refuses requests: sending one and declaring one are partial-root only (GAME1003)", async () => {
  const dir = await mkdtemp(join(games, ".full-claims-requests-"));
  const source = (root: "partial" | "full") => `import { definePackage, defineGame, deviceClass, event, sequence, Sum, number } from "../authoring.js";
const game = defineGame({ state: { local: { asked: number({ min: 0, max: 9 }, 0) } } });
const ping = game.timelineEvent("ping", { n: event.u32(0, 9) });
const ask = game.request("ask", { n: event.u32(0, 9) });
game.on(ask, sequence(game.state.local.asked.add(1), ping.send({ n: ask.data.n })))
  .precondition(game.state.local.asked.atMost(8));
const player = deviceClass({ name: "player", state: { local: { score: number({ min: 0, max: 9 }, 0) } } });
player.on("press", sequence(player.state.local.score.add(1), ask.send({ n: player.state.local.score })))
  .precondition(player.state.local.score.atMost(8));
export default definePackage({ root: "${root}", classes: [player] });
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
