import { test } from "node:test";
import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { readFileSync, existsSync } from "node:fs";
import ts from "typescript";
const source = await readFile(
  new URL("../src/editor-files.ts", import.meta.url),
  "utf8",
);
const js = ts.transpileModule(source, {
  compilerOptions: {
    target: ts.ScriptTarget.ES2022,
    module: ts.ModuleKind.ES2022,
  },
}).outputText;
const { projectLibs } = await import(
  "data:text/javascript;base64," + Buffer.from(js).toString("base64")
);

// A folder project: the open game.ts imports its other files by their `.js` names, as `tet build` reads them.
const files = {
  "game.ts": `import { view } from "./router-view.js";
import { twice } from "./lib/maths.js";
export const shown: number = twice(view);
`,
  "router-view.ts": "export const view = 21;\n",
  "lib/maths.ts": "export const twice = (n: number) => 2 * n;\n",
  "scenario.json": "{}",
};

/**
 * The diagnostics of `file:///project/game.ts` as the editor's TypeScript worker finds them: it knows the open files
 * (here game.ts alone) and its extra libraries, with Studio's compiler options (workbench.ts).
 */
function diagnostics(libs) {
  const known = new Map([
    ["file:///project/game.ts", files["game.ts"]],
    ...libs.map((lib) => [lib.filePath, lib.content]),
  ]);
  const text = (name) =>
    known.get(name) ?? (existsSync(name) ? readFileSync(name, "utf8") : undefined);
  const service = ts.createLanguageService({
    getCompilationSettings: () => ({
      target: ts.ScriptTarget.ESNext,
      module: ts.ModuleKind.ESNext,
      moduleResolution: ts.ModuleResolutionKind.Node10,
      strict: true,
      allowNonTsExtensions: true,
    }),
    getScriptFileNames: () => [...known.keys()],
    getScriptVersion: () => "1",
    getScriptSnapshot: (name) => {
      const value = text(name);
      return value === undefined ? undefined : ts.ScriptSnapshot.fromString(value);
    },
    getCurrentDirectory: () => "",
    getDefaultLibFileName: (options) => ts.getDefaultLibFilePath(options),
    fileExists: (name) => text(name) !== undefined,
    readFile: text,
  });
  return [
    ...service.getSyntacticDiagnostics("file:///project/game.ts"),
    ...service.getSemanticDiagnostics("file:///project/game.ts"),
  ].map((d) => ts.flattenDiagnosticMessageText(d.messageText, "\n"));
}

test("the editor's TypeScript resolves a folder project's relative imports of files nobody opened", () => {
  const libs = projectLibs(files);
  assert.deepEqual(
    libs.map((lib) => lib.filePath),
    [
      "file:///project/game.ts",
      "file:///project/router-view.ts",
      "file:///project/lib/maths.ts",
    ],
  );
  assert.deepEqual(diagnostics(libs), []);
  // Without them, each import is unresolved: what the editor underlined.
  assert.equal(
    diagnostics([]).filter((m) => /Cannot find module/.test(m)).length,
    2,
  );
});
