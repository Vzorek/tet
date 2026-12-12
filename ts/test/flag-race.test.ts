import assert from "node:assert/strict";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { buildGame } from "../analysis/game-build.js";
import { formatDiagnostic } from "../analysis/project.js";

// The example of docs/rules.md (step 9; test/flag_race_schwi_tests.cpp plays it): a partial-root package of
// execution ABI 2 whose referee is the root class, with `generic` device adapters for host tests, `semaphore`
// device adapters for the bench, and `logic2` and `robodeck` ones for the player.
const project = fileURLToPath(new URL("../../games/flag-race/tsconfig.json", import.meta.url));

test("flag-race builds as a partial-root ABI 2 package: a claim request, a root event, and reactions to both timeline events", async () => {
  const dir = await mkdtemp(join(tmpdir(), "tet-flag-race-"));
  try {
    const result = await buildGame(project, dir);
    // Compare messages, never the diagnostics themselves.
    assert.deepEqual(result.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)), []);
    assert.deepEqual(result.files.map(file => basename(file)).sort(), ["adapter-player-generic.js",
      "adapter-player-logic2.js", "adapter-player-robodeck.js", "adapter-player-semaphore.js", "adapter-referee-generic.js", "adapter-referee-semaphore.js", "class-1.js",
      "class-2.js", "package.bin"]);

    // Header: 'G', name, revision, not pausable, partial root, ABI 2.
    const bytes = Buffer.from(await readFile(join(dir, "package.bin")));
    const name = "flag-race";
    assert.equal(bytes[0], 0x47);
    assert.equal(bytes.subarray(3, 3 + name.length).toString(), name);
    const header = 1 + 2 + name.length + 4;
    assert.deepEqual([...bytes.subarray(header, header + 3)], [0, 0, 2]);

    // Classes in name order: player 1, referee 2; timeline events bonus 1, won 2. The player's claim reads its team's
    // points as a threshold and sends the request; a score records what it heard of the carriers and adds a point.
    const player = await readFile(join(dir, "class-1.js"), "utf8");
    const referee = await readFile(join(dir, "class-2.js"), "utf8");
    assert.match(player, /if \(phase === 0\) return n\.lvar\(0, n\.read\(0\)\) >= 10;\n\s*n\.request\(1, \[n\.read\(0\)\]\);/);
    assert.match(player, /api\.observe\(3, 1, 0, 4294967295, 3, 65539, 0, 2\);/);
    assert.match(player, /n\.contribute\(0, n\.read\(0\), 1\);/);
    assert.match(player, /api\.on\(4, 2\);/);
    assert.match(player, /api\.on\(5, 1\);/);

    // The claim rule: first to arrive while open with 10 points wins, once. The organizer's award is a root event that
    // contributes to the LVar and pushes a timeline event the award's number.
    assert.match(referee, /api\.rule\(2, 1\);/);
    assert.match(referee, /return n\.read\(1\) >= 1 && n\.lvar\(0, n\.capture\(1, 0\)\) >= 10;\n\s*n\.set\(1, 0\);\n\s*n\.pushTimelineEvent\(2, \[n\.capture\(1, 0\)\]\);/);
    assert.match(referee, /n\.add\(0, 1\);\n\s*n\.contribute\(0, n\.capture\(1, 0\), 5\);\n\s*n\.pushTimelineEvent\(1, \[n\.read\(0\), n\.capture\(1, 0\)\]\);/);

    // The console's two inputs on both classes, with JSON output for bench scripts.
    for (const adapter of ["adapter-player-semaphore.js", "adapter-referee-semaphore.js"]) {
      const code = await readFile(join(dir, adapter), "utf8");
      assert.match(code, /tap: function/);
      assert.match(code, /light: function/);
      assert.match(code, /JSON\.stringify/);
    }

    // The Logic board's two middle buttons, and a colour for each of its strips.
    const logic = await readFile(join(dir, "adapter-player-logic2.js"), "utf8");
    assert.match(logic, /left_enter: function/);
    assert.match(logic, /right_enter: function/);
    assert.match(logic, /y \* 10 \+ x/);
    assert.match(logic, /JSON\.stringify\(\{ status: statusLeds\.join\(""\), display: displayLeds\.join\(""\) \}\)/);

    // The RoboDeck's BOOT and the D-pad's up, and its panel as a palette and runs of pixels.
    const deck = await readFile(join(dir, "adapter-player-robodeck.js"), "utf8");
    assert.match(deck, /boot: function/);
    assert.match(deck, /up: function/);
    assert.match(deck, /JSON\.stringify\(\{ palette: palette\.join\(""\), pixels: pixels \}\)/);
  } finally { await rm(dir, { recursive: true, force: true }); }
});
