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
      "adapter-router-generic.js", "adapter-truck-generic.js", "class-1.js", "class-2.js", "class-3.js", "invariants.js",
      "package.bin"]);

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
    for (const operation of ["start", "finish", "win", "hear"]) {
      assert.equal(verification.get(operation)!.invariantPreservation.status, "proven", operation);
    }

    // The generated guards: `finish` is due at `start`'s recorded game time plus the setup's duration, and a hop tests
    // the bit of the truck's last router in the host's links.
    const router = await readFile(join(out, "class-2.js"), "utf8");
    assert.match(router, /n\.set\(\d+, n\.eventTime\(\)\); n\.add\(\d+, n\.read\(\d+\)\);/);
    const truck = await readFile(join(out, "class-3.js"), "utf8");
    assert.match(truck, />>> n\.read\(\d+, 2, 0\)\) & 1\) === 1/);
    // The truck's visit is its onEnter: thirteen, one per arrival and cargo, whose guards exclude each other. Each
    // cargo leg moves as much as fits, at most its data word: unloads from the truck's load, the load into it.
    assert.equal(truck.match(/api\.encounter\(\d+, 1, \d+\);/g)?.length, 13);
    assert.deepEqual(truck.match(/api\.leg\(.*\);/g), ["api.leg(1, 1, 2, 0, 0, 1, 1);", "api.leg(2, 1, 2, 0, 1, 1, 1);",
      "api.leg(3, 1, 2, 0, 1, 1, 1);", "api.leg(4, 1, 2, 0, 1, 1, 1);"]);
    assert.match(truck, /n\.start\(1, n\.capture\(1, 0\), \[1000\]\);/);
    // A number field's is and isNot: the colour against the router's.
    assert.match(truck, /n\.read\(0\) === n\.capture\(\d+, 0\)/);
    assert.match(truck, /n\.read\(0\) !== n\.capture\(\d+, 0\)/);

    // Only the truck, a guest, reads a router's neighborhood fields: the build advertises none of them, so the router
    // builds them as local (scope word 1).
    const scopes = [...router.matchAll(/api\.field\(\[(\d+),(?:[^,\]]*,){8}(\d+),\d+,\d+\]\)/g)].map(match => Number(match[2]));
    assert.equal(scopes.length, 21);
    assert.ok(!scopes.includes(2), "no router field is advertised");

    // A truck's visits are final on its card; the verifier leaves them unverified (GAME1003).
    for (const operation of ["crash", "first", "firstLoad", "hop", "hopLoad", "hopUnload1", "stay", "stayLoad"]) {
      assert.equal(verification.get(operation)!.preconditionStability.status, "unknown", operation);
    }
  } finally {
    await rm(out, { recursive: true, force: true });
  }
});
