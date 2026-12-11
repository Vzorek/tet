import assert from "node:assert/strict";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { runInNewContext } from "node:vm";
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
      "adapter-artefact-generic.js", "adapter-charger-generic.js", "adapter-ghost-generic.js",
      "adapter-organizer-generic.js", "adapter-pack-generic.js", "adapter-portal-generic.js", "class-1.js", "class-2.js",
      "class-3.js", "class-4.js", "class-5.js", "class-6.js", "invariants.js", "package.bin",
    ]);

    // The players' goal, every artefact above 90 % at once, is the one game invariant: it holds while the lowest
    // charge is 9,000, and breaks, the goal reached, at 9,001.
    const bundle = await readFile(join(out, "invariants.js"), "utf8");
    const { names, check } = runInNewContext(bundle) as {
      names: string[]; check: (game: unknown, start: (type: number, index: number) => number) => unknown;
    };
    const failed = (lowest: number) => {
      const artefact = [lowest, 9_500].map((charge, i) => ({ id: i + 1, state: { charge, goal: 9_000, chargeRate: 1, drainRate: 2 } }));
      const game = { artefact, charger: [], ghost: [], organizer: [], pack: [], portal: [] };
      const out = JSON.parse(JSON.stringify(check(game, () => 0))) as [number, boolean, ...number[]][];
      return out.map(([index]) => names[index]);
    };
    assert.deepEqual(failed(9_000), []);
    assert.deepEqual(failed(9_001), ["goal still open"]);

    // Package header: 'G', str16 name, u32 revision, u8 pause, u8 root, ...
    const bytes = Buffer.from(await readFile(join(out, "package.bin")));
    const name = bytes.readUInt16LE(1);
    assert.equal(bytes[1 + 2 + name + 4 + 1], 1, "needs a full root");

    // Classes in name order: artefact, charger, ghost, organizer (the root's, empty), pack, portal. The ghost's only
    // rules read its own button: the beam repels ghosts in the players' rules, not in the devices'.
    assert.deepEqual(result.verification!.map(entry => entry.operation).filter(name => !name.startsWith("every(")), [
      "empty", "faster", "harder", "slower", "softer", "next", "wrap",
    ]);
    const ghost = result.verification!.filter(entry => entry.deviceClass === "ghost").map(entry => entry.operation);
    assert.equal(ghost.length, 2);
    for (const rule of ghost) assert.match(rule, /^every\(1 s, all\(ghost\.physical\.button/);
    for (const entry of result.verification!)
      assert.equal(entry.invariantPreservation.status, "proven", entry.operation);
  } finally {
    await rm(out, { recursive: true, force: true });
  }
});
