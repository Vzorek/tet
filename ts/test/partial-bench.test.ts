import assert from "node:assert/strict";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { buildNativeGame } from "../analysis/native-game.js";
import { formatDiagnostic } from "../analysis/project.js";

// The board run's game (tet/docs/partial-root-games.md, step 10; tet/firmware/partial_bench_test.py): a partial-root package of
// execution ABI 2 whose panel and referee have device adapters for the bench console's device type, `c3-console`, and
// whose sensor has none, so a device assigned it stops with Error::Setup.
const project = fileURLToPath(new URL("../../native/partial-bench/tsconfig.json", import.meta.url));

test("partial-bench builds as a partial-root ABI 2 package with console device adapters for the panel and the referee", async () => {
  const dir = await mkdtemp(join(tmpdir(), "tet-partial-bench-"));
  try {
    const result = await buildNativeGame(project, dir, { backend: "runtime" });
    assert.deepEqual(result.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)), []);
    assert.deepEqual(result.files.map(file => basename(file)).sort(), ["adapter-panel-c3-console.js",
      "adapter-referee-c3-console.js", "adapter-sensor-generic.js", "class-1.js", "class-2.js", "class-3.js",
      "package.bin"]);

    // Header: 'G', v4, name, revision, not pausable, partial root, ABI 2.
    const bytes = Buffer.from(await readFile(join(dir, "package.bin")));
    const name = "partial-bench";
    assert.deepEqual([...bytes.subarray(0, 2)], [0x47, 4]);
    assert.equal(bytes.subarray(4, 4 + name.length).toString(), name);
    const header = 2 + 2 + name.length + 4;
    assert.deepEqual([...bytes.subarray(header, header + 3)], [0, 0, 2]);

    // Classes in name order: panel 1, referee 2, sensor 3. A tap contributes to the LVar and sends its request; the
    // referee's rule counts it and pushes a timeline event; the panel's reaction counts the timeline event.
    const panel = await readFile(join(dir, "class-1.js"), "utf8");
    const referee = await readFile(join(dir, "class-2.js"), "utf8");
    assert.match(panel, /n\.add\(3, 1\);\n\s*n\.contribute\(0, 0, 1\);\n\s*n\.request\(1, \[n\.read\(3\)\]\);/);
    assert.match(panel, /api\.on\(4, 1\);/);
    assert.match(referee, /api\.rule\(1, 1\);/);
    assert.match(referee, /n\.add\(0, 1\);\n\s*n\.pushTimelineEvent\(1, \[n\.capture\(1, 0\)\]\);/);

    // The console's two inputs, and JSON output that the bench script reads.
    const adapter = await readFile(join(dir, "adapter-panel-c3-console.js"), "utf8");
    assert.match(adapter, /"tap"/);
    assert.match(adapter, /"light"/);
    assert.match(adapter, /JSON\.stringify/);
  } finally { await rm(dir, { recursive: true, force: true }); }
});
