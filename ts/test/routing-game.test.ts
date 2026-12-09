import assert from "node:assert/strict";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildGame } from "../analysis/game-build.js";

const project = fileURLToPath(new URL("../../games/routing-game/tsconfig.json", import.meta.url));

test("the routing game builds for a full root in the default mode, with truck guests and a shared win", async () => {
  const out = await mkdtemp(join(tmpdir(), "tet-routing-"));
  try {
    // A generous solver budget makes every router result decisive.
    const result = await buildGame(project, out, { timeoutMs: 5000 });
    const errors = result.diagnostics.filter(d => d.category === ts.DiagnosticCategory.Error);
    assert.deepEqual(errors.map(d => ts.flattenDiagnosticMessageText(d.messageText, "\n")), []);
    assert.deepEqual(result.files.map(file => basename(file)).sort(), ["adapter-organizer-generic.js",
      "adapter-router-generic.js", "adapter-truck-generic.js", "class-1.js", "class-2.js", "class-3.js", "package.bin"]);

    // Package header: 'G', str16 name, u32 revision, u8 pause, u8 root, u8 abi, u32 hash, u16 key count.
    const bytes = Buffer.from(await readFile(join(out, "package.bin")));
    const name = bytes.readUInt16LE(1);
    assert.equal(bytes[1 + 2 + name + 4 + 1], 1, "needs a full root");
    assert.equal(bytes[1 + 2 + name + 4 + 2], 2, "played in LocalPlay: the default mode");
    // A router's letter, links, duration, four colours and their amounts, storage capacity and the duty; a truck's
    // colour. The truck capacity is the declared max of a truck's load, not a key.
    assert.equal(bytes.readUInt16LE(1 + 2 + name + 4 + 3 + 4), 14);

    // Each router is the only writer of its state in the default mode: replay keeps every declared bound, and nothing
    // reorders a router's records, so stability is not asked.
    const verification = new Map(result.verification!.map(entry => [entry.operation, entry]));
    for (const operation of ["start", "finish", "dock", "win", "hear"]) {
      assert.equal(verification.get(operation)!.invariantPreservation.status, "proven", operation);
    }

    // The generated guards: `finish` is due at `start`'s recorded game time plus the setup's duration, and a hop tests
    // the bit of the truck's last router in the host's links; a load adds the stock up to the load's declared max, and
    // `took` is the load capped the same way, less the load before.
    const router = await readFile(join(out, "class-2.js"), "utf8");
    assert.match(router, /n\.set\(\d+, n\.eventTime\(\)\); n\.add\(\d+, n\.read\(\d+\)\);/);
    const truck = await readFile(join(out, "class-3.js"), "utf8");
    assert.match(truck, />>> n\.read\(\d+, 2, 0\)\) & 1\) === 1/);
    assert.match(truck, /n\.set\((\d+), n\.read\((\d+)\)\);\s*n\.addClamped\(\1, n\.capture\((\d+), 0\)\);\s*n\.subtract\(\1, n\.read\(\2\)\);\s*n\.addClamped\(\2, n\.capture\(\3, 0\)\);/);

    // A truck's events are final on its card; the verifier leaves them unverified (GAME1003).
    for (const operation of ["first", "hop", "stay", "crash", "unload1", "unload2", "unload3", "load", "settle"]) {
      assert.equal(verification.get(operation)!.preconditionStability.status, "unknown", operation);
    }
  } finally {
    await rm(out, { recursive: true, force: true });
  }
});
