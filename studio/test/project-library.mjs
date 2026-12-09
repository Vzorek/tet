import { test } from "node:test";
import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { createServer } from "node:http";
import ts from "typescript";

test("real IndexedDB migration, project isolation, archive, validation and reload", async () => {
  const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || "playwright");
  const sources = {};
  for (const name of ["project", "project-library"]) {
    sources[`/${name}`] = ts.transpileModule(await readFile(new URL(`../src/${name}.ts`, import.meta.url), "utf8"), {
      compilerOptions: { target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.ES2022 },
    }).outputText;
  }
  const server = createServer((request, response) => {
    response.setHeader("Content-Type", request.url === "/" ? "text/html" : "text/javascript");
    response.end(sources[request.url] || "<!doctype html><title>Project library test</title>");
  });
  await new Promise((resolve) => server.listen(0, "127.0.0.1", resolve));
  const browser = await chromium.launch({ headless: true, executablePath: process.env.CHROMIUM_PATH });
  try {
    const page = await browser.newPage();
    await page.goto(`http://127.0.0.1:${server.address().port}`);
    const result = await page.evaluate(async () => {
      const { exampleProject } = await import("/project");
      const { createProjectLibrary } = await import("/project-library");
      const legacy = exampleProject();
      legacy.files["game.ts"] += "\n// legacy retained";
      await new Promise((resolve, reject) => {
        const request = indexedDB.open("bricks-game-studio", 1);
        request.onupgradeneeded = () => request.result.createObjectStore("projects");
        request.onerror = () => reject(request.error);
        request.onsuccess = () => {
          const db = request.result, tx = db.transaction("projects", "readwrite");
          tx.objectStore("projects").put(legacy, "current");
          tx.oncomplete = () => { db.close(); resolve(); };
        };
      });
      const library = createProjectLibrary();
      const migrated = await library.current();
      const second = await library.create({ ...exampleProject(), name: "Second" });
      // A stale autosave explicitly retains the identity of its old project.
      await library.save(migrated.id, { ...migrated.project, name: "Saved first" });
      const selection = await library.current();
      const first = await library.open(migrated.id);
      const duplicate = await library.duplicate(first.id);
      duplicate.project.files["game.ts"] = "// duplicate only";
      await library.save(duplicate.id, duplicate.project);
      await library.archive(first.id);
      let refusedArchived = false;
      try { await library.open(first.id); } catch { refusedArchived = true; }
      await library.restore(first.id);
      const restored = await library.open(first.id);
      await library.archive(first.id);
      const noCurrent = await library.current();
      await library.restore(first.id);
      await library.open(second.id);
      let invalid = 0;
      for (const change of [
        (p) => p.files["large.ts"] = "x".repeat(2 * 1024 * 1024),
        (p) => p.directories = Array.from({ length: 65 }, (_, i) => `d${i}`),
        (p) => { for (let i = 0; i < 65; i++) p.files[`f${i}.ts`] = ""; },
      ]) {
        const p = exampleProject(); change(p);
        try { await library.save(second.id, p); } catch { invalid++; }
      }
      const reloaded = await createProjectLibrary().current();
      const otherTabLibrary = createProjectLibrary();
      await otherTabLibrary.archive(second.id);
      let archivedSaveRejected = false;
      try { await library.save(second.id, second.project); } catch { archivedSaveRejected = true; }
      await library.restore(second.id);
      const summary = { migrated: migrated.project.files["game.ts"].includes("legacy retained"),
        isolated: selection.id === second.id && restored.project.files["game.ts"].includes("legacy retained"),
        names: (await library.list()).map((p) => p.name).sort((a,b) => a.localeCompare(b)), refusedArchived,
        noCurrent: noCurrent === undefined, invalid, reloaded: reloaded.id === second.id,
        uuid: /^[\da-f]{8}-(?:[\da-f]{4}-){3}[\da-f]{12}$/.test(migrated.id), archivedSaveRejected };
      await new Promise((resolve, reject) => {
        const request = indexedDB.deleteDatabase("bricks-game-studio");
        request.onsuccess = resolve; request.onerror = () => reject(request.error);
      });
      const malformed = { version: 1, name: "Must survive", files: {} };
      await new Promise((resolve, reject) => {
        const request = indexedDB.open("bricks-game-studio", 1);
        request.onupgradeneeded = () => request.result.createObjectStore("projects");
        request.onerror = () => reject(request.error);
        request.onsuccess = () => {
          const db = request.result, tx = db.transaction("projects", "readwrite");
          tx.objectStore("projects").put(malformed, "current");
          tx.oncomplete = () => { db.close(); resolve(); };
        };
      });
      let migrationRejected = false;
      try { await library.current(); } catch { migrationRejected = true; }
      let invalidRecoveryRejected = false;
      try { await library.recover(malformed); } catch { invalidRecoveryRejected = true; }
      const rollback = await new Promise((resolve, reject) => {
        const request = indexedDB.open("bricks-game-studio", 1);
        request.onerror = () => reject(request.error);
        request.onsuccess = () => {
          const db = request.result, tx = db.transaction("projects");
          const read = tx.objectStore("projects").get("current");
          tx.oncomplete = () => { const result = db.version === 1 && read.result.name === malformed.name;
            db.close(); resolve(result); };
        };
      });
      const recovered = await library.recover({ ...exampleProject(), name: "Explicit replacement" });
      const recoveryBackup = await new Promise((resolve, reject) => {
        const request = indexedDB.open("bricks-game-studio", 2);
        request.onerror = () => reject(request.error);
        request.onsuccess = () => {
          const db = request.result, tx = db.transaction("projects");
          const keys = tx.objectStore("projects").getAllKeys();
          const values = tx.objectStore("projects").getAll();
          tx.oncomplete = () => {
            const index = keys.result.findIndex((key) => String(key).startsWith("recovery/"));
            resolve(index >= 0 && JSON.stringify(values.result[index]) === JSON.stringify(malformed));
            db.close();
          };
        };
      });
      await new Promise((resolve, reject) => {
        const request = indexedDB.open("bricks-game-studio", 2);
        request.onerror = () => reject(request.error);
        request.onsuccess = () => {
          const db = request.result, tx = db.transaction("library", "readwrite");
          tx.objectStore("library").put({ ...recovered, project: malformed });
          tx.oncomplete = () => { db.close(); resolve(); };
        };
      });
      let corruptCurrentRejected = false;
      try { await library.current(); } catch { corruptCurrentRejected = true; }
      const next = await library.recover({ ...exampleProject(), name: "Second replacement" });
      const corruptRecordPreserved = await new Promise((resolve, reject) => {
        const request = indexedDB.open("bricks-game-studio", 2);
        request.onerror = () => reject(request.error);
        request.onsuccess = () => {
          const db = request.result, tx = db.transaction("library");
          const read = tx.objectStore("library").get(recovered.id);
          tx.oncomplete = () => { resolve(JSON.stringify(read.result.project) === JSON.stringify(malformed)); db.close(); };
        };
      });
      return { ...summary, migrationRejected, invalidRecoveryRejected, rollback, recoveryBackup,
        recovered: recovered.project.name === "Explicit replacement", corruptCurrentRejected,
        corruptRecordPreserved, separateRecovery: next.id !== recovered.id && (await library.current()).id === next.id };
    });
    assert.deepEqual(result, { migrated: true, isolated: true,
      names: ["Second", "Saved first", "Saved first copy"].sort((a,b) => a.localeCompare(b)),
      refusedArchived: true, noCurrent: true, invalid: 3, reloaded: true, uuid: true, archivedSaveRejected: true, migrationRejected: true, invalidRecoveryRejected: true, rollback: true, recoveryBackup: true, recovered: true,
      corruptCurrentRejected: true, corruptRecordPreserved: true, separateRecovery: true });
  } finally { await browser.close(); await new Promise((resolve) => server.close(resolve)); }
});
