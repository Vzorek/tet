import assert from "node:assert/strict";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildNativeGame } from "../analysis/native-game.js";

const project = fileURLToPath(new URL("../../native/routing-game/tsconfig.json", import.meta.url));
const colours = ["Blue", "Gray", "Green", "Orange", "Pink", "Purple", "Red", "Yellow"];

test("the routing game builds for a full root and the analyzer reports its unstable guards", async () => {
  const out = await mkdtemp(join(tmpdir(), "tet-routing-"));
  try {
    // A generous solver budget makes every result decisive; the build's 100 ms default leaves `finish` unknown.
    const result = await buildNativeGame(project, out, { backend: "runtime", timeoutMs: 5000 });
    const errors = result.diagnostics.filter(d => d.category === ts.DiagnosticCategory.Error);
    assert.deepEqual(errors.map(d => ts.flattenDiagnosticMessageText(d.messageText, "\n")), []);
    assert.deepEqual(result.files.map(file => basename(file)).sort(),
      ["adapter-router-generic.js", "class-1.js", "package.bin"]);

    // Package v4 header: 'G' 4, str16 name, u32 revision, u8 paused, u8 root, u8 abi, u32 hash, u16 key count.
    const bytes = Buffer.from(await readFile(join(out, "package.bin")));
    const name = bytes.readUInt16LE(2);
    assert.equal(bytes[2 + 2 + name + 4 + 1], 1, "needs a full root");
    // Router letter, links, process duration and its recipe of eight colours in and out.
    assert.equal(bytes.readUInt16LE(2 + 2 + name + 4 + 3 + 4), 19);

    const verification = new Map(result.verification!.map(entry => [entry.operation, entry]));
    assert.equal(verification.size, 2 * colours.length + 3);

    for (const entry of verification.values()) {
      // Replay, reconciliation included, keeps every declared bound.
      assert.equal(entry.invariantPreservation.status, "proven", entry.operation);
    }

    // The crash report's guard is a tautology and is elided; its counter can still overflow its bound.
    const crash = verification.get("crash")!;
    assert.equal(crash.predicateElided, true);
    assert.equal(crash.commutativity.status, "proven");

    for (const colour of colours) {
      // An unload's guard reads only immutable info, so it is monotonic; only the bounded storage add can fail.
      const unload = verification.get(`unload${colour}`)!;
      assert.equal(unload.predicateMonotonicity.status, "proven");
      assert.equal(unload.preconditionStability.status, "disproven");

      // A load can lose its stock to an event ordered before it: the reconciliation clamps the debit.
      assert.equal(verification.get(`load${colour}`)!.preconditionStability.status, "disproven");
    }

    // A process start can lose its inputs to a reordered load; a finish depends on the start.
    assert.equal(verification.get("start")!.preconditionStability.status, "disproven");
    assert.equal(verification.get("finish")!.preconditionStability.status, "disproven");

    const warnings = result.diagnostics.filter(d => d.category === ts.DiagnosticCategory.Warning);
    assert.equal(warnings.filter(d => d.code === 1001).length, verification.size);
  } finally {
    await rm(out, { recursive: true, force: true });
  }
});
