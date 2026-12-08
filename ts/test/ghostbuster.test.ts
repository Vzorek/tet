import assert from "node:assert/strict";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildNativeGame } from "../analysis/native-game.js";

const project = fileURLToPath(new URL("../../native/ghostbuster/tsconfig.json", import.meta.url));

test("GhostBuster builds for a full root; its rules are the original's and none touches a ghost but its own button", async () => {
  const out = await mkdtemp(join(tmpdir(), "tet-ghostbuster-"));
  try {
    const result = await buildNativeGame(project, out, { backend: "runtime", timeoutMs: 5000 });
    const errors = result.diagnostics.filter(d => d.category === ts.DiagnosticCategory.Error);
    assert.deepEqual(errors.map(d => ts.flattenDiagnosticMessageText(d.messageText, "\n")), []);
    assert.deepEqual(result.files.map(file => basename(file)).sort(), [
      "adapter-artefact-generic.js", "adapter-charger-generic.js", "adapter-ghost-generic.js",
      "adapter-organizer-generic.js", "adapter-pack-generic.js", "adapter-portal-generic.js", "class-1.js", "class-2.js",
      "class-3.js", "class-4.js", "class-5.js", "class-6.js", "package.bin",
    ]);

    // Package header: 'G', str16 name, u32 revision, u8 pause, u8 root, ...
    const bytes = Buffer.from(await readFile(join(out, "package.bin")));
    const name = bytes.readUInt16LE(1);
    assert.equal(bytes[1 + 2 + name + 4 + 1], 1, "needs a full root");

    // Classes in name order: artefact, charger, ghost, organizer (the root's, empty), pack, portal. The ghost's only
    // rules read its own button: the beam repels ghosts in the players' rules, not in the devices'.
    assert.deepEqual(result.verification!.map(entry => entry.operation), [
      "absorb", "empty", "fade", "faster", "harder", "haunt", "slower", "softer",
      "press", "release",
      "calm", "rage",
      "drain", "fire", "haunt", "recharge", "release", "spent",
      "attack", "blast", "boost", "cool", "next", "wrap",
    ]);
    for (const entry of result.verification!)
      assert.equal(entry.invariantPreservation.status, "proven", entry.operation);
  } finally {
    await rm(out, { recursive: true, force: true });
  }
});
