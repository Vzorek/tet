import assert from "node:assert/strict";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { formatVersion } from "../analysis/format.js";
import { buildGame } from "../analysis/game-build.js";
import { formatDiagnostic } from "../analysis/project.js";

// The board run's game (docs/rules.md, step 10; devices/semaphore/partial_bench_test.py): a partial-root package of
// the format version whose panel and game have device adapters for the bench console's device type, `semaphore`, and
// whose sensor has none, so a device assigned it stops with Error::Setup.
const project = fileURLToPath(new URL("../../games/partial-bench/tsconfig.json", import.meta.url));

test("partial-bench builds as a partial-root package of the format version with console device adapters for the panel and the game", async () => {
  const dir = await mkdtemp(join(tmpdir(), "tet-partial-bench-"));
  try {
    const result = await buildGame(project, dir);
    assert.deepEqual(result.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)), []);
    assert.deepEqual(result.files.map(file => basename(file)).sort(), ["adapter-game-semaphore.js",
      "adapter-panel-semaphore.js", "adapter-sensor-generic.js", "class-1.js", "class-2.js", "class-3.js",
      "package.bin"]);

    // Header: 'G', the format version, name, revision, the pause byte, partial root.
    const bytes = Buffer.from(await readFile(join(dir, "package.bin")));
    const name = "partial-bench";
    assert.equal(bytes[0], 0x47);
    assert.equal(bytes.readUInt16LE(1), formatVersion);
    assert.equal(bytes.subarray(5, 5 + name.length).toString(), name);
    const header = 1 + 2 + 2 + name.length + 4;
    assert.deepEqual([...bytes.subarray(header, header + 2)], [0, 0]);

    // Classes in name order: panel 1, sensor 2, game 3. A tap contributes to the LVar and sends its request; the
    // game's rule counts it and pushes a timeline event; the panel's reaction counts the timeline event.
    const panel = await readFile(join(dir, "class-1.js"), "utf8");
    const game = await readFile(join(dir, "class-3.js"), "utf8");
    assert.match(panel, /n\.add\(3, 1\);\n\s*n\.contribute\(0, 0, 1\);\n\s*n\.request\(1, \[n\.read\(3\)\]\);/);
    assert.match(panel, /api\.on\(4, 1\);/);
    assert.match(game, /api\.rule\(1, 1\);/);
    assert.match(game, /n\.add\(0, 1\);\n\s*n\.pushTimelineEvent\(1, \[n\.capture\(1, 0\)\]\);/);

    // The console's two inputs, and JSON output that the bench script reads.
    const adapter = await readFile(join(dir, "adapter-panel-semaphore.js"), "utf8");
    assert.match(adapter, /tap: function/);
    assert.match(adapter, /light: function/);
    assert.match(adapter, /JSON\.stringify/);
  } finally { await rm(dir, { recursive: true, force: true }); }
});
