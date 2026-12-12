import assert from "node:assert/strict";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { test } from "node:test";
import { buildGame } from "../analysis/game-build.js";

test("SMT guard elision changes executable runtime JS; unknown keeps the guard", async () => {
  const output = await mkdtemp(join(tmpdir(), "tet-runtime-proof-"));
  const project = fileURLToPath(new URL("../../games/scoped-setup/tsconfig.json", import.meta.url));
  try {
    const proven = await buildGame(project, join(output, "proven"), { resourceLimit: 10_000_000 });
    const unknown = await buildGame(project, join(output, "unknown"), { resourceLimit: 0 });
    assert.equal(proven.verification?.find(p => p.operation === "storm")?.predicateElided, true);
    assert.equal(unknown.verification?.find(p => p.operation === "storm")?.predicateElided, false);
    const optimized = await readFile(join(output, "proven", "class-2.js"), "utf8");
    const conservative = await readFile(join(output, "unknown", "class-2.js"), "utf8");
    assert.doesNotMatch(optimized, /return n\.read\(\d+\) >= 0/);
    assert.match(conservative, /return n\.read\(\d+\) >= 0/);
  } finally {
    await rm(output, { recursive: true, force: true });
  }
});
