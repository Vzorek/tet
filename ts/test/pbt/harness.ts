import { existsSync } from "node:fs";
import { readFile, readdir } from "node:fs/promises";
import { join, resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { build } from "esbuild";
import { buildBrowserGame, type BrowserBuildResult, type BrowserDiagnostic } from "../../analysis/browser-game.js";
import { probeAdapter } from "../../analysis/adapter-bundle.js";

// Builds a generated project in memory with the compiler that Studio and `tet` run (browser-game.ts), with Node's
// esbuild, and with the devices' engine when it is built, as `tet` builds (docs/compiler.md).

const tsRoot = fileURLToPath(new URL("../../../", import.meta.url));
const libDirectory = join(tsRoot, "node_modules/typescript/lib");
let shared: Promise<{ libraries: Record<string, string>; authoring: string }> | undefined;

function sharedFiles() {
  shared ??= (async () => ({
    libraries: Object.fromEntries(await Promise.all((await readdir(libDirectory)).filter(name => /^lib\..*\.d\.ts$/.test(name))
      .map(async name => [`/lib/${name}`, await readFile(join(libDirectory, name), "utf8")]))),
    authoring: await readFile(join(tsRoot, "games/authoring.d.ts"), "utf8"),
  }))();
  return shared;
}

/** The engine's module (simulator/bindings.cpp): from `TET_ENGINE`, else Studio's build; undefined when neither is there. */
export interface EngineModule {
  loadLogic(classes: unknown, arenaBytes: number, deviceType: string): string;
  TetSimulator: new (hex: string, scenario: string) => Simulator;
}
export interface Simulator {
  advanceTo(ms: number): void;
  dispatch(device: number, input: string): boolean;
  command(line: string): unknown;
  readFrame(): string;
  coverage(): string;
  delete(): void;
}

let engine: Promise<EngineModule | undefined> | undefined;
export function enginePath(): string | undefined {
  const path = process.env.TET_ENGINE ? resolve(process.env.TET_ENGINE)
    : fileURLToPath(new URL("../../../../studio/public/wasm/tet_simulator.js", import.meta.url));
  return existsSync(path) ? path : undefined;
}
export function loadEngineModule(): Promise<EngineModule | undefined> {
  engine ??= (async () => {
    const path = enginePath();
    if (!path) return undefined;
    const factory = (await import(pathToFileURL(path).href)).default;
    return factory({ print: () => {}, printErr: () => {} }) as Promise<EngineModule>;
  })();
  return engine;
}

export interface Built extends BrowserBuildResult {
  /** The build threw instead of reporting: the property says that it never does. */
  threw?: unknown;
  /** The files that were built, as given. */
  files: Record<string, string>;
}

export const tsconfig = JSON.stringify({
  compilerOptions: { strict: true, module: "NodeNext", target: "ES2022", noEmit: true, skipLibCheck: true, types: [] },
  files: ["game.ts"],
});

/** Builds a project in memory; `engine` false leaves out the devices' engine, which the build then warns of. */
export async function buildProject(files: Record<string, string>, options: { engine?: boolean } = {}): Promise<Built> {
  const { libraries, authoring } = await sharedFiles();
  const loaded = options.engine === false ? undefined : await loadEngineModule();
  const config = files["/setup.ts"] === undefined ? tsconfig : tsconfig.replace('["game.ts"]', '["game.ts","setup.ts"]');
  const all = { ...files, "/authoring.d.ts": authoring, "/package.json": '{"type":"module"}', "/tsconfig.json": config };
  try {
    const result = await buildBrowserGame(all, {
      libraries, name: "pbt", revision: 1, platform: { build, probe: probeAdapter },
      ...loaded ? { loadLogic: (classes, arenaBytes, deviceType) => loaded.loadLogic(classes, arenaBytes, deviceType ?? "") } : {},
    });
    return { ...result, files };
  } catch (threw) {
    return { diagnostics: [], threw, files };
  }
}

export const errors = (built: { diagnostics: readonly BrowserDiagnostic[] }) => built.diagnostics.filter(item => item.category === "error");

/** One line of a diagnostic, for messages: `GAME1003 /game.ts:12:5 message`. */
export function describe(item: BrowserDiagnostic): string {
  return `${item.code} ${item.file ?? "(no file)"}:${item.line ?? "?"}:${item.column ?? "?"} ${item.message.split("\n")[0]}`;
}
