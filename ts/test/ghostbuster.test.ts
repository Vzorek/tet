import assert from "node:assert/strict";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildGame } from "../analysis/game-build.js";

const project = fileURLToPath(new URL("../../games/ghostbuster/tsconfig.json", import.meta.url));

test("GhostBuster builds for a full root; its rules are the original's and none touches a ghost but its own button", async () => {
  const out = await mkdtemp(join(tmpdir(), "tet-ghostbuster-"));
  try {
    const result = await buildGame(project, out, { resourceLimit: 10_000_000 });
    const errors = result.diagnostics.filter(d => d.category === ts.DiagnosticCategory.Error);
    assert.deepEqual(errors.map(d => ts.flattenDiagnosticMessageText(d.messageText, "\n")), []);
    assert.deepEqual(result.files.map(file => basename(file)).sort(), [
      "adapter-artefact-generic.js", "adapter-charger-generic.js", "adapter-game-generic.js",
      "adapter-ghost-generic.js", "adapter-pack-generic.js", "adapter-portal-generic.js", "class-1.js", "class-2.js",
      "class-3.js", "class-4.js", "class-5.js", "class-6.js", "package.bin",
    ]);

    // Its callbacks are all it reports.
    assert.deepEqual(result.diagnostics.map(d => d.code), [1019, 1019, 1019]);

    // Package header: 'G', u16 format version, str16 name, u32 revision, u8 pause, u8 root, ...
    const bytes = Buffer.from(await readFile(join(out, "package.bin")));
    const name = bytes.readUInt16LE(3);
    assert.equal(bytes[1 + 2 + 2 + name + 4 + 1], 1, "needs a full root");

    // Classes in name order: artefact, charger, ghost, pack, portal, then the game. The ghost's only
    // rules read its own button: the beam repels ghosts in the players' rules, not in the devices'.
    assert.deepEqual(result.verification!.map(entry => entry.operation).filter(name => !/^(every\(|param |on param )/.test(name)), [
      "empty", "faster", "harder", "slower", "softer", "next", "wrap",
    ]);
    const ghost = result.verification!.filter(entry => entry.deviceClass === "ghost").map(entry => entry.operation);
    assert.equal(ghost.length, 2);
    for (const rule of ghost) assert.match(rule, /^every\(1 s, all\(ghost\.physical\.button/);
    for (const entry of result.verification!) {
      assert.notEqual(entry.invariantPreservation.status, "disproven", entry.operation);
      if (!entry.operation.includes("run(")) assert.equal(entry.invariantPreservation.status, "proven", entry.operation);
    }
  } finally {
    await rm(out, { recursive: true, force: true });
  }
});
