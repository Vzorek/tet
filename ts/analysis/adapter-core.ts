import type { Message } from "esbuild";
import ts from "typescript";
import type { GameModel } from "./game-model.js";
import { resolve } from "./virtual-path.js";

// The device adapter build shared by the filesystem build (adapter-bundle.ts) and Studio's in-memory build
// (browser-game.ts): tables, shim, validation, lowering and poll isolation. Bundling and the load probe are the
// platform's (`AdapterPlatform`), so this module needs no Node API.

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
  /** By event: its code and its inputs, a 6-byte id one input like any other. */
  events: Record<string, [number, number]>;
  /** Field name -> [native field index, 1 for a flag]; a container's -> [its index, 2]. */
  info: Record<string, [number, number]>;
  state: Record<string, [number, number]>;
  /**
   * Monotonic Flags and GCounters by name -> [target index, 1 for a flag]: the class's own (`state`) and the
   * environment's, which the adapter reads through the native LVar binding.
   */
  lvars: Record<string, [number, number]>;
  environment: Record<string, [number, number]>;
  /** Physical field names in index order: what the poll function returns, as words. */
  physical: string[];
  /**
   * On a host: each guest class it hosts, by its class index, as its name and its scalar fields by name -> [native
   * field index, 1 for a flag], which the renderer reads of the card on its reader (`guest.state`).
   */
  guests?: Record<number, [string, Record<string, [number, number]>]>;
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
  /** Compiler host for type-checking TypeScript device adapters; TypeScript's own (the filesystem) by default. */
  compilerHost?: ts.CompilerHost;
}

export interface BundledAdapter {
  className: string;
  deviceType: string;
  code: string;
}

export function adapterTables(game: GameModel, _index = 0, games: readonly GameModel[] = []): AdapterTables {
  const tables: AdapterTables = {
    className: game.classInfo?.name ?? "game", events: {}, info: {}, state: {}, lvars: {}, environment: {},
    physical: (game.physical ?? []).map(field => field.name),
  };
  const hosted = games.filter(guest => game.classInfo && guest.guest?.hosts.includes(game.classInfo.code - 1));
  if (hosted.length) {
    tables.guests = Object.fromEntries(hosted.map(guest => [guest.classInfo!.code - 1, [guest.classInfo!.name,
      Object.fromEntries(guest.fields.map((field, index) => [field.name, [index, Number(field.codecKind === "flag")]]))]]));
  }
  const later = new Set(game.operations.map(operation => operation.next));
  for (const [index, operation] of game.operations.entries()) {
    // The runtime makes onEnter and onLeave events when neighbors come and go, and ticks; the device adapter cannot.
    // An event that branches is submitted by its name as its first arm; the runtime tries the next arms.
    if (operation.encounter || operation.tick || later.has(index + 1)) continue;
    // The device records reads (observe) itself, after the inputs the device adapter supplies.
    const inputs = (operation.captures ?? []).filter(capture => capture.payloadWord && !capture.observe);
    tables.events[operation.event ?? operation.name] = [index + 1, inputs.reduce((sum, capture) => sum + capture.count, 0)];
  }
  for (const [index, field] of game.fields.entries()) {
    tables[field.section ?? "state"][field.name] = [index, Number(field.codecKind === "flag")];
  }
  for (const [index, container] of (game.containers ?? []).entries()) tables.state[container.name] = [index, 2];
  for (const [index, target] of game.targets.entries()) {
    if (target.kind !== "flag" && target.kind !== "counter") continue;
    tables[target.scope === "environment" ? "environment" : "lvars"][target.name] = [index, Number(target.kind === "flag")];
  }
  return tables;
}

// Builds the device adapter's `game` object from the prelude tables. Only `adapter` (the event translation function),
// `renderer` and, with definePoll, `poller` are registered; reads go through the native read binding. The poll function
// gets the hardware's readings and returns the physical fields, which `poller` hands over as words in index order.
export const shim = `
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
  if (entry[1] === 2) return container(entry[0]);
  return { get: function () { var word = read(entry[0]); return entry[1] ? word !== 0 : word; } };
}
function lvar(entry) {
  return { get: function () { var word = api.lvar(entry[0], 0); return entry[1] ? word !== 0 : word; } };
}
function container(code) {
  return {
    size: function () { return read(code, 0, 0); },
    at: function (index) { return read(code, 1, index); },
    last: function () { return read(code, 2, 0); },
    has: function (value) { return read(code, 3, value); }
  };
}
function table(source, make) {
  var result = {};
  for (var name in source) if (Object.prototype.hasOwnProperty.call(source, name)) result[name] = make(name, source[name]);
  return result;
}
export function defineAdapter(factory) {
  var state = table(__tetClass.state, function (name, entry) { return value(entry); });
  var own = table(__tetClass.lvars, function (name, entry) { return lvar(entry); });
  for (var name in own) if (Object.prototype.hasOwnProperty.call(own, name)) state[name] = own[name];
  var game = {
    events: table(__tetClass.events, event),
    info: table(__tetClass.info, function (name, entry) { return value(entry); }),
    state: state,
    environment: table(__tetClass.environment, function (name, entry) { return lvar([entry[0], 0]); }),
    time: { get: function () { return gameTime(); } },
    scheduled: function (name) {
      var due = __tetClass.state[name + "__due"];
      if (!due) throw new Error("No scheduled event " + name);
      return { get: function () { var word = read(due[0]); return word === 0 ? undefined : word; } };
    }
  };
  var adapter = factory(game);
  if (!adapter || typeof adapter.input !== "function" || typeof adapter.render !== "function")
    throw new Error("defineAdapter must return input and render functions");
  api.adapter(function (name, now, host) { var words = adapter.input(name, now, host); return words === undefined ? [] : words; });
  // The card on a host's reader, by its class's fields after its visit: one object, its class set per frame.
  var guest = { className: "", fields: {}, state: function (name) {
    var entry = guest.fields[name];
    if (!entry) return undefined;
    var word = api.guestRead(entry[0]);
    return entry[1] ? word !== 0 : word;
  } };
  api.renderer(function (paused, now, reason, guestType, guestId, guestRefused, guestClass) {
    var known = guestClass !== undefined && __tetClass.guests && __tetClass.guests[guestClass];
    if (known) { guest.className = known[0]; guest.fields = known[1]; }
    return String(adapter.render(paused, now, reason, guestType, guestId, guestRefused, known ? guest : undefined));
  });
}
var hardware = {
  read: function (name) {
    var value = api.sense(String(name));
    if (value === undefined) throw new Error("The hardware has no reading " + name);
    return value;
  }
};
export function definePoll(poll) {
  if (typeof poll !== "function") throw new Error("definePoll must be given a poll function");
  var names = __tetClass.physical;
  api.poller(function (now) {
    var values = poll(now, hardware);
    var words = [];
    for (var i = 0; i < names.length; ++i) {
      var value = values[names[i]];
      if (value === true || value === false) value = value ? 1 : 0;
      if (typeof value !== "number") throw new Error("The poll function gave no number for " + names[i]);
      words.push(value);
    }
    return words;
  });
}
`;

/** How a platform bundles one device adapter's entry with esbuild, and loads the result once in isolation. */
export interface AdapterPlatform {
  bundle(entry: string, logic: ReadonlySet<string>, authoring: ReadonlySet<string>,
    otherEntries: ReadonlyMap<string, string>): Promise<{ code: string; inputs: string[] }>;
  /** Loads the bundle against a recording stub (see `probeVerdict`); undefined when it loads correctly. */
  probe(code: string, timeoutMs: number): string | undefined | Promise<string | undefined>;
}

export async function bundleAdapters(
  entries: readonly AdapterEntry[], classes: readonly AdapterTables[], options: AdapterBundleOptions, platform: AdapterPlatform,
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
  const program = typed.length ? ts.createProgram(typed, { ...options.compilerOptions, noEmit: true }, options.compilerHost) : undefined;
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
      bundled = await platform.bundle(resolve(entry.path), logic, authoring, otherEntries);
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
    const isolation = pollIsolation(bundled.code);
    for (const problem of isolation.problems) report(`Device adapter ${label}: ${problem}`, entry.node);
    if (tables.physical.length && !isolation.polls) {
      report(`Device adapter ${label}: class "${entry.className}" declares physical state, so its device adapter must ` +
        `report it with definePoll.`, entry.node);
    }
    if (isolation.polls && !tables.physical.length) {
      report(`Device adapter ${label}: class "${entry.className}" declares no physical state, so it has no poll function.`,
        entry.node);
    }
    if (isolation.problems.length || tables.physical.length !== 0 !== isolation.polls) continue;
    const code = lower(`(function () {\n${prelude(tables)}${unused(bundled.code, tables)}})();\n`);
    const syntax = es5Violations(code);
    if (syntax.length) {
      report(`Device adapter ${label} does not lower to ES5: ${syntax.join(", ")}.`, entry.node);
      continue;
    }
    const probe = await platform.probe(code, options.probeTimeoutMs ?? 1000);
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
    `var __tetClass = ${JSON.stringify({ events: tables.events, info: tables.info, state: tables.state,
      lvars: tables.lvars, environment: tables.environment, physical: tables.physical,
      ...tables.guests ? { guests: tables.guests } : {} })};\n`;
}

function formatMessage(message: Message): string {
  const at = message.location;
  return at ? `${at.file}:${at.line}:${at.column + 1}: ${message.text}` : message.text;
}

// mQuickJS runs device adapters synchronously: there is no job queue to settle a Promise.
export function synchronousOnly(path: string, contents: string): { text: string; location: { file: string; line: number; column: number } }[] {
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

/**
 * The shim without what this class cannot use: containers when its state has none, `scheduled` when it schedules no
 * event. Adapters are most of a package's bytes, and each carries the shim (the routing game's 64 KiB). It matches the
 * shim's text above: if that changes shape, nothing is removed and only the saving is lost, silently.
 */
function unused(code: string, tables: { state: Record<string, readonly number[]> }): string {
  const entries = Object.entries(tables.state);
  let out = code;
  if (!entries.some(([, entry]) => entry[1] === 2)) {
    out = out.replace(/\n\s*if \(entry\[1\] === 2\) return container\(entry\[0\]\);/, "")
      .replace(/\n\s*function container\(code\) \{\n[\s\S]*?\n\s*\};\n\s*\}/, "");
  }
  if (!entries.some(([name]) => name.endsWith("__due"))) {
    out = out.replace(/,\n\s*scheduled: function \(name\) \{\n[\s\S]*?\n\s*\}\n(\s*\};)/, "\n$1");
  }
  return out;
}

/**
 * ES5, without comments or each line's indentation: the package a device caches holds at most 64 KiB, and they were a
 * third of a bundle. ES5 has no template literals, so no string spans lines and stripping indentation changes no value,
 * unless a string continues a line with a backslash, which would lose the next line's indentation.
 */
function lower(source: string): string {
  return ts.transpileModule(source, { compilerOptions: {
    target: ts.ScriptTarget.ES5, module: ts.ModuleKind.None, downlevelIteration: false, removeComments: true,
  } }).outputText.replace(/^[ \t]+/gm, "");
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
 * What a load probe concludes from the binding calls a bundle made while loading. Loading must register exactly
 * `adapter` (the event translation function) and `renderer` once each, and `poller` at most once, and call nothing
 * else: no game registration, reads or mutations happen while a device adapter loads.
 */
export function probeVerdict(calls: readonly string[]): string | undefined {
  const expected = calls.includes("poller") ? ["adapter", "poller", "renderer"] : ["adapter", "renderer"];
  if ([...calls].sort().join() !== expected.join()) {
    return `loading must register \`adapter\` and \`renderer\` once each, \`poller\` at most once, and call nothing ` +
      `else; it called ${calls.length ? calls.join(", ") : "nothing"}.`;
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

/**
 * Poll isolation: a bundle's poll function may share no mutable module variable with its device
 * adapter's `input` and `render`, which see the game, so no game state reaches the poll function. Works on esbuild's
 * bundle, where every module's top-level declarations share one scope: the module variables a function reaches are those
 * it names, and those the module functions it names reach in turn. A module variable is mutable unless it is a function
 * or initialised with a primitive literal and never assigned again (esbuild turns top-level `const` into `var`, so
 * `const` cannot tell). `definePoll` must be called at the top level, once, so that its function closes over no local
 * of another function. Returns whether the bundle registers a poll function, and what is wrong.
 */
export function pollIsolation(code: string): { polls: boolean; problems: string[] } {
  const fileName = "/adapter-bundle.js";
  const source = ts.createSourceFile(fileName, code, ts.ScriptTarget.Latest, true, ts.ScriptKind.JS);
  // A host of this one file, not ts.createCompilerHost, which needs ts.sys (absent in a browser).
  const host: ts.CompilerHost = {
    getSourceFile: name => name === fileName ? source : undefined, fileExists: name => name === fileName,
    readFile: name => name === fileName ? code : undefined, writeFile: () => {}, getDefaultLibFileName: () => "lib.d.ts",
    getCurrentDirectory: () => "/", getCanonicalFileName: name => name, useCaseSensitiveFileNames: () => true,
    getNewLine: () => "\n",
  };
  const program = ts.createProgram([fileName], { allowJs: true, noEmit: true, noLib: true, types: [] }, host);
  const checker = program.getTypeChecker();

  // esbuild's iife: `"use strict"; (() => { ...modules... })();`; its body is the shared module scope.
  const wrapper = source.statements.filter(ts.isExpressionStatement).map(item => item.expression).find(ts.isCallExpression);
  const callee = wrapper && ts.isCallExpression(wrapper) ? ts.skipPartiallyEmittedExpressions(wrapper.expression) : undefined;
  const inner = callee && ts.isParenthesizedExpression(callee) ? callee.expression : undefined;
  const statements = inner && (ts.isArrowFunction(inner) || ts.isFunctionExpression(inner)) && ts.isBlock(inner.body)
    ? inner.body.statements : source.statements;
  const moduleLevel = new Set<ts.Node>();
  for (const statement of statements) {
    if (ts.isFunctionDeclaration(statement)) moduleLevel.add(statement);
    if (ts.isVariableStatement(statement)) for (const item of statement.declarationList.declarations) moduleLevel.add(item);
  }
  const declarationOf = (node: ts.Identifier): ts.Node | undefined => {
    const declaration = checker.getSymbolAtLocation(node)?.declarations?.[0];
    return declaration && moduleLevel.has(declaration) ? declaration : undefined;
  };
  const functionOf = (declaration: ts.Node | undefined): ts.FunctionLikeDeclaration | undefined => {
    if (declaration && ts.isFunctionDeclaration(declaration)) return declaration;
    const init = declaration && ts.isVariableDeclaration(declaration) ? declaration.initializer : undefined;
    return init && (ts.isArrowFunction(init) || ts.isFunctionExpression(init)) ? init : undefined;
  };
  // A registration of the shim: `definePoll` hands its function to `api.poller`, `defineAdapter` to `api.adapter`.
  const registers = (declaration: ts.Node | undefined, name: string): boolean => {
    const fn = functionOf(declaration);
    let found = false;
    const visit = (node: ts.Node): void => {
      if (ts.isPropertyAccessExpression(node) && node.name.text === name) found = true;
      ts.forEachChild(node, visit);
    };
    if (fn?.body) visit(fn.body);
    return found;
  };
  const assigned = new Set<ts.Node>();
  const calls: { kind: "poll" | "adapter"; call: ts.CallExpression }[] = [];
  const scan = (node: ts.Node): void => {
    const target = ts.isBinaryExpression(node) && node.operatorToken.kind >= ts.SyntaxKind.FirstAssignment &&
      node.operatorToken.kind <= ts.SyntaxKind.LastAssignment ? node.left
      : (ts.isPrefixUnaryExpression(node) || ts.isPostfixUnaryExpression(node)) &&
        (node.operator === ts.SyntaxKind.PlusPlusToken || node.operator === ts.SyntaxKind.MinusMinusToken) ? node.operand
      : undefined;
    const declaration = target && ts.isIdentifier(target) ? declarationOf(target) : undefined;
    if (declaration) assigned.add(declaration);
    if (ts.isCallExpression(node) && ts.isIdentifier(node.expression)) {
      const declaration = declarationOf(node.expression);
      if (registers(declaration, "poller")) calls.push({ kind: "poll", call: node });
      else if (registers(declaration, "adapter")) calls.push({ kind: "adapter", call: node });
    }
    ts.forEachChild(node, scan);
  };
  scan(source);

  const mutable = (declaration: ts.Node): boolean => {
    if (functionOf(declaration)) return assigned.has(declaration);
    if (!ts.isVariableDeclaration(declaration)) return false;
    let init = declaration.initializer;
    while (init && ts.isParenthesizedExpression(init)) init = init.expression;
    const primitive = !init || ts.isNumericLiteral(init) || ts.isStringLiteral(init) || ts.isNoSubstitutionTemplateLiteral(init) ||
      init.kind === ts.SyntaxKind.TrueKeyword || init.kind === ts.SyntaxKind.FalseKeyword || init.kind === ts.SyntaxKind.NullKeyword ||
      (ts.isPrefixUnaryExpression(init) && ts.isNumericLiteral(init.operand));
    return !primitive || assigned.has(declaration);
  };
  /** Module variables `root` reaches: named in it, or reached by a module function it names. */
  const reach = (root: ts.Node): Map<ts.Node, string> => {
    const found = new Map<ts.Node, string>();
    const pending: ts.Node[] = [root];
    while (pending.length) {
      const visit = (node: ts.Node): void => {
        const declaration = ts.isIdentifier(node) ? declarationOf(node) : undefined;
        if (declaration && !found.has(declaration)) {
          found.set(declaration, (node as ts.Identifier).text);
          const fn = functionOf(declaration);
          if (fn) pending.push(fn);
        }
        ts.forEachChild(node, visit);
      };
      visit(pending.pop()!);
    }
    return found;
  };
  const argument = (call: ts.CallExpression): ts.Node | undefined => {
    const first = call.arguments[0];
    return first && ts.isIdentifier(first) ? functionOf(declarationOf(first)) ?? first : first;
  };

  const problems: string[] = [];
  const polls = calls.filter(item => item.kind === "poll");
  if (polls.length > 1) problems.push("definePoll is called more than once; a device adapter has one poll function.");
  for (const { call } of polls) {
    if (!ts.isExpressionStatement(call.parent) || !statements.includes(call.parent)) {
      problems.push("call definePoll at the top level of the device adapter's module, not inside a function.");
    }
  }
  const poll = polls[0] && argument(polls[0].call);
  if (poll && !problems.length) {
    const polled = reach(poll);
    const shared = new Set<string>();
    for (const { call } of calls.filter(item => item.kind === "adapter")) {
      const adapter = argument(call);
      if (!adapter) continue;
      for (const [declaration, name] of reach(adapter)) {
        if (polled.has(declaration) && mutable(declaration)) shared.add(name);
      }
    }
    if (shared.size) {
      problems.push(`the poll function shares mutable module variables with input or render: ${[...shared].sort().join(", ")}. ` +
        "It may see only the hardware, never game state.");
    }
  }
  return { polls: polls.length > 0, problems };
}
