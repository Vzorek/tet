import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { formatVersion } from "../analysis/format.js";
import { buildGame } from "../analysis/game-build.js";
import { formatDiagnostic } from "../analysis/project.js";

// A game with a full root and a root class (docs/full-root.md): both classes run on the partial-root runtime (of the format version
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

    // Header: 'G', the format version, name, revision, corrections "liveCorrections" (bits 1–2), full root.
    const bytes = Buffer.from(await readFile(join(dir, "package.bin")));
    const name = "full-claims";
    assert.equal(bytes.readUInt16LE(1), formatVersion);
    const header = 1 + 2 + 2 + name.length + 4;
    assert.deepEqual([...bytes.subarray(header, header + 2)], [4, 1]);

    // Classes in name order: player 1, the game 2. The organizer's call tests the claims, a value of the game, and pushes
    // a timeline event. The claims only grow and are tested only with atLeast, so they are an LVar (docs/state.md).
    const player = await readFile(join(dir, "class-1.js"), "utf8");
    const game = await readFile(join(dir, "class-2.js"), "utf8");
    assert.match(game, new RegExp(`api\\.configure\\(true, 2, ${formatVersion}\\);`));
    assert.match(game, /return n\.lvar\(0, 0\) >= 3 && n\.read\(0\) <= 999;/);
    assert.match(game, /n\.pushTimelineEvent\(1, \[n\.read\(0\)\]\);/);

    // The claim changes a value of the game; the reaction is event 2, with the timeline event's data and one arm a
    // guard. The player registers the timeline event's layout and sends nothing.
    assert.match(player, new RegExp(`api\\.configure\\(true, 1, ${formatVersion}\\);`));
    assert.match(player, /api\.on\(2, 1\);\n\s*api\.captureDefinition\(2, 1, 0, 1000, 1, 1\);/);
    assert.match(player, /api\.message\(1, 1, 0, 1000, 1\);/);
    assert.doesNotMatch(player, /api\.message\(0,|request/);
    // A guard that reads a container past its size is only false.
    assert.match(player, /if \(phase === 0\) return n\.read\(0, 2, 0\) === 9;/);
    assert.match(player, /if \(phase === 0\) return n\.read\(0\) <= 999;/);
  } finally { await rm(dir, { recursive: true, force: true }); }
});

test("a request builds under either root, and under liveCorrections", async () => {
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
    assert.equal(errors, "");
    assert.ok(live.files.length);

    // The same request builds with either kind of root.
    for (const root of ["partial", "full"]) {
      await writeFile(join(dir, "game.ts"), source(`root: "${root}"`));
      const built = await buildGame(join(dir, "tsconfig.json"), join(dir, `out-${root}`));
      assert.deepEqual(built.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)), [], root);
      assert.ok(built.files.length > 0, root);
    }
  } finally { await rm(dir, { recursive: true, force: true }); }
});
