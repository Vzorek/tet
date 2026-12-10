import { mkdir, writeFile } from "node:fs/promises";
import { basename, dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { build } from "esbuild";
import type ts from "typescript";
import { bundleAdapters } from "./adapter-bundle.js";
import { loadEngine } from "./engine.js";
import { runDefinition, type Definition } from "./definition.js";
import { compileGame, type BuildOptions, type CompileResult } from "./game-compiler.js";
import { loadProject } from "./project.js";

// The filesystem build: reads a project's tsconfig from disk, compiles it with the shared in-memory compiler
// (game-compiler.ts) and writes the runtime package's files (tet/docs/game-build.md).

const authoringFiles = [
  fileURLToPath(new URL("../games/authoring.d.ts", import.meta.url)),
  fileURLToPath(new URL("../../games/authoring.d.ts", import.meta.url)),
];

export interface BuildResult extends Omit<CompileResult, "artifacts" | "runtimePackage"> {
  /** The written files, absolute: each class's JS, the adapters, `invariants.js` if any, and `package.bin` last. */
  files: readonly string[];
}

/** Builds a game project into a runtime package in `outDir`: each class's JS, its adapters and `package.bin`. */
export async function buildGame(project: string, outDir: string, options: BuildOptions = {}): Promise<BuildResult> {
  const { program, diagnostics: compilerDiagnostics } = loadProject(project);
  if (!program) return { diagnostics: compilerDiagnostics, files: [] };
  // compileGame resolves paths as POSIX paths from "/"; a caller's relative authoring file and adapter paths are
  // relative to the working directory.
  const resolved: BuildOptions = { ...options };
  if (options.authoringFileName) resolved.authoringFileName = resolve(options.authoringFileName);
  if (options.package?.adapters) {
    const adapters = options.package.adapters.map(adapter => ({ ...adapter, path: resolve(adapter.path) }));
    resolved.package = { ...options.package, adapters };
  }
  const { artifacts, runtimePackage: _, ...result } = await compileGame(program, resolved,
    { authoringFiles, defaultPackageName: basename(dirname(resolve(project))), build, bundleAdapters,
      loadLogic: await loadEngine() }, compilerDiagnostics);
  const files: string[] = [];
  if (artifacts) {
    const output = resolve(outDir);
    await mkdir(output, { recursive: true });
    for (const artifact of artifacts) {
      files.push(resolve(output, artifact.name));
      await writeFile(files[files.length - 1], artifact.content);
    }
  }
  return { ...result, files };
}

/** Runs a type-checked program's game definition with Node's esbuild (tests read its classes with readDeviceClasses). */
export function runGameDefinition(program: ts.Program, authoring: readonly string[] = authoringFiles): Promise<Definition> {
  return runDefinition(program, authoring, build);
}
