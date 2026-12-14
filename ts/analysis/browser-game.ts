import ts from "typescript";
import type { BuildOptions, BuildResult, Plugin } from "esbuild";
import { adapterGame, bundleAdapters, probeVerdict, shim, synchronousOnly, type AdapterPlatform, type ContextUse } from "./adapter-core.js";
import { unwrappedCallbacks } from "./callbacks.js";
import { compileGame, type CompileResult, type GameCompilerHost } from "./game-compiler.js";
import { errorsDocs, internalCode, internalMessage } from "./game-diagnostics.js";
import { dirname, extname, resolve } from "./virtual-path.js";
import { initializeVerification } from "../verification/verifier.js";
import type { RuntimePackage } from "./runtime-package.js";

export interface BrowserDiagnostic {
  category: "error" | "warning" | "information" | "suggestion";
  code: string;
  message: string;
  file?: string;
  /** One-based source location. */
  line?: number;
  column?: number;
  start?: number;
  length?: number;
  /** Where else it applies: the calls of the definition's helpers that led to it (docs/compiler.md). */
  related?: BrowserDiagnostic[];
  /** The section of docs/errors.md that explains its code, for a code of the build. */
  docs?: string;
}

export interface BrowserBuildOptions {
  /** The devices' engine (game-compiler.ts `GameCompilerHost.loadLogic`). */
  loadLogic?: GameCompilerHost["loadLogic"];
  name?: string;
  revision?: number;
  resourceLimit?: number;
  /** Virtual tsconfig path. Without a config, /game.ts is the entry point. */
  project?: string;
  authoringFileName?: string;
  /** TypeScript standard libraries, e.g. /lib/lib.es2022.d.ts. Kept outside editable project files. */
  libraries?: Readonly<Record<string, string>>;
  /** Platform hooks for hosts/tests which already manage bundling and isolated evaluation. */
  platform?: {
    build(options: BuildOptions): Promise<BuildResult>;
    probe?: AdapterPlatform["probe"];
  };
}

export interface BrowserBuildResult {
  diagnostics: BrowserDiagnostic[];
  /** The warnings that `tet-ignore` comments quieted (docs/errors.md#ignoring-a-warning). */
  ignored?: BrowserDiagnostic[];
  packageBytes?: Uint8Array;
  metadata?: RuntimePackage;
  /** The names table's lines after its header (docs/compiler.md). */
  names?: string;
  /** The setups of the project's setup files (docs/setups.md). */
  setups?: CompileResult["setups"];
  verification?: CompileResult["verification"];
  rootVerification?: CompileResult["rootVerification"];
  /** What takes the package's bytes (docs/compiler.md#package-size). */
  sizes?: CompileResult["sizes"];
}

/** Compiles an in-memory project with the filesystem build's compiler (game-compiler.ts), Z3 proofs and package encoder. */
export async function buildBrowserGame(files: Readonly<Record<string, string>>, options: BrowserBuildOptions = {}): Promise<BrowserBuildResult> {
  const virtual = new Map(Object.entries({ ...options.libraries, ...files }).map(([path, text]) => [resolve(path), text]));
  // Standard libraries are available for resolution, but are not project roots
  // selected by tsconfig globs (which would mix DOM and WebWorker declarations).
  const projectFiles = new Map(Object.entries(files).map(([path, text]) => [resolve(path), text]));
  const configPath = resolve(options.project ?? "/tsconfig.json");
  const defaults: ts.CompilerOptions = {
    target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.NodeNext, moduleResolution: ts.ModuleResolutionKind.NodeNext,
    strict: true, noEmit: true, types: [], skipLibCheck: false, lib: ["lib.es2022.d.ts"],
  };
  const readFile = (file: string): string | undefined => virtual.get(resolve(file));
  const fileExists = (file: string): boolean => virtual.has(resolve(file));
  const directoryExists = (path: string): boolean => [...virtual.keys()].some(file => file.startsWith(resolve(path).replace(/\/$/, "") + "/"));
  const compilerHost: ts.CompilerHost = {
    fileExists, readFile, directoryExists,
    getSourceFile: (file, languageVersion) => {
      const text = readFile(file);
      return text === undefined ? undefined : ts.createSourceFile(file, text, languageVersion, true);
    },
    getDefaultLibFileName: () => "/lib/lib.es2022.d.ts",
    getCurrentDirectory: () => "/", getCanonicalFileName: file => resolve(file), useCaseSensitiveFileNames: () => true,
    getNewLine: () => "\n", writeFile: () => { throw Error("The browser compiler emits through the package encoder"); },
    realpath: file => resolve(file),
    getDirectories: path => {
      const prefix = resolve(path).replace(/\/$/, "") + "/";
      return [...new Set([...virtual.keys()].filter(file => file.startsWith(prefix))
        .map(file => file.slice(prefix.length)).filter(file => file.includes("/"))
        .map(file => file.slice(0, file.indexOf("/"))))];
    },
  };
  const configDiagnostics: ts.Diagnostic[] = [];
  // Without a config: the game, and its setup files (docs/setups.md).
  let roots = ["/game.ts", ...[...projectFiles.keys()].filter(file => /^\/(setup|setups\/[^/]+)\.ts$/.test(file)).sort()];
  let compilerOptions = defaults;
  if (fileExists(configPath)) {
    const parsed = ts.getParsedCommandLineOfConfigFile(configPath, { noEmit: true }, {
      fileExists, readFile, getCurrentDirectory: () => "/", useCaseSensitiveFileNames: true,
      readDirectory: (path, extensions, excludes, includes, depth) =>
        readVirtualDirectory(projectFiles, path, extensions, excludes, includes, depth),
      onUnRecoverableConfigFileDiagnostic: diagnostic => configDiagnostics.push(diagnostic),
    });
    if (parsed) { roots = parsed.fileNames; compilerOptions = { ...defaults, ...parsed.options }; configDiagnostics.push(...parsed.errors); }
  } else if (options.project) {
    return { diagnostics: [{ category: "error", code: "TS5083", message: `Cannot read virtual config ${configPath}.` }] };
  }
  if (configDiagnostics.some(item => item.category === ts.DiagnosticCategory.Error)) {
    return { diagnostics: configDiagnostics.map(item => browserDiagnostic(item)) };
  }
  const program = ts.createProgram(roots, compilerOptions, compilerHost);
  const diagnostics = [...configDiagnostics, ...ts.getPreEmitDiagnostics(program)];
  const authoring = resolve(options.authoringFileName ?? "/authoring.d.ts");
  if (diagnostics.some(item => item.category === ts.DiagnosticCategory.Error)) {
    return { diagnostics: [...unwrappedCallbacks(program, [authoring]), ...diagnostics].map(item => browserDiagnostic(item)) };
  }
  try {
    // Fail explicitly on unavailable WASM rather than silently treating a missing solver as verified.
    await initializeVerification();
    const build = options.platform?.build ?? (await import("esbuild-wasm")).build;
    const result = await compileGame(program, {
      resourceLimit: options.resourceLimit, package: { name: options.name ?? "browser-game", revision: options.revision ?? 1 },
    }, {
      authoringFiles: [authoring], defaultPackageName: options.name ?? "browser-game", build,
      bundleAdapters: (entries, classes, adapterOptions) => bundleAdapters(entries, classes,
        { ...adapterOptions, compilerHost }, {
          bundle: browserBundle(virtual, build, compilerOptions), probe: options.platform?.probe ?? probeBrowserAdapter,
        }),
      loadLogic: options.loadLogic,
    }, diagnostics);
    const packageBytes = result.artifacts?.find(artifact => artifact.name === "package.bin")?.content;
    return {
      diagnostics: result.diagnostics.map(item => browserDiagnostic(item)), ...result.ignored ? { ignored: result.ignored.map(item => browserDiagnostic(item)) } : {},
      packageBytes: packageBytes as Uint8Array | undefined,
      metadata: result.runtimePackage, names: result.names, setups: result.setups, verification: result.verification, rootVerification: result.rootVerification,
      sizes: result.sizes,
    };
  } catch (error) {
    // Not the author's mistake, so not GAME1003: the compiler's own (docs/errors.md#game1099).
    return { diagnostics: [...diagnostics.map(item => browserDiagnostic(item)), {
      category: "error", code: `GAME${internalCode}`, message: internalMessage(error), docs: errorsDocs(internalCode, "GAME"),
    }] };
  }
}

function browserDiagnostic(item: ts.Diagnostic, related = false): BrowserDiagnostic {
  const position = item.file && item.start !== undefined ? item.file.getLineAndCharacterOfPosition(item.start) : undefined;
  return {
    category: item.category === ts.DiagnosticCategory.Error ? "error" : item.category === ts.DiagnosticCategory.Warning ? "warning"
      : item.category === ts.DiagnosticCategory.Message ? "information" : "suggestion",
    code: `${item.source === "GAME" ? "GAME" : "TS"}${item.code}`, message: ts.flattenDiagnosticMessageText(item.messageText, "\n"),
    ...(item.file ? { file: item.file.fileName } : {}),
    ...(position ? { line: position.line + 1, column: position.character + 1 } : {}),
    start: item.start, length: item.length,
    ...(item.relatedInformation?.length ? { related: item.relatedInformation.map(place => browserDiagnostic(place, true)) } : {}),
    ...(!related && errorsDocs(item.code, item.source)
      ? { docs: errorsDocs(item.code, item.source) } : {}),
  };
}

/** TypeScript's own config matcher, supplied with virtual directory entries instead of ts.sys. */
function readVirtualDirectory(files: ReadonlyMap<string, string>, path: string, extensions?: readonly string[],
  excludes?: readonly string[], includes?: readonly string[], depth?: number): string[] {
  // matchFiles is the matcher used by ts.sys.readDirectory. It is exported by the pinned TypeScript runtime,
  // although not part of typescript.d.ts; this one adapter keeps config include/exclude semantics identical.
  const matchFiles = (ts as unknown as { matchFiles: (path: string, extensions: readonly string[] | undefined,
    excludes: readonly string[] | undefined, includes: readonly string[] | undefined, caseSensitive: boolean,
    cwd: string, depth: number | undefined, entries: (path: string) => { files: string[]; directories: string[] },
    realpath: (path: string) => string) => string[] }).matchFiles;
  return matchFiles(path, extensions, excludes, includes, true, "/", depth, directory => {
    const prefix = resolve(directory).replace(/\/$/, "") + "/";
    const direct: string[] = [], directories = new Set<string>();
    for (const file of files.keys()) {
      if (!file.startsWith(prefix)) continue;
      const relative = file.slice(prefix.length), slash = relative.indexOf("/");
      if (slash < 0) direct.push(relative); else directories.add(relative.slice(0, slash));
    }
    return { files: direct.sort(), directories: [...directories].sort() };
  }, file => resolve(file));
}

function browserBundle(files: ReadonlyMap<string, string>, build: NonNullable<BrowserBuildOptions["platform"]>["build"], compilerOptions: ts.CompilerOptions): AdapterPlatform["bundle"] {
  return async (entry, logic, authoring, otherEntries) => {
    const loaded: string[] = [];
    const candidate = (path: string): string | undefined => {
      const extensions = /\.[cm]?js$/.test(path) ? [path.replace(/\.[cm]?js$/, ".ts"), path.replace(/\.[cm]?js$/, ".tsx"), path]
        : [path, `${path}.ts`, `${path}.tsx`, `${path}.js`, `${path}.mjs`, `${path}.json`];
      for (const item of extensions) if (files.has(item) && !item.endsWith(".d.ts")) return item;
      const manifest = files.get(`${path}/package.json`);
      if (manifest) {
        const pkg = JSON.parse(manifest) as { module?: string; main?: string };
        for (const target of [pkg.module, pkg.main]) {
          if (target) { const result = candidate(resolve(path, target)); if (result) return result; }
        }
      }
      for (const extension of [".ts", ".tsx", ".js", ".mjs"]) if (files.has(`${path}/index${extension}`)) return `${path}/index${extension}`;
    };
    const plugin: Plugin = {
      name: "tet-adapter",
      setup(builder) {
        builder.onResolve({ filter: /.*/ }, args => {
          const base = args.resolveDir || dirname(args.importer || entry);
          const target = resolve(base, args.path).replace(/\.js$/, ".d.ts");
          if (authoring.has(target.endsWith(".d.ts") ? target : `${target}.d.ts`)) {
            return { path: "authoring", namespace: "tet-authoring" };
          }
          let path: string | undefined;
          if (args.path.startsWith(".") || args.path.startsWith("/")) path = candidate(resolve(base, args.path));
          else {
            let directory = base;
            while (true) {
              path = candidate(resolve(directory, "node_modules", args.path));
              if (path || directory === "/") break;
              directory = dirname(directory);
            }
          }
          return path ? { path, namespace: "file" } : { errors: [{ text: `Cannot resolve ${args.path} from ${base} in the project files.` }] };
        });
        builder.onLoad({ filter: /.*/, namespace: "tet-authoring" }, () => ({ contents: shim, loader: "js" }));
        builder.onLoad({ filter: /.*/, namespace: "file" }, args => {
          if (logic.has(args.path)) return { errors: [{ text: `${args.path} declares game logic; device adapters may only "import type" from it.` }] };
          const owner = otherEntries.get(args.path);
          if (owner !== undefined) return { errors: [{ text: `${args.path} is the device adapter of class "${owner}"; import shared helpers instead.` }] };
          const contents = files.get(args.path)!;
          const errors = synchronousOnly(args.path, contents);
          if (errors.length) return { errors };
          loaded.push(args.path);
          return { contents, loader: extname(args.path).replace(/^\.[mc]?/, "") as "ts" | "tsx" | "js" | "jsx" | "json", resolveDir: dirname(args.path) };
        });
      },
    };
    const result = await build({
      entryPoints: [entry], tsconfigRaw: { compilerOptions: { alwaysStrict: compilerOptions.alwaysStrict ?? compilerOptions.strict ?? false } },
      bundle: true, format: "iife", platform: "neutral", mainFields: ["module", "main"],
      write: false, metafile: true, logLevel: "silent", target: "esnext", charset: "utf8", plugins: [plugin], absWorkingDir: dirname(entry),
    });
    return { code: result.outputFiles![0].text, inputs: loaded };
  };
}

/** Loads a bundle once in a disposable worker, for CPU isolation and a real timeout (`probeVerdict`). */
export function probeBrowserAdapter(code: string, timeoutMs = 1000, events?: readonly string[],
  uses?: readonly ContextUse[]): Promise<string | undefined> {
  const workerSource = `var adapterGame = ${adapterGame};
  onmessage = function (event) {
    var send = postMessage.bind(self);
    var push = Function.prototype.call.bind(Array.prototype.push);
    var nonce = event.data.nonce;
    var calls = [];
    var binding = new Proxy({}, { get: function (_, name) { return function () {
      if (name === "game") return adapterGame(String(arguments[0]), binding);
      push(calls, String(name));
      var type = typeof arguments[0];
      if (type !== "function" && (name === "renderer" || name === "poller" || (name === "adapter" && (type !== "object" || !arguments[0])))) push(calls, String(name) + " without a function");
      else if (name === "adapter") for (var event in arguments[0]) push(calls, "on " + event);
      if (name === "renderer") {
        var context = arguments[2] === undefined ? {} : arguments[2];
        try { push(calls, "context " + JSON.stringify(context)); } catch (error) { push(calls, "context null"); }
      }
    }; } });
    try {
      new Function("__mjaculusModules", event.data.code)({ "tet-bayou": binding });
      send({ nonce: nonce, calls: calls });
    } catch (error) { send({ nonce: nonce, result: "loading failed: " + (error && error.message || String(error)) }); }
  };`;
  return new Promise(resolveProbe => {
    const url = URL.createObjectURL(new Blob([workerSource], { type: "text/javascript" }));
    let worker: Worker;
    try { worker = new Worker(url); }
    catch (error) { URL.revokeObjectURL(url); throw error; }
    const nonce = crypto.getRandomValues(new Uint32Array(4)).join("-"); // randomUUID wants a secure context.
    const finish = (result?: string): void => { clearTimeout(timer); worker.terminate(); URL.revokeObjectURL(url); resolveProbe(result); };
    const timer = setTimeout(() => finish(`loading failed: device adapter exceeded ${timeoutMs} ms`), timeoutMs);
    worker.onmessage = event => {
      if (event.data?.nonce !== nonce) return;
      finish(typeof event.data.result === "string" ? event.data.result
        : probeVerdict(Array.isArray(event.data.calls) ? event.data.calls.map(String) : [], events, uses));
    };
    worker.onerror = event => finish(`loading failed: ${event.message}`);
    worker.postMessage({ code, nonce });
  });
}

let initialization: Promise<void> | undefined;
let bundlerInitialization: Promise<void> | undefined;
/**
 * Initialize once in the compiler worker, with what it would otherwise load: that worker runs a project's code and reaches
 * no network. Z3 requires COOP/COEP.
 */
export function initializeBrowserCompiler(assets: { esbuildWasm: ArrayBuffer; z3Script: string; z3Wasm: ArrayBuffer }): Promise<void> {
  return initialization ??= (async () => {
    if (!globalThis.crossOriginIsolated) throw Error("Browser verification requires cross-origin isolation (COOP: same-origin; COEP: require-corp).");
    const esbuild = await import("esbuild-wasm");
    const wasmModule = await WebAssembly.compile(assets.esbuildWasm);
    await (bundlerInitialization ??= esbuild.initialize({ wasmModule, worker: false })
      .catch(error => { bundlerInitialization = undefined; throw error; }));
    // Emscripten's distribution is a classic script, which its threads load again.
    const globals = globalThis as typeof globalThis & { initZ3: unknown; global?: typeof globalThis };
    // z3-solver's browser wrapper reads global.initZ3, while workers expose globalThis.
    globals.global ??= globalThis;
    globals.initZ3 = new Function(`${assets.z3Script}\nreturn initZ3;`)();
    await initializeVerification({
      mainScriptUrlOrBlob: new Blob([assets.z3Script], { type: "text/javascript" }), wasmBinary: assets.z3Wasm,
    });
  })().catch(error => { initialization = undefined; throw error; });
}
