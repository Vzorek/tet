import assert from "node:assert/strict";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import type ts from "typescript";
import { buildGame } from "../analysis/game-build.js";
import { formatDiagnostic } from "../analysis/project.js";

const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));

async function project<T>(source: string, build: (project: string, output: string) => Promise<T>): Promise<T> {
  const directory = await mkdtemp(join(tmpdir(), "tet-review-proof-"));
  try {
    await writeFile(join(directory, "package.json"), '{"type":"module"}');
    await writeFile(join(directory, "tsconfig.json"), JSON.stringify({
      compilerOptions: { strict: true, target: "ES2022", module: "NodeNext", skipLibCheck: true, typeRoots: [fileURLToPath(new URL("../../node_modules/@types", import.meta.url))] },
      files: ["game.ts"],
    }));
    await writeFile(join(directory, "game.ts"), source);
    return await build(directory, join(directory, "generated"));
  } finally {
    await rm(directory, { recursive: true, force: true });
  }
}

function diagnostics(result: { diagnostics: readonly ts.Diagnostic[] }): string {
  return result.diagnostics.map(item => formatDiagnostic(item)).join("");
}

test("the build requires the actual framework game factory", async () => {
  const result = await project(`
import * as authoring from ${JSON.stringify(authoring)};
declare function opaqueFactory(): typeof authoring;
const counterfeit = opaqueFactory();
export default counterfeit.definePackage({ classes: [] });
`, buildGame);
  assert.match(diagnostics(result), /error GAME1003/);
  assert.deepEqual(result.files, []);
});
