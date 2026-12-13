import { createHash } from "node:crypto";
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
import type { RuntimePackage } from "./runtime-package.js";

// The filesystem build: reads a project's tsconfig from disk, compiles it with the shared in-memory compiler
// (game-compiler.ts) and writes the runtime package's files (docs/compiler.md).

const authoringFiles = [
  fileURLToPath(new URL("../games/authoring.d.ts", import.meta.url)),
  fileURLToPath(new URL("../../games/authoring.d.ts", import.meta.url)),
];

export interface BuildResult extends Omit<CompileResult, "artifacts" | "runtimePackage"> {
  /** The written files, absolute: each class's JS, the adapters, `invariants.js` if any, `package.bin`, then each setup's `setup-<number>.json`. */
  files: readonly string[];
  /** The names table written beside them, absolute (`names.txt`): not part of the package. */
  namesFile?: string;
  /** The package's metadata, as Studio's build gives it: for the values a scenario's devices get (scenario-values.ts). */
  metadata?: RuntimePackage;
}

/**
 * Builds a game project into a runtime package in `outDir`: each class's JS, its adapters, `package.bin`, and beside it
 * `names.txt`, the names table the organizer's admin reads for its live view (docs/compiler.md): the
 * package's SHA-256 first, so it names this build only. Devices never get it; the package bytes do not change.
 */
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
  const { artifacts, runtimePackage, names, ...result } = await compileGame(program, resolved,
    { authoringFiles, defaultPackageName: basename(dirname(resolve(project))), build, bundleAdapters,
      loadLogic: await loadEngine() }, compilerDiagnostics);
  const files: string[] = [];
  let namesFile: string | undefined;
  if (artifacts) {
    const output = resolve(outDir);
    await mkdir(output, { recursive: true });
    for (const artifact of artifacts) {
      files.push(resolve(output, artifact.name));
      await writeFile(files[files.length - 1], artifact.content);
    }
    const bytes = artifacts.find(artifact => artifact.name === "package.bin")?.content;
    if (bytes !== undefined && names !== undefined) {
      const digest = createHash("sha256").update(bytes).digest("hex");
      namesFile = resolve(output, "names.txt");
      await writeFile(namesFile, `TETNAMES1 ${digest}\n${names}`);
    }
  }
  return { ...result, files, ...(namesFile ? { namesFile } : {}), ...(runtimePackage ? { metadata: runtimePackage } : {}) };
}

/** Runs a type-checked program's game definition with Node's esbuild (tests read its classes with readDeviceClasses). */
export function runGameDefinition(program: ts.Program, authoring: readonly string[] = authoringFiles): Promise<Definition> {
  return runDefinition(program, authoring, build);
}
