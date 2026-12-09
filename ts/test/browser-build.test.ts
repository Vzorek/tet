import assert from "node:assert/strict";
import { mkdtemp, readFile, readdir, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { build } from "esbuild";
import ts from "typescript";
import { buildBrowserGame, type BrowserBuildOptions } from "../analysis/browser-game.js";
import { probeAdapter } from "../analysis/adapter-bundle.js";
import { buildNativeGame } from "../analysis/native-game.js";

const source = fileURLToPath(new URL("../../", import.meta.url));
const libDirectory = join(source, "node_modules/typescript/lib");
const libraries = Object.fromEntries(await Promise.all((await readdir(libDirectory))
  .filter(name => /^lib\..*\.d\.ts$/.test(name)).map(async name => [`/lib/${name}`, await readFile(join(libDirectory, name), "utf8")])));
const authoring = await readFile(join(source, "native/authoring.d.ts"), "utf8");
const model = await readFile(join(source, "verification/model.ts"), "utf8");
const options: BrowserBuildOptions = { libraries, name: "browser-parity", revision: 3, platform: { build, probe: probeAdapter } };

async function example(name: string): Promise<Record<string, string>> {
  const files: Record<string, string> = {
    "/native/authoring.d.ts": authoring, "/verification/model.ts": model,
    "/package.json": '{"type":"module"}',
    "/tsconfig.json": JSON.stringify({ compilerOptions: { strict: true, module: "NodeNext", target: "ES2022", noEmit: true }, files: [`native/${name}/game.ts`] }),
  };
  for (const file of await readdir(join(source, "native", name))) {
    if (file.endsWith(".ts")) files[`/native/${name}/${file}`] = await readFile(join(source, "native", name, file), "utf8");
  }
  return files;
}

test("browser and CLI produce identical actual runtime packages for full and partial games", async () => {
  for (const name of ["partial-counter", "publications"]) {
    const output = await mkdtemp(join(tmpdir(), "tet-browser-parity-"));
    try {
      const browser = await buildBrowserGame(await example(name), { ...options, authoringFileName: "/native/authoring.d.ts" });
      assert.deepEqual(browser.diagnostics.filter(item => item.category === "error"), []);
      assert.ok(browser.packageBytes);
      assert.ok(browser.verification?.length);
      assert.equal(browser.verification[0].invariantPreservation.status, "proven");
      const cli = await buildNativeGame(join(source, "native", name, "tsconfig.json"), output, {
        backend: "runtime", runtimePackage: { name: options.name!, revision: options.revision! },
      });
      assert.equal(cli.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error).length, 0);
      assert.deepEqual(browser.packageBytes, new Uint8Array(await readFile(join(output, "package.bin"))));
      assert.doesNotThrow(() => structuredClone(browser));
    } finally { await rm(output, { recursive: true, force: true }); }
  }
});

test("browser compiler refuses unsafe once notifications through the shared verifier", async () => {
  const files = {
    "/authoring.d.ts": authoring, "/verification/model.ts": model,
    "/game.ts": `import { definePackage, DeviceClass, object, local } from "./authoring.js";
      const root = new DeviceClass("root", { state: object({ open: local.number({ min: 0, max: 1 }, 1) }) }, { singleton: true });
      const won = root.notification("won", {}, { once: true });
      root.registerEvent("win", won.notify({}));
      export default definePackage({ root: "partial", classes: [root] });`,
  };
  const result = await buildBrowserGame(files, options);
  assert.equal(result.packageBytes, undefined);
  assert.ok(result.diagnostics.some(item => item.code === "GAME1012" && item.category === "error"), JSON.stringify(result.diagnostics));
  assert.equal(result.rootVerification?.notifications[0].once.status, "disproven");
});

test("browser adapter bundling preserves type checking, synchronous restriction and game isolation", async () => {
  const baseline = await example("partial-counter");
  const path = "/native/partial-counter/player-generic.ts";
  const cases: [string, RegExp][] = [
    [baseline[path].replace("input(event)", "async input(event)"), /async|Promise|assignable/],
    ['import { player } from "./game.js"; void player;', /declares game logic/],
    [baseline[path].replace("game.events.discover()", "game.events.missing()"), /missing/],
  ];
  for (const [source, expected] of cases) {
    const result = await buildBrowserGame({ ...baseline, [path]: source }, { ...options, authoringFileName: "/native/authoring.d.ts" });
    assert.equal(result.packageBytes, undefined);
    assert.ok(result.diagnostics.some(item => item.category === "error" && expected.test(item.message)), JSON.stringify(result.diagnostics));
  }
});

test("browser entry point bundles for browsers without Node polyfills", async () => {
  const result = await build({ entryPoints: [join(source, "analysis/browser-game.ts")], bundle: true, platform: "browser", format: "esm", write: false, metafile: true });
  assert.ok(result.outputFiles[0].contents.length);
  assert.ok(!Object.keys(result.metafile!.inputs).some(path => /analysis\/(native-game|adapter-bundle|project)\.ts$/.test(path)));
});
