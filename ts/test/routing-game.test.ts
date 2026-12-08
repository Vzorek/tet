import assert from "node:assert/strict";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildNativeGame } from "../analysis/native-game.js";

const project = fileURLToPath(new URL("../../native/routing-game/tsconfig.json", import.meta.url));

test("the routing game builds for a full root with truck guests, and the analyzer reports the routers' unstable guards", async () => {
  const out = await mkdtemp(join(tmpdir(), "tet-routing-"));
  try {
    // A generous solver budget makes every router result decisive.
    const result = await buildNativeGame(project, out, { backend: "runtime", timeoutMs: 5000 });
    const errors = result.diagnostics.filter(d => d.category === ts.DiagnosticCategory.Error);
    assert.deepEqual(errors.map(d => ts.flattenDiagnosticMessageText(d.messageText, "\n")), []);
    assert.deepEqual(result.files.map(file => basename(file)).sort(),
      ["adapter-router-generic.js", "adapter-truck-generic.js", "class-1.js", "class-2.js", "package.bin"]);

    // Package header: 'G', str16 name, u32 revision, u8 pause, u8 root, u8 abi, u32 hash, u16 key count.
    const bytes = Buffer.from(await readFile(join(out, "package.bin")));
    const name = bytes.readUInt16LE(1);
    assert.equal(bytes[1 + 2 + name + 4 + 1], 1, "needs a full root");
    // A router's letter, two links, duration, three colours and their amounts; a truck's colour.
    assert.equal(bytes.readUInt16LE(1 + 2 + name + 4 + 3 + 4), 11);

    const verification = new Map(result.verification!.map(entry => [entry.operation, entry]));
    for (const operation of ["start", "finish", "dock"]) {
      // Replay keeps every declared bound; a reordered event can take a start's inputs, a finish depends on its
      // start, and the onLeave's output can be taken first.
      const entry = verification.get(operation)!;
      assert.equal(entry.invariantPreservation.status, "proven", operation);
      assert.equal(entry.preconditionStability.status, "disproven", operation);
    }

    // A truck's events are final on its card; the verifier leaves them unverified (GAME1003).
    for (const operation of ["first", "hop1", "hop2", "crash", "unload1", "unload2", "load"]) {
      assert.equal(verification.get(operation)!.preconditionStability.status, "unknown", operation);
    }
  } finally {
    await rm(out, { recursive: true, force: true });
  }
});
