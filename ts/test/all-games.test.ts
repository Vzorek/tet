import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { mkdtemp, readdir, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, relative } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildGame } from "../analysis/game-build.js";
import type { BuildOptions } from "../analysis/game-compiler.js";

const tet = fileURLToPath(new URL("../../../", import.meta.url));
const games = join(tet, "ts/games");

async function projects(dir: string): Promise<string[]> {
  const found: string[] = [];
  for (const entry of await readdir(dir, { withFileTypes: true })) {
    if (entry.isDirectory()) found.push(...await projects(join(dir, entry.name)));
    else if (entry.name === "tsconfig.json") found.push(join(dir, entry.name));
  }
  return found;
}

// Every game under ts/games, plus a device adapter and a pausable package, builds to the bytes and the diagnostics
// (category, code, position and message) recorded in test/fixtures/game-build-hashes.txt (tet/docs/game-build.md#tests).
// A deliberate output change rewrites the list: run this test with TET_UPDATE_BUILD_HASHES=1 and commit the list with
// the change that explains it.
test("every game builds to its recorded bytes", async () => {
  const builds: { name: string; project: string; options: BuildOptions }[] = (await projects(games)).sort()
    .map(project => ({ name: relative(games, project).replace(/\/?tsconfig\.json$/, "") || "economy", project, options: {} }));
  builds.push({ name: "combat+adapter", project: join(games, "partitioned-combat/tsconfig.json"), options: { package: {
    name: "combat", revision: 1,
    adapters: [{ className: "game", deviceType: "generic", path: join(tet, "test/fixtures/bayou-render.js") }],
  } } });
  builds.push({ name: "schedule-pausable", project: join(games, "schedule/tsconfig.json"),
    options: { package: { name: "schedule", revision: 1, allowPause: true, pausedEvents: "discard" } } });
  const out = await mkdtemp(join(tmpdir(), "tet-all-games-"));
  try {
    const lines: string[] = [];
    for (const build of builds) {
      const result = await buildGame(build.project, join(out, build.name), build.options);
      assert.ok(result.files.length, `${build.name} builds`);
      // Z3 does not give the same counterexample, or finish its checks in the same order, from run to run; on the stress
      // games its precondition-stability checks time out or not with the machine's load, so their results are not pinned.
      const unstable = (item: ts.Diagnostic) => build.name.startsWith("stress-games/") && (item.code === 1001 || item.code === 1003) &&
        / -> \S+: (A concurrent operation can invalidate|Precondition stability is unverified)/.test(String(item.messageText)) ||
        /^Not checked: whether the classes with JS callbacks load/.test(String(item.messageText)); // Studio's engine is not built.
      lines.push(...result.diagnostics.filter(item => !unstable(item)).map(item => {
        const where = item.file && item.start !== undefined ? item.file.getLineAndCharacterOfPosition(item.start) : undefined;
        const at = item.file && where ? `${relative(tet, item.file.fileName)}:${where.line + 1}:${where.character + 1}` : "package";
        const message = ts.flattenDiagnosticMessageText(item.messageText, " ").replace(/\n/g, " ")
          .replace(/Counterexample: \{.*\}$/, "Counterexample: (not pinned)");
        return `${build.name} ${ts.DiagnosticCategory[item.category].toLowerCase()} ${item.source ?? "TS"}${item.code} ${at} ${message}`;
      }).sort());
      for (const file of result.files) {
        lines.push(`${build.name}/${relative(join(out, build.name), file)} ${createHash("sha256").update(await readFile(file)).digest("hex")}`);
      }
    }
    const fixture = join(tet, "test/fixtures/game-build-hashes.txt");
    if (process.env.TET_UPDATE_BUILD_HASHES) await writeFile(fixture, lines.join("\n") + "\n");
    assert.deepEqual(lines, (await readFile(fixture, "utf8")).trim().split("\n"));
  } finally {
    await rm(out, { recursive: true, force: true });
  }
});
