import { build, type Message, type Plugin } from "esbuild";
import { readFile } from "node:fs/promises";
import { dirname, extname, resolve } from "node:path";
import { runInNewContext } from "node:vm";
import ts from "typescript";
import type { NativeGame } from "./native-model.js";

/** Diagnostic code for device adapter build failures. */
export const adapterDiagnosticCode = 1004;

/** One declared device adapter entry file for a (class, device type) pair. */
export interface AdapterEntry {
  className: string;
  deviceType: string;
  path: string;
  node?: ts.Node;
}

/** What a device adapter can name: its own class's events and readable fields. */
export interface AdapterTables {
  className: string;
  /** Event name -> [event code, recorded input words]. */
  events: Record<string, [number, number]>;
  /** Field name -> [native field index, 1 for a flag]. */
  info: Record<string, [number, number]>;
  state: Record<string, [number, number]>;
}

export interface AdapterBundleOptions {
  /** Compiler options of the game project, used to type-check TypeScript device adapters. */
  compilerOptions: ts.CompilerOptions;
  /** Game declaration files; device adapters may import only types from them. */
  logicFiles: readonly string[];
  /** Authoring declaration files; imports of these resolve to the device adapter shim. */
  authoringFiles: readonly string[];
  /** Probe time limit per bundle, in milliseconds. */
  probeTimeoutMs?: number;
}

export interface BundledAdapter {
  className: string;
  deviceType: string;
  code: string;
}

export function adapterTables(game: NativeGame): AdapterTables {
  const tables: AdapterTables = { className: game.classInfo?.name ?? "game", events: {}, info: {}, state: {} };
  for (const [index, operation] of game.operations.entries()) {
    // The runtime makes onEnter and onLeave events when neighbors come and go; the device adapter cannot.
    if (operation.encounter) continue;
    // The device records reads (observe) itself, after the inputs the device adapter supplies.
    const inputs = (operation.captures ?? []).reduce((words, capture) =>
      words + (capture.payloadWord && !capture.observe ? capture.count : 0), 0);
    tables.events[operation.name] = [index + 1, inputs];
  }
  for (const [index, field] of game.fields.entries()) {
    tables[field.section ?? "state"][field.name] = [index, Number(field.codecKind === "flag")];
  }
  return tables;
}

// Builds the device adapter's `game` object from the prelude tables. Only `adapter`
// (the event translation function) and `renderer` are registered; reads go through the native read binding.
const shim = `
var api = __mjaculusModules["tet-bayou"];
var read = api.read;
var gameTime = api.gameTime;
function event(name, entry) {
  return function () {
    if (arguments.length !== entry[1]) throw new Error("Event " + name + " takes " + entry[1] + " inputs");
    var words = [entry[0]];
    for (var i = 0; i < arguments.length; ++i) words.push(arguments[i]);
    return words;
  };
}
function value(entry) {
  return { get: function () { var word = read(entry[0]); return entry[1] ? word !== 0 : word; } };
}
function table(source, make) {
  var result = {};
  for (var name in source) if (Object.prototype.hasOwnProperty.call(source, name)) result[name] = make(name, source[name]);
  return result;
}
export function defineAdapter(factory) {
  var game = {
    events: table(__tetClass.events, event),
    info: table(__tetClass.info, function (name, entry) { return value(entry); }),
    state: table(__tetClass.state, function (name, entry) { return value(entry); }),
    time: { get: function () { return gameTime(); } }
  };
  var adapter = factory(game);
  if (!adapter || typeof adapter.input !== "function" || typeof adapter.render !== "function")
    throw new Error("defineAdapter must return input and render functions");
  api.adapter(function (name, now, host) { var words = adapter.input(name, now, host); return words === undefined ? [] : words; });
  api.renderer(function (paused, now, guestType, guestId, guestRefused) {
    return String(adapter.render(paused, now, guestType, guestId, guestRefused));
  });
}
`;

/** Bundles, lowers and probes every declared device adapter. */
export async function bundleAdapters(
  entries: readonly AdapterEntry[], classes: readonly AdapterTables[], options: AdapterBundleOptions,
): Promise<{ adapters: BundledAdapter[]; diagnostics: ts.Diagnostic[] }> {
  const diagnostics: ts.Diagnostic[] = [];
  const report = (message: string, node?: ts.Node): void => { diagnostics.push(adapterDiagnostic(message, node)); };
  const byClass = new Map(classes.map(tables => [tables.className, tables]));
  const owners = new Map<string, string>();
  const seen = new Set<string>();
  for (const entry of entries) {
    const label = `${entry.className}:${entry.deviceType}`;
    if (!byClass.has(entry.className)) report(`Device adapter ${label} names unknown device class "${entry.className}".`, entry.node);
    if (!entry.deviceType) report(`Device adapter for class "${entry.className}" has an empty device type.`, entry.node);
    if (seen.has(label)) report(`Duplicate device adapter for class "${entry.className}" on device type "${entry.deviceType}".`, entry.node);
    seen.add(label);
    const path = resolve(entry.path);
    const owner = owners.get(path);
    if (owner !== undefined && owner !== entry.className) {
      report(`${path} is the device adapter of class "${owner}"; class "${entry.className}" cannot use it.`, entry.node);
    }
    owners.set(path, entry.className);
  }
  if (diagnostics.length) return { adapters: [], diagnostics };

  const typed = [...owners.keys()].filter(path => /\.[mc]?tsx?$/.test(path));
  const program = typed.length ? ts.createProgram(typed, { ...options.compilerOptions, noEmit: true }) : undefined;
  const logic = new Set(options.logicFiles.map(file => resolve(file)));
  const authoring = new Set(options.authoringFiles.map(file => resolve(file)));
  if (program) {
    diagnostics.push(...ts.getPreEmitDiagnostics(program).filter(item =>
      item.category === ts.DiagnosticCategory.Error && (!item.file || !logic.has(resolve(item.file.fileName)))));
    if (diagnostics.length) return { adapters: [], diagnostics };
  }

  const adapters: BundledAdapter[] = [];
  for (const entry of entries) {
    const tables = byClass.get(entry.className)!;
    const label = `${entry.className}:${entry.deviceType}`;
    const otherEntries = new Map([...owners].filter(([, owner]) => owner !== entry.className));
    let bundled: { code: string; inputs: string[] };
    try {
      bundled = await bundle(resolve(entry.path), logic, authoring, otherEntries);
    } catch (error) {
      const messages = (error as { errors?: Message[] }).errors;
      if (!messages) throw error;
      for (const message of messages) report(`Device adapter ${label}: ${formatMessage(message)}`, entry.node);
      continue;
    }
    if (program) {
      const files = new Set(bundled.inputs);
      for (const problem of eventUses(program, files, authoring, tables)) diagnostics.push(problem);
    }
    const code = lower(`(function () {\n${prelude(tables)}${bundled.code}})();\n`);
    const syntax = es5Violations(code);
    if (syntax.length) {
      report(`Device adapter ${label} does not lower to ES5: ${syntax.join(", ")}.`, entry.node);
      continue;
    }
    const probe = probeAdapter(code, options.probeTimeoutMs ?? 1000);
    if (probe) {
      report(`Device adapter ${label}: ${probe}`, entry.node);
      continue;
    }
    adapters.push({ className: entry.className, deviceType: entry.deviceType, code });
  }
  return { adapters, diagnostics };
}

function prelude(tables: AdapterTables): string {
  return `// Device adapter for class ${tables.className}; tables name only this class's events and fields.\n` +
    `var __tetClass = ${JSON.stringify({ events: tables.events, info: tables.info, state: tables.state })};\n`;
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

function formatMessage(message: Message): string {
  const at = message.location;
  return at ? `${at.file}:${at.line}:${at.column + 1}: ${message.text}` : message.text;
}

// mQuickJS runs device adapters synchronously: there is no job queue to settle a Promise.
function synchronousOnly(path: string, contents: string): { text: string; location: { file: string; line: number; column: number } }[] {
  const kind = /\.[mc]?tsx?$/.test(path) ? ts.ScriptKind.TS : ts.ScriptKind.JS;
  const source = ts.createSourceFile(path, contents, ts.ScriptTarget.Latest, true, path.endsWith("x") ? ts.ScriptKind.TSX : kind);
  const errors: { text: string; location: { file: string; line: number; column: number } }[] = [];
  const report = (node: ts.Node, what: string): void => {
    const { line, character } = source.getLineAndCharacterOfPosition(node.getStart(source));
    errors.push({ text: `${what} is unsupported: mQuickJS runs device adapters synchronously.`, location: { file: path, line: line + 1, column: character } });
  };
  const visit = (node: ts.Node): void => {
    if (ts.isTypeNode(node) || ts.isInterfaceDeclaration(node) || ts.isTypeAliasDeclaration(node)) return;
    if (ts.canHaveModifiers(node) && ts.getModifiers(node)?.some(m => m.kind === ts.SyntaxKind.AsyncKeyword)) report(node, "An async function");
    if ((ts.isFunctionDeclaration(node) || ts.isFunctionExpression(node) || ts.isMethodDeclaration(node)) && node.asteriskToken) report(node, "A generator");
    if (ts.isAwaitExpression(node) || (ts.isForOfStatement(node) && node.awaitModifier)) report(node, "await");
    if (ts.isCallExpression(node) && node.expression.kind === ts.SyntaxKind.ImportKeyword) report(node, "Dynamic import()");
    if (ts.isIdentifier(node) && node.text === "Promise" &&
        !(ts.isPropertyAccessExpression(node.parent) && node.parent.name === node)) report(node, "Promise");
    ts.forEachChild(node, visit);
  };
  visit(source);
  return errors;
}

function lower(source: string): string {
  return ts.transpileModule(source, { compilerOptions: {
    target: ts.ScriptTarget.ES5, module: ts.ModuleKind.None, downlevelIteration: false, removeComments: false,
  } }).outputText;
}

/** Syntax that ES5 lacks. Empty for code an ES5 parser accepts. */
export function es5Violations(code: string): string[] {
  const source = ts.createSourceFile("adapter.js", code, ts.ScriptTarget.Latest, true, ts.ScriptKind.JS);
  const found = new Set<string>();
  const visit = (node: ts.Node): void => {
    if (ts.isArrowFunction(node)) found.add("arrow function");
    if (ts.isClassLike(node)) found.add("class");
    if (ts.isTemplateExpression(node) || ts.isNoSubstitutionTemplateLiteral(node)) found.add("template literal");
    if (ts.isVariableDeclarationList(node) && node.flags & (ts.NodeFlags.Let | ts.NodeFlags.Const)) found.add("let/const");
    if (ts.isSpreadElement(node) || ts.isSpreadAssignment(node)) found.add("spread");
    if (ts.isShorthandPropertyAssignment(node)) found.add("shorthand property");
    if (ts.isComputedPropertyName(node)) found.add("computed property");
    if (ts.isObjectBindingPattern(node) || ts.isArrayBindingPattern(node)) found.add("destructuring");
    if (ts.isForOfStatement(node)) found.add("for-of");
    if (ts.isParameter(node) && node.initializer) found.add("default parameter");
    if ((ts.isFunctionLike(node) && "asteriskToken" in node && node.asteriskToken)) found.add("generator");
    if (ts.isAwaitExpression(node)) found.add("await");
    if (ts.isImportDeclaration(node) || ts.isExportDeclaration(node) || ts.isExportAssignment(node)) found.add("module syntax");
    ts.forEachChild(node, visit);
  };
  visit(source);
  return [...found];
}

/**
 * Runs the bundle once against a recording stub. Loading must register exactly
 * `adapter` (the event translation function) and `renderer` once each and call nothing
 * else: no game registration, reads or mutations happen while a device adapter loads.
 */
export function probeAdapter(code: string, timeoutMs = 1000): string | undefined {
  const calls: string[] = [];
  const binding = new Proxy({}, {
    get: (_, name) => (...args: unknown[]) => {
      calls.push(String(name));
      if ((name === "adapter" || name === "renderer") && typeof args[0] !== "function") {
        calls.push(`${String(name)} without a function`);
      }
    },
  });
  try {
    runInNewContext(code, { __mjaculusModules: { "tet-bayou": binding } }, { timeout: timeoutMs });
  } catch (error) {
    // Errors thrown inside the vm come from another realm, so instanceof Error fails.
    const message = (error as { message?: unknown } | null)?.message;
    return `loading failed: ${typeof message === "string" ? message : String(error)}`;
  }
  const sorted = [...calls].sort();
  if (sorted.length !== 2 || sorted[0] !== "adapter" || sorted[1] !== "renderer") {
    return `loading must register \`adapter\` and \`renderer\` once each and call nothing else; it called ${calls.length ? calls.join(", ") : "nothing"}.`;
  }
}

// `game.events.<name>` must name this class's event, with its recorded input count.
function eventUses(
  program: ts.Program, files: ReadonlySet<string>, authoring: ReadonlySet<string>, tables: AdapterTables,
): ts.Diagnostic[] {
  const checker = program.getTypeChecker();
  const result: ts.Diagnostic[] = [];
  const isEvents = (node: ts.Expression): boolean => {
    const symbol = checker.getTypeAtLocation(node).getSymbol() ?? checker.getTypeAtLocation(node).aliasSymbol;
    return symbol?.getName() === "AdapterEvents" &&
      !!symbol.declarations?.some(declaration => authoring.has(resolve(declaration.getSourceFile().fileName)));
  };
  const check = (access: ts.Node, name: string): void => {
    const entry = tables.events[name];
    if (!entry) {
      result.push(adapterDiagnostic(`Class "${tables.className}" has no event "${name}".`, access));
      return;
    }
    const call = access.parent;
    if (ts.isCallExpression(call) && call.expression === access && !call.arguments.some(ts.isSpreadElement) &&
        call.arguments.length !== entry[1]) {
      result.push(adapterDiagnostic(`Event "${name}" of class "${tables.className}" takes ${entry[1]} recorded inputs.`, call));
    }
  };
  const visit = (node: ts.Node): void => {
    if (ts.isPropertyAccessExpression(node) && isEvents(node.expression)) check(node, node.name.text);
    if (ts.isElementAccessExpression(node) && ts.isStringLiteralLike(node.argumentExpression) && isEvents(node.expression)) {
      check(node, node.argumentExpression.text);
    }
    ts.forEachChild(node, visit);
  };
  for (const source of program.getSourceFiles()) {
    if (files.has(resolve(source.fileName))) visit(source);
  }
  return result;
}

function adapterDiagnostic(message: string, node?: ts.Node): ts.Diagnostic {
  return {
    file: node?.getSourceFile(), start: node?.getStart(), length: node?.getWidth(),
    code: adapterDiagnosticCode, source: "GAME", category: ts.DiagnosticCategory.Error, messageText: message,
  };
}
