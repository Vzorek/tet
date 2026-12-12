// Builds a game as `tet build` does (tooling/src/engine.mjs `compile` over tooling/src/workspace.mjs `readProject`), and a
// Studio project as Studio's compiler does (src/compiler.worker.ts), in Node. Studio's modules are loaded through Vite,
// which gives them import.meta.glob and ?raw as in the page.
import { readFile, readdir } from "node:fs/promises";
import { createRequire } from "node:module";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";
import { createServer } from "vite";

const studio = fileURLToPath(new URL("../", import.meta.url));
const tet = join(studio, "..");
const require = createRequire(import.meta.url);

/** A Vite server without a page, to load Studio's and the compiler's modules. Close it when done. */
export async function studioModules() {
  const server = await createServer({
    root: studio,
    configFile: false,
    logLevel: "error",
    server: { middlewareMode: true, hmr: false, ws: false },
    appType: "custom",
    optimizeDeps: { noDiscovery: true, include: [] },
  });
  return {
    load: (path) => server.ssrLoadModule(path),
    close: () => server.close(),
  };
}

async function libraries() {
  const lib = dirname(require.resolve("typescript/lib/lib.es2022.d.ts"));
  return Object.fromEntries(
    await Promise.all(
      (await readdir(lib))
        .filter((n) => /^lib\..*\.d\.ts$/.test(n))
        .map(async (n) => ["/lib/" + n, await readFile(join(lib, n), "utf8")]),
    ),
  );
}

let bundler;
async function esbuild() {
  globalThis.self ??= globalThis;
  const module = await import("esbuild-wasm/esm/browser.js");
  bundler ??= readFile(require.resolve("esbuild-wasm/esbuild.wasm")).then(
    async (bytes) =>
      module.initialize({
        wasmModule: await WebAssembly.compile(bytes),
        worker: false,
      }),
  );
  await bundler;
  return module.build;
}

/** Compiles project files as both tools do: with the authoring types and the model beside them. */
async function compile(modules, files) {
  const { buildBrowserGame } = await modules.load("../ts/analysis/browser-game.ts");
  const { probeAdapter } = await modules.load("../ts/analysis/adapter-bundle.ts");
  const config = JSON.parse(files["game.build.json"]);
  return buildBrowserGame(
    {
      ...files,
      "/authoring.d.ts": await readFile(join(tet, "ts/games/authoring.d.ts"), "utf8"),
      "/verification/model.ts": await readFile(join(tet, "ts/verification/model.ts"), "utf8"),
    },
    {
      libraries: await libraries(),
      name: config.name,
      revision: config.revision,
      // Studio's worker probes adapters in a Web Worker, which Node lacks; `tet` probes them as here.
      platform: { build: await esbuild(), probe: probeAdapter },
    },
  );
}

/** `tet build <folder>`: the folder's .ts and .json files as they are. */
export async function tetBuild(modules, folder) {
  const files = {};
  for (const name of (await readdir(folder)).sort())
    if (/\.(ts|json)$/.test(name) && !name.startsWith("."))
      files[name] = await readFile(join(folder, name), "utf8");
  return compile(modules, files);
}

/** Studio's Build game on a project. */
export function studioBuild(modules, project) {
  return compile(modules, project.files);
}
