import assert from "node:assert/strict";
import { mkdir, mkdtemp, readFile, readdir, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join, relative } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { build } from "esbuild";
import ts from "typescript";
import { buildBrowserGame, type BrowserBuildOptions } from "../analysis/browser-game.js";
import { probeAdapter } from "../analysis/adapter-bundle.js";
import { buildGame } from "../analysis/game-build.js";

const source = fileURLToPath(new URL("../../", import.meta.url));
const libDirectory = join(source, "node_modules/typescript/lib");
const libraries = Object.fromEntries(await Promise.all((await readdir(libDirectory))
  .filter(name => /^lib\..*\.d\.ts$/.test(name)).map(async name => [`/lib/${name}`, await readFile(join(libDirectory, name), "utf8")])));
const authoring = await readFile(join(source, "games/authoring.d.ts"), "utf8");
const model = await readFile(join(source, "verification/model.ts"), "utf8");
const options: BrowserBuildOptions = { libraries, name: "browser-parity", revision: 3, platform: { build, probe: probeAdapter } };

async function example(name: string): Promise<Record<string, string>> {
  const files: Record<string, string> = {
    "/games/authoring.d.ts": authoring, "/verification/model.ts": model,
    "/package.json": '{"type":"module"}',
    "/tsconfig.json": JSON.stringify({ compilerOptions: { strict: true, module: "NodeNext", target: "ES2022", noEmit: true }, files: [`games/${name}/game.ts`] }),
  };
  for (const file of await readdir(join(source, "games", name))) {
    if (file.endsWith(".ts")) files[`/games/${name}/${file}`] = await readFile(join(source, "games", name, file), "utf8");
  }
  return files;
}

test("browser and CLI produce identical actual runtime packages for full and partial games", async () => {
  for (const name of ["partial-counter", "publications", "partial-callbacks"]) {
    const output = await mkdtemp(join(tmpdir(), "tet-browser-parity-"));
    try {
      const browser = await buildBrowserGame(await example(name), { ...options, authoringFileName: "/games/authoring.d.ts" });
      assert.deepEqual(browser.diagnostics.filter(item => item.category === "error"), []);
      assert.ok(browser.packageBytes);
      assert.ok(browser.verification?.length);
      assert.equal(browser.verification[0].invariantPreservation.status, "proven");
      const cli = await buildGame(join(source, "games", name, "tsconfig.json"), output, {
        package: { name: options.name!, revision: options.revision! },
      });
      assert.equal(cli.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error).length, 0);
      assert.deepEqual(browser.packageBytes, new Uint8Array(await readFile(join(output, "package.bin"))));
      assert.doesNotThrow(() => structuredClone(browser));
    } finally { await rm(output, { recursive: true, force: true }); }
  }
});

test("browser and CLI produce identical packages for a non-strict project", async () => {
  // Studio's esbuild takes alwaysStrict from the virtual tsconfig (tsconfigRaw); the CLI's esbuild reads it from disk.
  const files = await example("partial-counter");
  files["/tsconfig.json"] = JSON.stringify({
    compilerOptions: { strict: false, module: "NodeNext", target: "ES2022", noEmit: true },
    files: ["games/partial-counter/game.ts"],
  });
  const directory = await mkdtemp(join(tmpdir(), "tet-browser-parity-loose-"));
  try {
    for (const [path, content] of Object.entries(files)) {
      await mkdir(dirname(join(directory, path)), { recursive: true });
      await writeFile(join(directory, path), content);
    }
    const browser = await buildBrowserGame(files, { ...options, authoringFileName: "/games/authoring.d.ts" });
    assert.deepEqual(browser.diagnostics.filter(item => item.category === "error"), []);
    assert.ok(browser.packageBytes);
    const cli = await buildGame(join(directory, "tsconfig.json"), join(directory, "out"), {
      authoringFileName: join(directory, "games/authoring.d.ts"),
      package: { name: options.name!, revision: options.revision! },
    });
    const errors = cli.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error);
    assert.deepEqual(errors.map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n")), []);
    assert.deepEqual(browser.packageBytes, new Uint8Array(await readFile(join(directory, "out", "package.bin"))));
  } finally { await rm(directory, { recursive: true, force: true }); }
});

test("the CLI build resolves relative paths from the working directory", async () => {
  // compileGame resolves paths from "/"; buildGame resolves a caller's relative paths first. Under the ignored dist/,
  // so the relative path does not climb to "/", where both would agree.
  const directory = await mkdtemp(join(process.cwd(), "dist", "tet-relative-"));
  try {
    for (const [path, content] of Object.entries(await example("partial-counter"))) {
      await mkdir(dirname(join(directory, path)), { recursive: true });
      await writeFile(join(directory, path), content);
    }
    const adapter = relative(process.cwd(), join(directory, "games/partial-counter/player-generic.ts"));
    const cli = await buildGame(join(directory, "tsconfig.json"), join(directory, "out"), {
      authoringFileName: relative(process.cwd(), join(directory, "games/authoring.d.ts")),
      package: { name: "relative", revision: 1, adapters: [{ className: "player", deviceType: "other", path: adapter }] },
    });
    const errors = cli.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error);
    assert.deepEqual(errors.map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n")), []);
    assert.ok(cli.files.some(file => file.endsWith("package.bin")));
  } finally { await rm(directory, { recursive: true, force: true }); }
});

test("browser compiler refuses an unproven once timeline event through the shared verifier", async () => {
  const files = {
    "/authoring.d.ts": authoring, "/verification/model.ts": model,
    "/game.ts": `import { definePackage, defineGame, deviceClass, number } from "./authoring.js";
      const game = defineGame({ state: { local: { open: number({ min: 0, max: 1 }, 1) } } });
      const won = game.timelineEvent("won", {}, { once: true });
      game.on("win", won.send({}));
      const player = deviceClass({ name: "player" });
      export default definePackage({ root: "partial", classes: [player] });`,
  };
  const result = await buildBrowserGame(files, options);
  assert.equal(result.packageBytes, undefined);
  assert.ok(result.diagnostics.some(item => item.code === "GAME1012" && item.category === "error"), JSON.stringify(result.diagnostics));
  assert.equal(result.rootVerification?.timelineEvents[0].once.status, "disproven");
});

test("a failure inside the browser compiler is Tet's GAME1099, not the author's GAME1003, and links its docs", async () => {
  const files = {
    "/authoring.d.ts": authoring, "/verification/model.ts": model,
    "/game.ts": `import { definePackage, deviceClass, number } from "./authoring.js";
      const player = deviceClass({ name: "player", state: { local: { n: number({ min: 0, max: 9 }, 0) } } });
      player.on("tap", player.state.local.n.add(1));
      export default definePackage({ classes: [player] });`,
  };
  const result = await buildBrowserGame(files, { ...options, resourceLimit: 0, loadLogic: () => { throw new Error("engine crashed"); } });
  assert.equal(result.packageBytes, undefined);
  const internal = result.diagnostics.filter(item => item.code === "GAME1099");
  assert.equal(internal.length, 1, JSON.stringify(result.diagnostics));
  assert.equal(internal[0].message, "The build failed inside Tet, not because of your game: engine crashed. Please report it, with the game.");
  assert.equal(internal[0].docs, "https://github.com/Vzorek/tet/blob/main/docs/errors.md#game1099");
  assert.ok(!result.diagnostics.some(item => item.code === "GAME1003"));
});

test("browser adapter bundling preserves type checking, synchronous restriction and game isolation", async () => {
  const baseline = await example("partial-counter");
  const path = "/games/partial-counter/player-generic.ts";
  const cases: [string, RegExp][] = [
    [baseline[path].replace("discover: ()", "discover: async ()"), /async|Promise|assignable/],
    ['import { player } from "./game.js"; void player;', /declares game logic/],
    [baseline[path].replace("game.events.discover()", "game.events.missing()"), /missing/],
  ];
  for (const [source, expected] of cases) {
    const result = await buildBrowserGame({ ...baseline, [path]: source }, { ...options, authoringFileName: "/games/authoring.d.ts" });
    assert.equal(result.packageBytes, undefined);
    assert.ok(result.diagnostics.some(item => item.category === "error" && expected.test(item.message)), JSON.stringify(result.diagnostics));
  }
});

test("browser entry point bundles for browsers without Node polyfills", async () => {
  const result = await build({ entryPoints: [join(source, "analysis/browser-game.ts")], bundle: true, platform: "browser", format: "esm", write: false, metafile: true });
  assert.ok(result.outputFiles[0].contents.length);
  assert.ok(!Object.keys(result.metafile!.inputs).some(path => /analysis\/(game-build|adapter-bundle|project)\.ts$/.test(path)));
});

test("project globs do not select virtual TypeScript libraries as source roots", async () => {
  const files = await example("partial-counter");
  files["/tsconfig.json"] = JSON.stringify({
    compilerOptions: { strict: true, module: "NodeNext", target: "ES2022", noEmit: true, lib: ["ES2022"] },
    include: ["**/*.ts"],
    exclude: ["games/partial-counter/player-generic.ts"],
  });
  const result = await buildBrowserGame(files, { ...options, authoringFileName: "/games/authoring.d.ts" });
  assert.deepEqual(result.diagnostics.filter(item => item.category === "error"), []);
  assert.ok(result.packageBytes);
});
