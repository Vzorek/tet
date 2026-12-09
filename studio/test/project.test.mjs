import { test } from "node:test";
import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import ts from "typescript";
const source = await readFile(
  new URL("../src/project.ts", import.meta.url),
  "utf8",
);
const js = ts.transpileModule(source, {
  compilerOptions: {
    target: ts.ScriptTarget.ES2022,
    module: ts.ModuleKind.ES2022,
  },
}).outputText;
const { validateProject, exampleProject } = await import(
  "data:text/javascript;base64," + Buffer.from(js).toString("base64")
);
test("export/import keeps actual source, setup and active file", () => {
  const p = exampleProject();
  p.files["game.ts"] += "\n// retained edit";
  p.active = "player-generic.ts";
  const r = validateProject(JSON.parse(JSON.stringify(p)));
  assert.deepEqual({ ...r.files }, p.files);
  assert.equal(r.active, p.active);
});
test("reject malformed, oversized and path-traversing imports", () => {
  for (const modify of [
    (p) => (p.files["../escape.ts"] = ""),
    (p) => (p.files["x.ts"] = 7),
    (p) => (p.files["x.ts"] = "x".repeat(2 * 1024 * 1024)),
    (p) => delete p.files["game.ts"],
    (p) => (p.version = 2),
  ]) {
    const p = exampleProject();
    modify(p);
    assert.throws(() => validateProject(p));
  }
});
test("folders survive export including empty folders; legacy projects remain valid", () => {
  const p = exampleProject();
  assert.deepEqual(validateProject(p).directories, []);
  p.directories = ["lib", "lib/nested", "empty"];
  p.files["lib/nested/helper.ts"] = "export const x = 1;";
  assert.deepEqual(
    validateProject(JSON.parse(JSON.stringify(p))).directories,
    p.directories,
  );
});
test("reject folder traversal and file/directory collisions", () => {
  for (const directories of [
    ["../outside"],
    ["/absolute"],
    ["a//b"],
    ["game.ts"],
    ["game.ts/child"],
    ["a/.."],
    Array(65).fill("folder"),
  ]) {
    assert.throws(() => validateProject({ ...exampleProject(), directories }));
  }
  const p = exampleProject();
  p.files["game.ts/nested.ts"] = "";
  assert.throws(() => validateProject(p));
});
test("nested legacy files include their folders in a stable round trip", () => {
  const p = exampleProject();
  p.files["lib/nested/helper.ts"] = "export const value = 1;";
  const normalized = validateProject(p);
  assert.deepEqual(normalized.directories, ["lib", "lib/nested"]);
  assert.deepEqual(
    validateProject(JSON.parse(JSON.stringify(normalized))),
    normalized,
  );
});
test("reject file paths whose implicit folders cannot be represented", () => {
  for (const path of [
    "lib/./helper.ts",
    "lib/.hidden/helper.ts",
    Array(65).fill("folder").join("/") + "/helper.ts",
  ]) {
    const p = exampleProject();
    p.files[path] = "";
    assert.throws(() => validateProject(p), /Invalid project folders/);
  }
});
test("folder limit includes shared implicit parents and empty folder parents", () => {
  const p = exampleProject();
  const parent = Array(64).fill("folder").join("/");
  p.files[parent + "/first.ts"] = "";
  p.files[parent + "/second.ts"] = "";
  const normalized = validateProject(p);
  assert.equal(normalized.directories.length, 64);
  assert.deepEqual(validateProject(normalized), normalized);
  p.directories = ["empty"];
  assert.throws(() => validateProject(p), /Invalid project folders/);
  assert.throws(
    () =>
      validateProject({
        ...exampleProject(),
        directories: [parent + "/extra"],
      }),
    /Invalid project folders/,
  );
});
