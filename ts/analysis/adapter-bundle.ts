import { build, type Plugin } from "esbuild";
import { readFile } from "node:fs/promises";
import { dirname, extname, resolve } from "node:path";
import { runInNewContext } from "node:vm";
import type ts from "typescript";
import {
  adapterGame, bundleAdapters as bundleWith, contextCall, probeVerdict, shim, synchronousOnly, type AdapterBundleOptions,
  type AdapterEntry, type AdapterTables, type BundledAdapter, type ContextUse,
} from "./adapter-core.js";

// The filesystem platform of the device adapter build (adapter-core.ts): esbuild reads the project's files from disk and
// a Node vm context probes each bundle.

/** Bundles, lowers and probes every declared device adapter from the project's files on disk. */
export function bundleAdapters(entries: readonly AdapterEntry[], classes: readonly AdapterTables[],
  options: AdapterBundleOptions): Promise<{ adapters: BundledAdapter[]; diagnostics: ts.Diagnostic[] }> {
  return bundleWith(entries, classes, options, { bundle, probe: probeAdapter });
}

async function bundle(
  entry: string, logic: ReadonlySet<string>, authoring: ReadonlySet<string>, otherEntries: ReadonlyMap<string, string>,
): Promise<{ code: string; inputs: string[] }> {
  const plugin: Plugin = {
    name: "tet-adapter",
    setup(builder) {
      builder.onResolve({ filter: /authoring(\.js|\.d\.ts)?$/ }, args => {
        const target = resolve(args.resolveDir, args.path).replace(/\.js$/, ".d.ts");
        const candidate = target.endsWith(".d.ts") ? target : `${target}.d.ts`;
        return authoring.has(candidate) ? { path: "authoring", namespace: "tet-authoring" } : undefined;
      });
      builder.onLoad({ filter: /.*/, namespace: "tet-authoring" }, () => ({ contents: shim, loader: "js" }));
      builder.onLoad({ filter: /\.([mc]?[jt]sx?)$/, namespace: "file" }, async args => {
        const path = resolve(args.path);
        if (logic.has(path)) {
          return { errors: [{ text: `${path} declares game logic; device adapters may only "import type" from it.` }] };
        }
        const owner = otherEntries.get(path);
        if (owner !== undefined) return { errors: [{ text: `${path} is the device adapter of class "${owner}"; import shared helpers instead.` }] };
        const contents = await readFile(path, "utf8");
        const errors = synchronousOnly(path, contents);
        if (errors.length) return { errors };
        const extension = extname(path).replace(/^\.[mc]?/, "");
        return { contents, loader: extension as "js" | "ts" | "jsx" | "tsx", resolveDir: dirname(path) };
      });
    },
  };
  const result = await build({
    entryPoints: [entry], bundle: true, format: "iife", platform: "neutral", mainFields: ["module", "main"],
    write: false, metafile: true, logLevel: "silent", target: "esnext", charset: "utf8", plugins: [plugin],
    // esbuild names each module in a comment relative to this directory; relative to the device adapter, the bundle
    // (and so the package's content ID) does not depend on where the project is checked out.
    absWorkingDir: dirname(entry),
  });
  const cwd = dirname(entry);
  return {
    code: result.outputFiles[0].text,
    inputs: Object.keys(result.metafile.inputs).filter(input => !input.includes(":")).map(input => resolve(cwd, input)),
  };
}

/** Runs the bundle once against a recording stub in a Node vm context, with a time limit (`probeVerdict`). */
export function probeAdapter(code: string, timeoutMs = 1000, events?: readonly string[],
  uses?: readonly ContextUse[]): string | undefined {
  const calls: string[] = [];
  const binding: any = new Proxy({}, {
    get: (_, name) => (...args: unknown[]) => {
      if (name === "game") return adapterGame(String(args[0]), binding);
      calls.push(String(name));
      const type = typeof args[0];
      if (type !== "function" && (name === "renderer" || name === "poller" || (name === "adapter" && (type !== "object" || !args[0])))) {
        calls.push(`${String(name)} without a function`);
      } else if (name === "adapter") calls.push(...Object.keys(args[0] as object).map(event => `on ${event}`));
      if (name === "renderer") calls.push(contextCall(args[2]));
    },
  });
  try {
    runInNewContext(code, { __mjaculusModules: { "tet-bayou": binding } }, { timeout: timeoutMs });
  } catch (error) {
    // Errors thrown inside the vm come from another realm, so instanceof Error fails.
    const message = (error as { message?: unknown } | null)?.message;
    return `loading failed: ${typeof message === "string" ? message : String(error)}`;
  }
  return probeVerdict(calls, events, uses);
}
