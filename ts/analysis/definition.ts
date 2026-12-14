import ts from "typescript";
import type { BuildOptions, BuildResult, Plugin } from "esbuild";
import { callOf, createAuthoring, decidedAt, decidedMessage, refOf, siteError, type Call, type Trace } from "./authoring.js";
import { closureName, conditionName, loopName, rewriteClosures, topLevelName, type Closure } from "./closures.js";
import { InvalidDefinition, Refusals } from "./game-model.js";
import { dirname, extname, resolve } from "./virtual-path.js";

// Runs a game's definition (docs/compiler.md): esbuild bundles the project's root files
// from the type-checked program's sources, with imports of the authoring declarations resolved to the authoring
// library (authoring.ts), and the bundle runs once. What it built is the trace; each call's site maps through the
// bundle's source map back to the call in the TypeScript source, where diagnostics point. Uses no Node API: the
// filesystem build passes Node's esbuild, Studio's worker esbuild-wasm.

/** esbuild's `build`, from Node's esbuild or esbuild-wasm. */
export type Bundler = (options: BuildOptions) => Promise<BuildResult>;

/**
 * One step from a call to a part of it: an argument, a property of an object, an element of an array, the receiver, the
 * object a property is read from (`card` of `card.state`), or what a callback returns (an encounter's action).
 */
export type Step = { arg: number } | { key: string } | { index: number } | { owner: true } | { object: true } | { body: true };
/** Where a value was given: in `call` (or at `site`, a stack taken by the library, or from `start`, a root's export), along `path`. */
export interface Loc { call?: Call; site?: Error; start?: ts.Node; path: readonly Step[] }
/** A value of the definition and where the source gives it. */
export interface Expr { value: unknown; at: Loc }

export interface Root {
  file: ts.SourceFile;
  /** The module's exports. */
  exports: Readonly<Record<string, unknown>>;
  /** Its `export default` statement, where package-wide diagnostics point. */
  statement?: ts.ExportAssignment;
}

export interface Definition {
  program: ts.Program;
  roots: readonly Root[];
  trace: Trace;
  /** The source node of a call or a part of one; the first root's default export when the call cannot be placed. */
  node(where: Loc | Call): ts.Node;
  /** Where a function is written, with the enclosing locals it names. */
  closure(value: unknown): Closure | undefined;
  /** Reads a top-level variable of `file`, as it is after the run. */
  topLevel(file: ts.SourceFile, name: string): unknown;
  /** The calls of the definition's own functions that led to a call, innermost first: none for a top-level call. */
  callers(where: Loc | Call): ts.Node[];
}

const bundleName = "tet-definition.js";
const globalName = "__tetDefinition";
const libraryName = "__tetAuthoring";
const framePattern = new RegExp(`${bundleName.replace(".", "\\.")}:(\\d+):(\\d+)`);
/** What the frames of related information say. */
export const callerMessage = "Called from here.";

/** A location at a stack the library took, along `path`. */
export function locAt(site: Error, path: readonly Step[] = []): Loc {
  return { site, path };
}

/** Bundles and runs the program's root files once. */
export async function runDefinition(program: ts.Program, authoringFiles: readonly string[], build: Bundler): Promise<Definition> {
  const sources = new Map(program.getSourceFiles()
    .filter(file => !file.isDeclarationFile && !program.isSourceFileFromExternalLibrary(file))
    .map(file => [resolve(file.fileName), file]));
  const authoring = new Set(authoringFiles.map(file => resolve(file)));
  const checker = program.getTypeChecker();
  // What the scan cannot tell by type, the run tests: each condition whose value may be a framework one.
  const conditions = refuseRuntimeConditions([...sources.values()], checker, authoring);
  // A file that only registers a device adapter is not part of the definition: the adapter is bundled on its own.
  const rootFiles = program.getRootFileNames().map(name => sources.get(resolve(name)))
    .filter(file => file !== undefined && !adapterOnly(file, checker, authoring)) as ts.SourceFile[];
  const fallback = rootFiles[0] ?? [...sources.values()][0];
  if (!fallback) throw new Error("The project has no TypeScript game source.");
  const { api, trace, runCallbacks, running, close, decide, decided } = createAuthoring();

  const functions: ts.Node[] = [], loops: ts.Node[] = [];
  const closures = new WeakMap<object, Closure>();
  const rewritten = new Map([...sources].map(([path, file]) => [path, rewriteClosures(file, path, checker, functions, conditions, loops)]));
  const variables = new Map<string, Record<string, () => unknown>>();

  const candidate = (path: string): string | undefined => {
    const stem = path.replace(/\.([cm]?)js(x?)$/, "");
    const options = path === stem ? [path, `${path}.ts`, `${path}.tsx`, `${path}/index.ts`]
      : [path, ...[".ts", ".tsx", ".mts", ".cts"].map(extension => stem + extension)];
    return options.find(option => sources.has(option));
  };
  const plugin: Plugin = {
    name: "tet-definition",
    setup(builder) {
      builder.onResolve({ filter: /.*/ }, args => {
        if (args.kind === "entry-point") return { path: "entry", namespace: "tet-entry" };
        const target = resolve(args.resolveDir || "/", args.path);
        const declaration = target.replace(/\.js$/, ".d.ts");
        if (authoring.has(declaration.endsWith(".d.ts") ? declaration : `${declaration}.d.ts`)) {
          return { path: "authoring", namespace: "tet-authoring" };
        }
        const path = args.path.startsWith(".") || args.path.startsWith("/") ? candidate(target) : undefined;
        return path ? { path, namespace: "file" }
          : { errors: [{ text: `Cannot resolve ${args.path}: a game definition imports only its own project's sources and the authoring API.` }] };
      });
      builder.onLoad({ filter: /.*/, namespace: "tet-entry" }, () => ({
        contents: rootFiles.map((file, index) => `import * as root${index} from ${JSON.stringify(resolve(file.fileName))};\n`).join("") +
          `export const roots = [${rootFiles.map((_, index) => `root${index}`).join(", ")}];\n`,
        loader: "js", resolveDir: "/",
      }));
      builder.onLoad({ filter: /.*/, namespace: "tet-authoring" }, () => ({
        contents: Object.keys(api).map(name => `export const ${name} = ${libraryName}.${name};\n`).join(""), loader: "js",
      }));
      builder.onLoad({ filter: /.*/, namespace: "file" }, args => ({
        contents: rewritten.get(args.path)!.text, resolveDir: dirname(args.path),
        loader: /^\.[cm]?tsx?$/.test(extname(args.path)) ? (extname(args.path).endsWith("x") ? "tsx" : "ts")
          : extname(args.path).endsWith("x") ? "jsx" : "js",
      }));
    },
  };
  const options = program.getCompilerOptions();
  let output: BuildResult;
  try {
    output = await build({
      entryPoints: ["entry"], bundle: true, format: "iife", globalName, platform: "neutral", target: "esnext",
      write: false, sourcemap: "external", outfile: `/${bundleName}`, logLevel: "silent", charset: "utf8", plugins: [plugin],
      tsconfigRaw: { compilerOptions: { alwaysStrict: options.alwaysStrict ?? options.strict ?? false } },
    });
  } catch (error) {
    const errors = (error as { errors?: { text: string; location?: { file: string; line: number; column: number } | null }[] }).errors;
    const messages = errors?.map(item => item.text) ?? [String(error)];
    const location = errors?.find(item => item.location)?.location;
    const file = location && sources.get(resolve("/", location.file));
    const at = file && location.line >= 1 && location.line <= file.getLineStarts().length
      ? nodeAt(file, file.getPositionOfLineAndCharacter(location.line - 1, 0) + location.column) : undefined;
    throw new InvalidDefinition(at ?? exportStatement(fallback) ?? fallback, `The game definition does not bundle: ${messages.join("; ")}`);
  }
  const map = JSON.parse(output.outputFiles!.find(file => file.path.endsWith(".map"))!.text) as { sources: string[]; mappings: string };
  const lines = decodeMappings(map.mappings);
  /** The source position of a place in the bundle (both 0-based). */
  const sourceOf = (line: number, column: number) => {
    const segment = lines[line]?.filter(item => item[0] <= column).pop();
    const path = segment && resolve("/", map.sources[segment[1]]);
    const file = path ? sources.get(path) : undefined;
    return segment && path && file ? { file, position: rewritten.get(path)!.original(segment[2], segment[3]) } : undefined;
  };
  const code = withLexicalDeclarations(output.outputFiles!.find(file => file.path.endsWith(".js"))!.text, sourceOf);
  const shadows = deterministicGlobals();
  // `Boolean` as a function (`[x].filter(Boolean)`) refuses a framework value as the wrapped conditions do.
  shadows.Boolean = new Proxy(Boolean, { apply: (target, self, args: unknown[]) => {
    decide(args[0]);
    return Reflect.apply(target, self, args);
  } });
  const parameters = [libraryName, closureName, topLevelName, conditionName, loopName, ...Object.keys(shadows)];
  const offset = lineOffset(parameters);

  const calls = new Map<Call, ts.Node>();
  const roots: Root[] = [];
  /** The source position of a bundle frame. */
  const position = (frame: { line: number; column: number }) => sourceOf(frame.line - offset - 1, frame.column - 1);
  const located = (site: Error): ts.Node | undefined => {
    const at = framesOf(site).map(position)[0];
    return at && callAt(at.file, at.position);
  };
  const callersOf = (site: Error): ts.Node[] => framesOf(site).slice(1).flatMap(frame => {
    const at = position(frame);
    const call = at && callAt(at.file, at.position, true);
    return call ? [call] : [];
  });
  const siteOf = (where: Loc | Call) => "args" in where ? where.site : where.call?.site ?? where.site;
  const follow = constInitializer(checker);
  const definition: Definition = {
    program, roots, trace,
    closure: value => typeof value === "function" ? closures.get(value) : undefined,
    topLevel: (file, name) => variables.get(resolve(file.fileName))?.[name]?.(),
    node(where) {
      const call = "args" in where ? where : where.call;
      const path = "args" in where ? [] : where.path;
      const loc = "args" in where ? undefined : where;
      let node: ts.Node | undefined = call ? calls.get(call) : loc?.site ? located(loc.site) : loc?.start;
      if (call && !node) {
        node = located(call.site);
        if (node) calls.set(call, node);
      }
      if (!node) return roots[0]?.statement ?? exportStatement(fallback) ?? fallback;
      for (const step of path) {
        const next = stepInto(follow(node), step);
        if (!next) break;
        node = next;
      }
      return node;
    },
    callers(where) {
      const site = siteOf(where);
      return site ? callersOf(site) : [];
    },
  };

  // The definition runs against shadowed clocks and randomness, and what it changes in the realm it shares is put back:
  // Error's stack settings, and the built-in prototypes, which it must not change.
  const errorClass = Error as { stackTraceLimit?: number; prepareStackTrace?: unknown };
  const stackSettings = { limit: errorClass.stackTraceLimit, prepare: errorClass.prepareStackTrace };
  // Its locale methods refuse while it runs (`localeFree`), which the snapshot takes as they are then.
  const restoreLocale = localeFree();
  const builtins = snapshotBuiltins();
  let result: { roots: Record<string, unknown>[] } | undefined;
  let failure: { error: unknown } | undefined;
  // The passes of its loops, all together, up to `maxLoopPasses`; the loop that passed it, which stays refused even if the
  // definition catches what it throws.
  let passes = 0, endless: { loop: number; site: Error } | undefined;
  const pass = (loop: number) => {
    if (++passes <= maxLoopPasses && !endless) return;
    endless ??= { loop, site: siteError() };
    throw new Error("the game definition does not finish");
  };
  try {
    result = new Function(...parameters, `${code}\n//# sourceURL=${bundleName}\nreturn ${globalName};`)(api,
      (index: number, value: object, read: Closure["read"]) => {
        closures.set(value, { node: functions[index], read });
        return value;
      }, (path: string, readers: Record<string, () => unknown>) => { variables.set(path, readers); },
      (value: unknown, index: number) => {
        decide(value, index);
        return value;
      }, pass, ...Object.values(shadows));
    runCallbacks();
  } catch (error) {
    failure = { error };
  } finally {
    close();
    errorClass.stackTraceLimit = stackSettings.limit;
    errorClass.prepareStackTrace = stackSettings.prepare;
  }
  const changed = restoreBuiltins(builtins);
  restoreLocale();
  if (endless) {
    throw new InvalidDefinition(loops[endless.loop], `The game definition does not finish: its loops passed ${maxLoopPasses} ` +
      "times, and this one went on. A definition runs once, in the build; what runs on the devices goes in rules or run().",
      undefined, callersOf(endless.site));
  }
  // A decision on a framework value, also one the definition caught, is refused where it was made: a wrapped condition,
  // else the code that turned the value into a primitive or called Boolean.
  const first = decided[0];
  if (first) {
    const index = decidedAt(first) ?? -1;
    const at = index >= 0 ? conditions[index] : located(first) ?? exportStatement(fallback) ?? fallback;
    throw new InvalidDefinition(at, decidedMessage, undefined, callersOf(first));
  }
  if (failure) {
    const { error } = failure;
    const thrown = error instanceof Error ? error : new Error(String(error));
    // An encounter's callback runs after the definition, so its stack lacks where the encounter was registered.
    const encounter = running();
    const hint = encounter ? " (this function runs once, in the build: code that runs on the devices goes in run())" : "";
    const site = encounter ? { stack: `${stackOf(thrown)}\n${stackOf(encounter.site)}` } as Error : thrown;
    throw new InvalidDefinition(located(site) ?? exportStatement(fallback) ?? fallback,
      `Running the game definition failed: ${error instanceof Error ? error.message : String(error)}${hint}`, undefined, callersOf(site));
  }
  if (changed.length) {
    throw new InvalidDefinition(exportStatement(fallback) ?? fallback, `The game definition changed ${changed.join(", ")}: a ` +
      "definition must not change built-in objects, which the build shares with everything else it runs.");
  }
  // A definition runs synchronously: what a promise callback or a timer declares afterwards is refused.
  await new Promise(resolve => setTimeout(resolve, 0));
  if (trace.late.length) {
    throw new InvalidDefinition(definition.node(trace.late[0]), "The game definition called this after it returned: a definition " +
      "runs synchronously, so a promise callback or a timer cannot declare anything.");
  }
  rootFiles.forEach((file, index) => roots.push({ file, exports: result!.roots[index], statement: exportStatement(file) }));
  // Roots with a default export first: the package's.
  roots.sort((a, b) => Number("default" in b.exports) - Number("default" in a.exports));
  return definition;
}

function exportStatement(file: ts.SourceFile): ts.ExportAssignment | undefined {
  return file.statements.find((statement): statement is ts.ExportAssignment =>
    ts.isExportAssignment(statement) && !statement.isExportEquals);
}

/** An error's stack; none when reading it fails. */
function stackOf(error: Error): string {
  try {
    return String(error.stack ?? "");
  } catch {
    return "";
  }
}

/** The bundle's lines and columns (1-based) in a stack: the frames of the game's code, innermost first. */
function framesOf(error: Error): { line: number; column: number }[] {
  return stackOf(error).split("\n").flatMap(line => {
    const match = framePattern.exec(line);
    return match ? [{ line: Number(match[1]), column: Number(match[2]) }] : [];
  });
}

/** How many lines `new Function` puts before its body, with the run's parameters. */
function lineOffset(parameters: readonly string[]): number {
  const stack = new Function(...parameters, `return new Error().stack;\n//# sourceURL=${bundleName}`)() as string;
  return (framesOf({ stack } as Error)[0]?.line ?? 1) - 1;
}

/** An error saying the definition used `what`, which would make it build differently each time. */
function nondeterministic(what: string): Error {
  const error = siteError();
  error.message = `a game definition must be deterministic: it cannot use ${what}.`;
  return error;
}

/**
 * How many passes of its loops a definition may make, all together, before the build takes it for one that does not
 * finish: counted, not timed, so that a definition builds alike on every machine (docs/compiler.md#running-the-definition).
 */
export const maxLoopPasses = 10_000_000;

/** The globals of the language itself, which `globalThis` gives a definition: none differs between machines. */
const standardGlobals = new Set(("Object Function Array Number parseFloat parseInt Infinity NaN undefined Boolean String " +
  "Symbol Date Promise RegExp Error AggregateError EvalError RangeError ReferenceError SyntaxError TypeError URIError " +
  "globalThis JSON Math ArrayBuffer SharedArrayBuffer Atomics Uint8Array Int8Array Uint16Array Int16Array Uint32Array " +
  "Int32Array Float32Array Float64Array Uint8ClampedArray BigUint64Array BigInt64Array DataView Map BigInt Set WeakMap " +
  "WeakSet Proxy Reflect WeakRef FinalizationRegistry Iterator decodeURI decodeURIComponent encodeURI encodeURIComponent " +
  "isFinite isNaN setTimeout clearTimeout queueMicrotask").split(" "));

/**
 * What the definition sees for what differs between machines and runs: `Math` without `random`; `Date` without the
 * current time (`Date.now()`, `new Date()` and `Date()` throw), which reads a date from its parts or a number in UTC,
 * whatever the machine's time zone, and refuses to read one from a string; `performance`, `crypto`, `Intl`, `fetch`,
 * and the host's `process`, `require`, `Buffer`, `navigator`, `location`, `self`, `window` and `global`, which throw on
 * use; and a `globalThis` with only the language's own globals. Each is a parameter of the function the bundle runs
 * in, shadowing the global. A definition that makes code of a string (`Function`, `eval`) still reaches the real ones.
 */
function deterministicGlobals(): Record<string, unknown> {
  const math = Object.create(Object.getPrototypeOf(Math), Object.getOwnPropertyDescriptors(Math));
  math.random = () => { throw nondeterministic("Math.random()"); };
  const RealDate = Date;
  const ClocklessDate = function (this: unknown, ...args: unknown[]) {
    if (!new.target || !args.length) throw nondeterministic(new.target ? "new Date()" : "Date()");
    if (args.some(item => typeof item === "string")) throw nondeterministic("a date read from a string, in the machine's time zone");
    const time = args.length > 1 ? RealDate.UTC(...args as [number, number]) : args[0];
    return Reflect.construct(RealDate, [time], new.target);
  } as unknown as DateConstructor;
  // Its dates read and write in UTC: the machine's time zone is not the device's.
  const utc: PropertyDescriptorMap = { getTimezoneOffset: { value: () => 0 } };
  for (const part of ["FullYear", "Month", "Date", "Day", "Hours", "Minutes", "Seconds", "Milliseconds"]) {
    const prototype = RealDate.prototype as unknown as Record<string, unknown>;
    utc[`get${part}`] = { value: prototype[`getUTC${part}`] };
    if (part !== "Day") utc[`set${part}`] = { value: prototype[`setUTC${part}`] };
  }
  for (const name of ["toString", "toDateString", "toTimeString"]) utc[name] = { value: RealDate.prototype.toUTCString };
  for (const name of ["toLocaleString", "toLocaleDateString", "toLocaleTimeString"]) {
    utc[name] = { value: () => { throw nondeterministic(`Date's ${name}()`); } };
  }
  Object.defineProperties(ClocklessDate, {
    prototype: { value: Object.create(RealDate.prototype, utc) },
    now: { value: () => { throw nondeterministic("Date.now()"); } },
    parse: { value: () => { throw nondeterministic("Date.parse(), in the machine's time zone"); } }, UTC: { value: RealDate.UTC },
  });
  const refusing = (name: string) => new Proxy({}, { get: (_, key) => { throw nondeterministic(`${name}.${String(key)}`); } });
  const shadows: Record<string, unknown> = {
    Math: Object.freeze(math), Date: ClocklessDate, performance: refusing("performance"), crypto: refusing("crypto"),
    Intl: refusing("Intl"), fetch: refusing("fetch"),
  };
  for (const name of ["process", "require", "Buffer", "navigator", "location", "self", "window", "global"]) {
    shadows[name] = refusing(name);
  }
  const real = globalThis as unknown as Record<string, unknown>;
  const global: object = new Proxy(Object.create(null), {
    get: (_, key) => {
      if (key === "globalThis") return global;
      if (typeof key === "string" && Object.hasOwn(shadows, key)) return shadows[key];
      if (typeof key === "string" && standardGlobals.has(key)) return real[key];
      throw nondeterministic(`globalThis.${String(key)}`);
    },
    has: (_, key) => typeof key === "string" && (standardGlobals.has(key) || Object.hasOwn(shadows, key)),
    set: (_, key) => { throw nondeterministic(`a global of its own (globalThis.${String(key)})`); },
  });
  shadows.globalThis = global;
  return shadows;
}

/**
 * Makes the methods that read the machine's language and region refuse, as `nondeterministic`, until the result is called:
 * a number's, an array's and a string's `toLocaleString`, a string's `localeCompare` and `toLocaleUpperCase` and
 * `toLocaleLowerCase`. The definition runs synchronously, so nothing else runs meanwhile.
 */
function localeFree(): () => void {
  const methods: [Record<string, unknown>, string][] = [
    [Number.prototype as unknown as Record<string, unknown>, "toLocaleString"],
    [Array.prototype as unknown as Record<string, unknown>, "toLocaleString"],
    [BigInt.prototype as unknown as Record<string, unknown>, "toLocaleString"],
    ...["localeCompare", "toLocaleUpperCase", "toLocaleLowerCase"].map(name =>
      [String.prototype as unknown as Record<string, unknown>, name] as [Record<string, unknown>, string]),
  ];
  const before = methods.map(([object, name]) => Reflect.getOwnPropertyDescriptor(object, name)!);
  for (const [object, name] of methods) {
    Reflect.defineProperty(object, name, { value: () => { throw nondeterministic(`${name}()`); }, writable: true, configurable: true });
  }
  return () => methods.forEach(([object, name], index) => Reflect.defineProperty(object, name, before[index]));
}

/** The built-in objects whose own properties a definition must leave as they were. */
const builtinObjects: readonly [string, object][] = [
  ["Object.prototype", Object.prototype], ["Array.prototype", Array.prototype], ["Function.prototype", Function.prototype],
  ["String.prototype", String.prototype], ["Number.prototype", Number.prototype], ["Boolean.prototype", Boolean.prototype],
  ["Symbol.prototype", Symbol.prototype], ["BigInt.prototype", BigInt.prototype], ["RegExp.prototype", RegExp.prototype],
  ["Promise.prototype", Promise.prototype], ["Map.prototype", Map.prototype], ["Set.prototype", Set.prototype],
  ["Error.prototype", Error.prototype], ["Object", Object], ["Array", Array], ["JSON", JSON], ["Math", Math],
  ["Reflect", Reflect], ["Promise", Promise],
];
type Snapshot = Map<object, Map<PropertyKey, PropertyDescriptor>>;

function snapshotBuiltins(): Snapshot {
  return new Map(builtinObjects.map(([, object]) => [object,
    new Map(Reflect.ownKeys(object).map(key => [key, Reflect.getOwnPropertyDescriptor(object, key)!]))]));
}

/** Puts the built-in objects' properties back as `before` has them; what had changed, by name. */
function restoreBuiltins(before: Snapshot): string[] {
  const changed: string[] = [];
  const same = (a: PropertyDescriptor | undefined, b: PropertyDescriptor | undefined) => !!a && !!b && a.value === b.value &&
    a.get === b.get && a.set === b.set && a.writable === b.writable && a.enumerable === b.enumerable && a.configurable === b.configurable;
  for (const [name, object] of builtinObjects) {
    const properties = before.get(object)!;
    for (const key of new Set([...Reflect.ownKeys(object), ...properties.keys()])) {
      const old = properties.get(key);
      if (same(old, Reflect.getOwnPropertyDescriptor(object, key))) continue;
      changed.push(`${name}.${String(key)}`);
      try {
        if (old) Reflect.defineProperty(object, key, old);
        else Reflect.deleteProperty(object, key);
      } catch {
        // A frozen or non-configurable change stays; the build is refused all the same.
      }
    }
  }
  return changed;
}

/** Why `&&`, `||` or `??` on a framework value is refused, and what to write instead. */
function logicalAdvice(operator: ts.SyntaxKind): string {
  const text = ts.tokenToString(operator);
  const when = `\`${text}\` on a test or value of the game is decided once, when the build runs the definition, never on the device. `;
  if (operator === ts.SyntaxKind.AmpersandAmpersandToken || operator === ts.SyntaxKind.AmpersandAmpersandEqualsToken) {
    return when + "For a rule that needs both tests, write all(a, b).";
  }
  if (operator === ts.SyntaxKind.BarBarToken || operator === ts.SyntaxKind.BarBarEqualsToken) {
    return when + "For a rule that runs when either test holds, give it an arm for each with guards().";
  }
  return when + "A value of the game is never null or undefined: use it as it is.";
}

/**
 * Refuses JavaScript that decides on a framework value, anywhere in the project's sources: `&&`, `||` and `??` (and their
 * assignments), the condition of an `if`, `?:`, `while`, `do` or `for`, a prefix operator such as `!`, an equality or
 * ordering comparison, a `switch` and its cases, and a template string. A predicate, action or handle is an object, so
 * each would take one way when the definition runs, whatever the game's state, and the build would never see the other.
 * Found by type, so a const, a helper or a callback cannot hide it. A comparison with `undefined` or `null` is allowed:
 * it asks whether a helper was given a value; so is an equality between two device classes (or the game), a choice the
 * build makes. A function in `run(...)` is a JS callback, which runs on the devices: what it uses of the framework,
 * callbacks.ts refuses. Every refusal is reported, up to `maxRefusals`.
 *
 * A value typed `any`, `unknown`, `object` or by an unconstrained type parameter may hold a framework value the types do
 * not show: such a condition (or `!` operand, or left side of `&&`, `||` or `??`, or `switch` subject or case) is returned,
 * for the run to test (closures.ts wraps it). Where such a value is compared, or turned into a string, the run refuses
 * it as it converts it (authoring.ts).
 */
function refuseRuntimeConditions(files: readonly ts.SourceFile[], checker: ts.TypeChecker, authoring: ReadonlySet<string>): ts.Expression[] {
  const logical = new Set([ts.SyntaxKind.AmpersandAmpersandToken, ts.SyntaxKind.BarBarToken, ts.SyntaxKind.QuestionQuestionToken,
    ts.SyntaxKind.AmpersandAmpersandEqualsToken, ts.SyntaxKind.BarBarEqualsToken, ts.SyntaxKind.QuestionQuestionEqualsToken]);
  const equality = new Set([ts.SyntaxKind.EqualsEqualsToken, ts.SyntaxKind.EqualsEqualsEqualsToken,
    ts.SyntaxKind.ExclamationEqualsToken, ts.SyntaxKind.ExclamationEqualsEqualsToken]);
  const ordering = new Set([ts.SyntaxKind.LessThanToken, ts.SyntaxKind.LessThanEqualsToken, ts.SyntaxKind.GreaterThanToken,
    ts.SyntaxKind.GreaterThanEqualsToken]);
  const declared = (declaration: ts.Declaration) => authoring.has(resolve(declaration.getSourceFile().fileName));
  const brandOf = (declaration: ts.Declaration) => {
    const name = ts.getNameOfDeclaration(declaration);
    return name && ts.isComputedPropertyName(name) && ts.isIdentifier(name.expression) && declared(declaration)
      ? name.expression.text : undefined;
  };
  // A framework value's type carries one of authoring.d.ts's brands; a device id is a number, and stays one.
  const branded = (declaration: ts.Declaration) => {
    const brand = brandOf(declaration);
    return !!brand && brand !== "deviceIdBrand";
  };
  // The neighbor of an encounter's callback, which is not the class it meets, carries no brand.
  const party = (symbol: ts.Symbol | undefined) =>
    !!symbol && (symbol.name === "Met" || symbol.name === "Left") && !!symbol.declarations?.some(declared);
  const framework = (type: ts.Type): boolean => type.isUnionOrIntersection() ? type.types.some(framework)
    : party(type.symbol) || checker.getPropertiesOfType(type).some(property => property.declarations?.some(branded));
  const isFramework = (node: ts.Expression) => framework(checker.getTypeAtLocation(node));
  // A device class or the game: comparing two of them chooses between declarations, not between states.
  const declaration = (type: ts.Type): boolean => type.isUnion() ? type.types.every(declaration)
    : checker.getPropertiesOfType(type).some(property => property.declarations?.some(item =>
      brandOf(item) === "classTypingBrand" || brandOf(item) === "gameTypingBrand"));
  const isDeclaration = (node: ts.Expression) => declaration(checker.getTypeAtLocation(node));
  // A type that may hold a framework value its declaration does not show.
  const opaque = (type: ts.Type): boolean => {
    if (type.flags & (ts.TypeFlags.Any | ts.TypeFlags.Unknown | ts.TypeFlags.NonPrimitive)) return true;
    if (type.flags & ts.TypeFlags.TypeParameter) {
      const constraint = checker.getBaseConstraintOfType(type);
      return !constraint || constraint === type || opaque(constraint);
    }
    if (type.isUnion()) return type.types.some(opaque);
    if (type.isIntersection()) return type.types.every(opaque);
    return false;
  };
  const absent = (input: ts.Expression) => {
    const node = unwrap(input);
    return node.kind === ts.SyntaxKind.NullKeyword || (ts.isIdentifier(node) && node.text === "undefined");
  };
  /** The expression whose truthiness or identity `node` decides on, if any. */
  const tested = (node: ts.Node): ts.Expression[] => {
    if (ts.isIfStatement(node) || ts.isWhileStatement(node) || ts.isDoStatement(node) || ts.isSwitchStatement(node) ||
      ts.isCaseClause(node)) return [node.expression];
    if (ts.isConditionalExpression(node)) return [node.condition];
    if (ts.isForStatement(node)) return node.condition ? [node.condition] : [];
    if (ts.isPrefixUnaryExpression(node) && node.operator === ts.SyntaxKind.ExclamationToken) return [node.operand];
    if (ts.isBinaryExpression(node) && [ts.SyntaxKind.AmpersandAmpersandToken, ts.SyntaxKind.BarBarToken,
      ts.SyntaxKind.QuestionQuestionToken].includes(node.operatorToken.kind)) return [node.left];
    return [];
  };
  /** The part of `node` that decides on a framework value. */
  const decision = (node: ts.Node): ts.Node | undefined => {
    const condition = ts.isIfStatement(node) || ts.isWhileStatement(node) || ts.isDoStatement(node) || ts.isSwitchStatement(node) ||
      ts.isCaseClause(node) || ts.isTemplateSpan(node) ? node.expression
      : ts.isConditionalExpression(node) || ts.isForStatement(node) ? node.condition : undefined;
    if (condition) return isFramework(condition) ? condition : undefined;
    if (ts.isPrefixUnaryExpression(node)) return isFramework(node.operand) ? node : undefined;
    if (!ts.isBinaryExpression(node)) return;
    const operator = node.operatorToken.kind;
    if (!ordering.has(operator) && !(equality.has(operator) && !absent(node.left) && !absent(node.right))) return;
    if (equality.has(operator) && isDeclaration(node.left) && isDeclaration(node.right)) return;
    return isFramework(node.left) || isFramework(node.right) ? node : undefined;
  };
  /** A function written in `run(...)`. */
  const isCallback = (node: ts.Node) => {
    if (!ts.isArrowFunction(node) && !ts.isFunctionExpression(node)) return false;
    let called = node.parent;
    while (ts.isParenthesizedExpression(called)) called = called.parent;
    const callee = ts.isCallExpression(called) ? checker.getResolvedSignature(called)?.declaration : undefined;
    return !!callee && declared(callee) && ts.isFunctionDeclaration(callee) && callee.name?.text === "run";
  };
  const refusals = new Refusals();
  const conditions: ts.Expression[] = [];
  // What is refused is not looked into again: the code around it and beside it is.
  const refused = new Set<ts.Node>();
  const refuse = (node: ts.Node, message: string) => {
    refused.add(node);
    refusals.attempt(() => { throw new InvalidDefinition(node, message); });
  };
  const visit = (node: ts.Node): void => {
    if (isCallback(node) || refused.has(node)) return;
    if (ts.isBinaryExpression(node) && logical.has(node.operatorToken.kind) && (isFramework(node.left) || isFramework(node.right))) {
      return refuse(node, logicalAdvice(node.operatorToken.kind));
    }
    const decided = decision(node);
    if (decided) {
      refuse(decided, decidedMessage);
      if (decided === node) return;
    } else conditions.push(...tested(node).filter(item => opaque(checker.getTypeAtLocation(item))));
    ts.forEachChild(node, visit);
  };
  for (const file of files) visit(file);
  refusals.checkpoint();
  return conditions;
}

/**
 * The bundle with each module's top-level `const`, `let` and class a `let` again: esbuild makes them `var` to bundle them,
 * so that one read too early would be `undefined` instead of the error JavaScript gives. Both words are as long, so the
 * source map holds.
 */
function withLexicalDeclarations(code: string,
  sourceOf: (line: number, column: number) => { file: ts.SourceFile; position: number } | undefined): string {
  const bundle = ts.createSourceFile(bundleName, code, ts.ScriptTarget.ESNext, true, ts.ScriptKind.JS);
  const lexical = (statement: ts.Statement): boolean => {
    if (!ts.isVariableStatement(statement) || statement.declarationList.flags & ts.NodeFlags.BlockScoped) return false;
    const { line, character } = bundle.getLineAndCharacterOfPosition(statement.getStart(bundle));
    const at = sourceOf(line, character);
    let node = at && nodeAt(at.file, at.position);
    while (node && !ts.isStatement(node)) node = node.parent;
    // Not an enum, which esbuild's output reads while it declares it.
    return !!node && (ts.isClassDeclaration(node) ||
      (ts.isVariableStatement(node) && !!(node.declarationList.flags & ts.NodeFlags.BlockScoped)));
  };
  let result = code;
  const visit = (node: ts.Node): void => {
    // The modules' statements are those of the bundle's one wrapping function.
    if (!ts.isArrowFunction(node)) return ts.forEachChild(node, visit);
    if (!ts.isBlock(node.body)) return;
    for (const statement of node.body.statements.filter(lexical)) {
      const start = statement.getStart(bundle);
      result = `${result.slice(0, start)}let${result.slice(start + "var".length)}`;
    }
  };
  visit(bundle);
  return result;
}

/** Whether a file's only values from the authoring API are `defineAdapter` and `definePoll`: a device adapter's file. */
function adapterOnly(file: ts.SourceFile, checker: ts.TypeChecker, authoring: ReadonlySet<string>): boolean {
  const names: string[] = [];
  for (const statement of file.statements) {
    if (!ts.isImportDeclaration(statement) || statement.importClause?.isTypeOnly) continue;
    const module = checker.getSymbolAtLocation(statement.moduleSpecifier)?.valueDeclaration;
    if (!module || !ts.isSourceFile(module) || !authoring.has(resolve(module.fileName))) continue;
    const bindings = statement.importClause?.namedBindings;
    if (!bindings || !ts.isNamedImports(bindings) || statement.importClause?.name) return false;
    names.push(...bindings.elements.filter(item => !item.isTypeOnly).map(item => (item.propertyName ?? item.name).text));
  }
  return names.length > 0 && names.every(name => name === "defineAdapter" || name === "definePoll");
}

/** Follows a reference to a `const` to the value it was initialised with, so a diagnostic points where the value is written. */
function constInitializer(checker: ts.TypeChecker): (node: ts.Node) => ts.Node {
  return node => {
    for (let depth = 0; depth < 16; depth++) {
      const inner = unwrap(node);
      const symbol = ts.isShorthandPropertyAssignment(inner) ? checker.getShorthandAssignmentValueSymbol(inner)
        : ts.isIdentifier(inner) ? checker.getSymbolAtLocation(inner) : undefined;
      const target = symbol && symbol.flags & ts.SymbolFlags.Alias ? checker.getAliasedSymbol(symbol) : symbol;
      const declaration = target?.valueDeclaration;
      if (!declaration || !ts.isVariableDeclaration(declaration) || !ts.isIdentifier(declaration.name) || !declaration.initializer ||
        !(ts.getCombinedNodeFlags(declaration) & ts.NodeFlags.Const)) return node;
      node = declaration.initializer;
    }
    return node;
  };
}

const base64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/** A source map's mappings, by generated line: [generated column, source index, original line, original column]. */
export function decodeMappings(mappings: string): [number, number, number, number][][] {
  const lines: [number, number, number, number][][] = [];
  let source = 0, line = 0, column = 0;
  for (const text of mappings.split(";")) {
    const segments: [number, number, number, number][] = [];
    let generated = 0;
    for (const segment of text.split(",")) {
      if (!segment) continue;
      const values: number[] = [];
      let shift = 0, value = 0;
      for (const char of segment) {
        const digit = base64.indexOf(char);
        value += (digit & 31) << shift;
        if (digit & 32) shift += 5;
        else {
          values.push(value & 1 ? -(value >>> 1) : value >>> 1);
          value = 0;
          shift = 0;
        }
      }
      generated += values[0];
      if (values.length < 4) continue;
      source += values[1];
      line += values[2];
      column += values[3];
      segments.push([generated, source, line, column]);
    }
    lines.push(segments);
  }
  return lines;
}

/** The innermost node at `position`. */
function nodeAt(file: ts.SourceFile, position: number): ts.Node {
  let node: ts.Node = file;
  for (;;) {
    const child: ts.Node | undefined = node.getChildren(file).find(item => item.getStart(file) <= position && position < item.end);
    if (!child) return node;
    node = child;
  }
}

/**
 * The call a stack frame names: V8 places a call at its method's name, a `new` at the keyword and a function call at the
 * function's name, so the call whose anchor is at `position`; else, unless `exact`, the innermost call around it.
 */
function callAt(file: ts.SourceFile, position: number): ts.Node;
function callAt(file: ts.SourceFile, position: number, exact: true): ts.Node | undefined;
function callAt(file: ts.SourceFile, position: number, exact = false): ts.Node | undefined {
  const node = nodeAt(file, position);
  let innermost: ts.Node | undefined;
  for (let item: ts.Node | undefined = node; item; item = item.parent) {
    if (!ts.isCallExpression(item) && !ts.isNewExpression(item)) continue;
    innermost ??= item;
    const callee = item.expression;
    const anchor = ts.isNewExpression(item) ? item.getStart(file)
      : ts.isPropertyAccessExpression(callee) ? callee.name.getStart(file) : callee.getStart(file);
    if (anchor === position) return item;
  }
  return exact ? undefined : innermost ?? node;
}

export function unwrap(node: ts.Node): ts.Node {
  while (ts.isParenthesizedExpression(node) || ts.isAsExpression(node) || ts.isSatisfiesExpression(node) ||
    ts.isNonNullExpression(node) || ts.isTypeAssertionExpression(node)) node = node.expression;
  return node;
}

/** A function body's `return` statements, at any depth but in a function of its own. */
function returnsOf(node: ts.Node): ts.ReturnStatement[] {
  const found: ts.ReturnStatement[] = [];
  const visit = (item: ts.Node): void => {
    if (ts.isReturnStatement(item)) found.push(item);
    else if (!ts.isFunctionLike(item)) ts.forEachChild(item, visit);
  };
  visit(node);
  return found;
}

/** One step into a call's source; undefined when the source does not spell it out (a reference, a spread). */
function stepInto(input: ts.Node, step: Step): ts.Node | undefined {
  const node = unwrap(input);
  if ("arg" in step) {
    const args = ts.isCallExpression(node) || ts.isNewExpression(node) ? node.arguments ?? [] : [];
    return args.slice(0, step.arg + 1).some(ts.isSpreadElement) ? undefined : args[step.arg];
  }
  if ("object" in step) return ts.isPropertyAccessExpression(node) || ts.isElementAccessExpression(node) ? node.expression : undefined;
  if ("owner" in step) {
    return ts.isCallExpression(node) && ts.isPropertyAccessExpression(node.expression) ? node.expression.expression : undefined;
  }
  if ("body" in step) {
    if (!ts.isArrowFunction(node) && !ts.isFunctionExpression(node)) return;
    if (!ts.isBlock(node.body)) return node.body;
    const returns = returnsOf(node.body);
    return returns.length === 1 ? returns[0].expression : undefined;
  }
  if ("index" in step) {
    if (!ts.isArrayLiteralExpression(node) || node.elements.slice(0, step.index + 1).some(ts.isSpreadElement)) return;
    return node.elements[step.index];
  }
  if (!ts.isObjectLiteralExpression(node)) return;
  for (const property of [...node.properties].reverse()) {
    if (ts.isSpreadAssignment(property)) return;
    const name = property.name && (ts.isIdentifier(property.name) || ts.isStringLiteral(property.name) ||
      ts.isNumericLiteral(property.name)) ? property.name.text : undefined;
    if (name !== step.key) continue;
    return ts.isPropertyAssignment(property) ? property.initializer : property;
  }
}

/** The call that made a value, if it is of `kind` (of any kind without one). */
export function callIn(value: unknown, kind?: string): Call | undefined {
  const call = callOf(value);
  return call && (kind === undefined || call.kind === kind) ? call : undefined;
}

/** A call's receiver, its arguments and their parts, each with where the source gives it. */
export function ownerOf(call: Call): Expr {
  return { value: call.owner, at: { call, path: [{ owner: true }] } };
}
export function argOf(call: Call, index: number): Expr | undefined {
  return index < call.args.length ? { value: call.args[index], at: { call, path: [{ arg: index }] } } : undefined;
}
export function argsOf(call: Call): Expr[] {
  return call.args.map((_, index) => argOf(call, index)!);
}
const plain = (value: unknown): value is Record<string, unknown> =>
  typeof value === "object" && value !== null && !Array.isArray(value) && !callOf(value) && !refOf(value) &&
  (Object.getPrototypeOf(value) === Object.prototype || Object.getPrototypeOf(value) === null);
/** A plain object's properties, in their order. */
export function entriesOf(expr: Expr | undefined): Map<string, Expr> | undefined {
  if (!expr || !plain(expr.value)) return;
  return new Map(Object.entries(expr.value).map(([key, value]) =>
    [key, { value, at: { ...expr.at, path: [...expr.at.path, { key }] } }]));
}
/** An array's elements. */
export function itemsOf(expr: Expr | undefined): Expr[] | undefined {
  if (!expr || !Array.isArray(expr.value)) return;
  return expr.value.map((value, index) => ({ value, at: { ...expr.at, path: [...expr.at.path, { index }] } }));
}
/** Data the definition spells as is: a number, string or boolean, or arrays and objects of them. */
export function literalOf(expr: Expr | undefined): unknown {
  const literal = (value: unknown): boolean => ["number", "string", "boolean", "bigint"].includes(typeof value) || value === null ||
    (Array.isArray(value) && value.every(literal)) || (plain(value) && Object.values(value).every(literal));
  return expr && literal(expr.value) ? expr.value : undefined;
}
