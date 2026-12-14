import { test } from "node:test";
import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import ts from "typescript";
const source = await readFile(
  new URL("../src/diagnostics.ts", import.meta.url),
  "utf8",
);
const js = ts.transpileModule(source, {
  compilerOptions: {
    target: ts.ScriptTarget.ES2022,
    module: ts.ModuleKind.ES2022,
  },
}).outputText;
const { normalizeDiagnostic, runtimeProblems } = await import(
  "data:text/javascript;base64," + Buffer.from(js).toString("base64")
);
test("compiler diagnostics normalize both source formats and preserve chained explanations", () => {
  const d = normalizeDiagnostic({
    fileName: "file:///project/lib/game.ts",
    line: 9,
    column: 4,
    category: 1,
    code: 123,
    messageText: { messageText: "Outer", next: [{ messageText: "Inner" }] },
  });
  assert.deepEqual(d, {
    file: "lib/game.ts",
    line: 9,
    column: 4,
    length: 1,
    severity: "error",
    code: "123",
    message: "Outer\nInner",
  });
  assert.equal(
    normalizeDiagnostic({ file: "/game.ts", category: "warning" }).file,
    "game.ts",
  );
  assert.equal(normalizeDiagnostic({ line: NaN, column: -2 }).line, 1);
});
test("a compiler diagnostic keeps the places it relates to, each normalized as one, and the link to its docs", () => {
  const d = normalizeDiagnostic({
    file: "/game.ts", line: 4, column: 3, category: "error", code: "GAME1003", message: "Bad amount",
    related: [{ file: "/game.ts", line: 7, column: 1, category: "information", code: "GAME1003", message: "Called from here." }],
  });
  assert.equal(normalizeDiagnostic({ code: "GAME1003", docs: "https://github.com/Vzorek/tet/blob/main/docs/errors.md#game1003" }).docs,
    "https://github.com/Vzorek/tet/blob/main/docs/errors.md#game1003");
  assert.equal(normalizeDiagnostic({ code: "GAME1003", docs: "javascript:alert(1)" }).docs, undefined);
  assert.deepEqual(d.related, [{
    file: "game.ts", line: 7, column: 1, length: 1, severity: "info", code: "GAME1003", message: "Called from here.",
  }]);
});
test("runtime problem list preserves device identity without inventing source locations", () => {
  assert.deepEqual(
    runtimeProblems([
      { id: 0, name: "Root", state: { error: "none", problem: 0 } },
      {
        id: 2,
        name: "Player",
        state: { error: "adapter-failed", problem: "adapter-failed" },
      },
    ]),
    [{ id: 2, name: "Player", problem: "adapter-failed" }],
  );
});
