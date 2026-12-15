import ts from "typescript";
import type { Plugin } from "esbuild";
import { callOf, refOf } from "./authoring.js";
import { es5Violations, lower } from "./adapter-core.js";
import { declarationOf, functionStart, inside, isTopLevel, isType, isValueReference, literal, statementOf } from "./closures.js";
import { decodeMappings, unwrap, type Bundler } from "./definition.js";
import { callbackCode, wrapCallback } from "./device-class.js";
import { callbackPartNames, type Callback, type GameModel } from "./game-model.js";
import { dirname, extname, resolve } from "./virtual-path.js";

// JS callbacks (docs/screens.md): each is bundled with the project code it uses, checked for what would
// make devices disagree, and lowered to ES5 for mQuickJS. The class's logic then runs it (runtime-game.ts).

/** The globals a callback may use: none differs between devices. `Math` is refused `random` by name below. */
const allowedGlobals = new Set([
  "Math", "JSON", "Object", "Array", "Number", "String", "Boolean", "isNaN", "isFinite", "parseInt", "parseFloat",
  "undefined", "NaN", "Infinity", "Error", "TypeError", "RangeError", "__tetRegister",
]);
/** What those have on mQuickJS (mjaculus/src/stdlib.c), which is little more than ES5. */
const engineMembers: Record<string, ReadonlySet<string>> = Object.fromEntries(Object.entries({
  Object: "keys create defineProperty prototype", Array: "isArray prototype", String: "fromCharCode fromCodePoint prototype",
  Number: "parseInt parseFloat MAX_VALUE MIN_VALUE NaN NEGATIVE_INFINITY POSITIVE_INFINITY EPSILON MAX_SAFE_INTEGER MIN_SAFE_INTEGER prototype",
  JSON: "parse stringify", Boolean: "prototype",
  Math: "min max sign abs floor ceil round sqrt E LN10 LN2 LOG2E LOG10E PI SQRT1_2 SQRT2 sin cos tan asin acos atan atan2 exp " +
    "log pow imul clz32 fround trunc log2 log10 random",
}).map(([name, members]) => [name, new Set(members.split(" "))]));
/** Methods of JS's arrays, strings and objects that mQuickJS lacks. */
const missingMethods = new Set(("includes find findIndex findLast findLastIndex fill flat flatMap copyWithin entries " +
  "toSorted toReversed toSpliced startsWith endsWith padStart padEnd matchAll normalize localeCompare " +
  "propertyIsEnumerable isPrototypeOf keys values substr trimLeft trimRight").split(" "));
/** Methods that change an array in place, and those that change a map or a set. */
const arrayMutators = new Set(["push", "pop", "shift", "unshift", "splice", "sort", "reverse", "fill", "copyWithin"]);
/** An array's methods that call a function and do not keep it. */
const arrayVisitors = new Set(["forEach", "map", "filter", "reduce", "reduceRight", "some", "every", "sort"]);
const collectionMutators = new Set(["set", "add", "delete", "clear"]);
/** `Object` functions that write their first argument. */
const objectWriters = new Set(["assign", "defineProperty", "defineProperties", "setPrototypeOf"]);

type Problem = { node: ts.Node; message: string };

/** Bundles each class's callbacks into its `callbackCode`; diagnostics for those that cannot be. */
export async function bundleCallbacks(games: readonly GameModel[], program: ts.Program, authoringFiles: readonly string[],
  build: Bundler): Promise<ts.Diagnostic[]> {
  const problems = new Map<string, ts.Diagnostic>();
  const warnings: ts.Diagnostic[] = [];
  for (const game of games) {
    if (!game.callbacks?.length) continue;
    // The author sees what was given up, once a class.
    const nodes = new Set(game.callbacks.map(callback => callback.node));
    const [first] = nodes;
    warnings.push(diagnosticAt(first, `Class ${game.classInfo?.name ?? "game"}'s JS callbacks (${nodes.size}) are not verified: the ` +
      "checker takes each to set each field of the state it names to any value, leaves unknown what that touches, and its " +
      "event is never stable.", ts.DiagnosticCategory.Warning));
    const result = await bundleClass(game.callbacks, program, authoringFiles, build, callback => apiNames(games, game, callback));
    game.callbackCode = result.code;
    // Two classes may use one function.
    for (const { node, message } of result.problems) {
      problems.set(`${node.getSourceFile().fileName}:${node.getStart()}:${message}`, diagnosticAt(node, message));
    }
  }
  return [...problems.values(), ...warnings];
}

function diagnosticAt(node: ts.Node, message: string,
  category: ts.DiagnosticCategory = ts.DiagnosticCategory.Error): ts.Diagnostic {
  const file = node.getSourceFile();
  return { file, start: node.getStart(file), length: node.getWidth(file), messageText: message, category, code: callbackCode,
    source: "GAME" };
}

/**
 * An error for each function that a program with type errors gives as a JS callback without `run(...)`: the type errors,
 * of overloads that do not match, do not say so.
 */
export function unwrappedCallbacks(program: ts.Program, authoringFiles: readonly string[]): ts.Diagnostic[] {
  const checker = program.getTypeChecker();
  const authoring = new Set(authoringFiles.map(file => resolve(file)));
  const takers = new Set(["on", "every", "precondition", "postcondition", "request", "response", "error", "all", "when", "else"]);
  const deviceParts = new Set<string>(callbackPartNames.filter(part => part !== "params" && part !== "physical"));
  const found: ts.Node[] = [];
  const given = (input: ts.Expression, encounter: boolean): void => {
    const node = unwrap(input);
    if (ts.isArrayLiteralExpression(node)) return node.elements.forEach(item => given(item, encounter));
    if (!checker.getTypeAtLocation(node as ts.Expression).getCallSignatures().length) return;
    // An encounter's own function is the build's, unless it names what only a device has.
    if (!encounter) found.push(node);
    else if (ts.isArrowFunction(node) || ts.isFunctionExpression(node)) {
      const name = node.parameters[0]?.name;
      if (name && ts.isObjectBindingPattern(name) &&
        name.elements.some(item => deviceParts.has((item.propertyName ?? item.name).getText()))) found.push(node);
    }
  };
  const visit = (node: ts.Node): void => {
    ts.forEachChild(node, visit);
    if (!ts.isCallExpression(node)) return;
    const callee = node.expression;
    const name = ts.isPropertyAccessExpression(callee) ? callee.name : callee;
    const symbol = checker.getSymbolAtLocation(name);
    const target = symbol && symbol.flags & ts.SymbolFlags.Alias ? checker.getAliasedSymbol(symbol) : symbol;
    if (!target?.declarations?.some(item => authoring.has(resolve(item.getSourceFile().fileName)))) return;
    const encounter = target.name === "onEnter" || target.name === "onLeave";
    if (encounter || takers.has(target.name)) for (const argument of node.arguments) given(argument, encounter);
  };
  for (const file of program.getSourceFiles()) if (!file.isDeclarationFile && !program.isSourceFileFromExternalLibrary(file)) visit(file);
  return found.map(node => diagnosticAt(node, wrapCallback));
}

/** One module of a class's bundle: what its callbacks in one file use, then their registration. */
interface Part { file: ts.SourceFile; text: string; pieces: { at: number; end: number; origin: number; copied: boolean }[] }

/** What the members of a callback's `api` hold in class `game`, by their type in `authoring.d.ts`: a label, and the names. */
type ApiNames = ReadonlyMap<string, { label: string; names: ReadonlySet<string> }>;

/** The `callback`'s own effects say which shared values it may change: none in a transaction's halves, a reaction or a guest. */
function apiNames(games: readonly GameModel[], game: GameModel, callback: Callback): ApiNames {
  const shared = (...kinds: string[]) => game.targets.filter(item => item.scope === "environment" && kinds.includes(item.kind)).map(item => item.name);
  // The root class pushes timeline events, and every other sends requests.
  const root = game.callbacks?.some(item => item.root);
  const values = (operation: string) => (callback.effects ?? []).filter(item => item.kind === operation).map(item => item.name);
  const names: [string, string, string[]][] = [
    ["", "", games.flatMap(item => item.package?.shared ?? []).map(item => item.name)],
    ["ApiSend", root ? "timeline event" : "request",
      // A lasting one's end is never sent: it comes by each device's clock.
      games.flatMap(item => (root ? item.package?.timelineEvents?.filter(note => note.ends === undefined) : item.requests)
        ?.map(sent => sent.name) ?? [])],
    ["ApiTimers", "timer of this class", game.fields.flatMap(item => /^(.*)__due$/.exec(item.name)?.[1] ?? [])],
    ["ApiRaise", "Flag of the game", [...shared("flag"), ...values("raise")]],
    ["ApiMax", "Max of the game", [...shared("max"), ...values("max")]],
    ["ApiAdd", "value of the game that adds", [...shared("counter", "keyed"), ...values("add")]],
    ["ApiSubtract", "value of the game that subtracts", values("subtract")],
    ["ApiMin", "Min of the game", values("min")],
    ["ApiSet", "Latest of the game", values("set")],
    ["ApiRead", "value of the game", shared("flag", "max", "counter", "keyed")],
  ];
  return new Map(names.map(([type, label, list]) => [type, { label, names: new Set(list) }]));
}

/** Bundles a class's callbacks as one script, so that they share what they use, and gives each its `slot`. */
async function bundleClass(callbacks: readonly Callback[], program: ts.Program, authoringFiles: readonly string[], build: Bundler,
  api: (callback: Callback) => ApiNames): Promise<{ code?: string; problems: Problem[] }> {
  const authoring = new Set(authoringFiles.map(path => resolve(path)));
  const sources = new Map(program.getSourceFiles()
    .filter(source => !source.isDeclarationFile && !program.isSourceFileFromExternalLibrary(source))
    .map(source => [resolve(source.fileName), source]));
  const problems: Problem[] = [];
  const parts: Part[] = [];
  let slot = 0;
  for (const file of new Set(callbacks.map(callback => callback.node.getSourceFile()))) {
    const own = callbacks.filter(callback => callback.node.getSourceFile() === file);
    const declarations = new Set<ts.Node>();
    const constants = new Map<ts.Declaration, { name: string; value: string }>();
    // Each distinct function, by its node, then the enclosing values it was made with.
    const registered = new Map<string, { callback: Callback; values: Map<string, string | undefined>; slot: number }>();
    const ids = new Map<ts.Node, number>();
    for (const callback of own) {
      const values = new Map(Object.entries(callback.enclosing ?? {}).map(([name, value]) => [name, literal(value)]));
      if (!ids.has(callback.node)) ids.set(callback.node, ids.size);
      const key = JSON.stringify([ids.get(callback.node), ...values]);
      const known = registered.get(key);
      callback.slot = known?.slot ?? slot;
      // One function in two places may do in one what it may not in the other.
      const sorted = sortNames(callback, values, program, authoring, api(callback));
      problems.push(...sorted.problems);
      if (known) continue;
      registered.set(key, { callback, values, slot: slot++ });
      for (const declaration of sorted.declarations) declarations.add(declaration);
      for (const [declaration, constant] of sorted.constants) constants.set(declaration, constant);
    }

    const part: Part = { file, text: "", pieces: [] };
    const add = (text: string, origin?: number, copied = true) => {
      if (origin !== undefined) part.pieces.push({ at: part.text.length, end: part.text.length + text.length, origin, copied });
      part.text += text;
    };
    // The file's imports (esbuild drops those unused), the top-level values and declarations the callbacks use.
    for (const statement of file.statements) {
      if (ts.isImportDeclaration(statement) && statement.importClause && !statement.importClause.isTypeOnly) add(`${statement.getText(file)}\n`);
    }
    for (const [declaration, { name, value }] of constants) if (!declarations.has(unitOf(declaration))) add(`let ${name} = ${value};\n`, declaration.getStart(file), false);
    for (const statement of file.statements) {
      if (declarations.has(statement)) add(`${statement.getText(file)}\n`, statement.getStart(file));
      if (!ts.isVariableStatement(statement)) continue;
      for (const declaration of statement.declarationList.declarations) if (declarations.has(declaration)) {
        add(statement.declarationList.flags & ts.NodeFlags.Const ? "const " : "let ");
        add(`${declaration.getText(file)};\n`, declaration.getStart(file));
      }
    }
    for (const { callback: { node }, values } of registered.values()) {
      // The enclosing values are in a block of their own, where one may share its name with a declaration. `let`, so
      // that the check below, not esbuild, refuses a write to one.
      add(`{ ${[...values].map(([name, value]) => `let ${name} = ${value}; `).join("")}__tetRegister((`);
      const start = functionStart(node as ts.FunctionLikeDeclaration, file);
      add(file.text.slice(start, node.end), start);
      add(")); }\n");
    }
    parts.push(part);
  }
  if (problems.length) return { problems };
  const fn = callbacks[0].node, file = fn.getSourceFile();

  const candidate = (path: string): string | undefined => {
    const stem = path.replace(/\.([cm]?)js(x?)$/, "");
    const options = path === stem ? [path, `${path}.ts`, `${path}.tsx`, `${path}/index.ts`]
      : [path, ...[".ts", ".tsx", ".mts", ".cts"].map(extension => stem + extension)];
    return options.find(option => sources.has(option));
  };
  const plugin: Plugin = {
    name: "tet-callback",
    setup(builder) {
      builder.onResolve({ filter: /.*/ }, args => {
        if (args.kind === "entry-point") return { path: "class", namespace: "tet-callback" };
        if (args.namespace === "tet-callback" && /^\d+$/.test(args.path)) return { path: args.path, namespace: "tet-callback" };
        const target = resolve(args.resolveDir || "/", args.path);
        const declaration = target.replace(/\.js$/, ".d.ts");
        if (authoring.has(declaration.endsWith(".d.ts") ? declaration : `${declaration}.d.ts`)) {
          return { errors: [{ text: `${args.importer} imports the authoring API, which exists only while the definition runs` }] };
        }
        const path = args.path.startsWith(".") || args.path.startsWith("/") ? candidate(target) : undefined;
        return path ? { path, namespace: "file" }
          : { errors: [{ text: `cannot resolve ${args.path}: a callback imports only its own project's sources` }] };
      });
      builder.onLoad({ filter: /.*/, namespace: "tet-callback" }, args => args.path === "class"
        ? { contents: parts.map((_, index) => `import "${index}";\n`).join(""), loader: "ts" }
        : { contents: parts[Number(args.path)].text, loader: "ts", resolveDir: dirname(parts[Number(args.path)].file.fileName) });
      builder.onLoad({ filter: /.*/, namespace: "file" }, args => ({
        contents: sources.get(args.path)!.text, resolveDir: dirname(args.path),
        loader: /^\.[cm]?tsx?$/.test(extname(args.path)) ? (extname(args.path).endsWith("x") ? "tsx" : "ts")
          : extname(args.path).endsWith("x") ? "jsx" : "js",
      }));
    },
  };
  let code: string;
  let map: { sources: string[]; mappings: string };
  try {
    const output = await build({
      entryPoints: ["callback"], bundle: true, format: "iife", platform: "neutral", target: "esnext", write: false,
      sourcemap: "external", outfile: "/callback.js", logLevel: "silent", charset: "utf8", plugins: [plugin],
      // Not strict: its directive could not lead the class's logic, where the bundle goes; the check below refuses the
      // implicit globals strict mode would.
      tsconfigRaw: { compilerOptions: { alwaysStrict: false } },
      // esbuild names each module in a comment relative to this directory, so the class's logic (and the package's
      // content ID) does not depend on where the project is checked out.
      absWorkingDir: dirname(file.fileName),
    });
    code = output.outputFiles!.find(item => item.path.endsWith(".js"))!.text;
    map = JSON.parse(output.outputFiles!.find(item => item.path.endsWith(".map"))!.text);
  } catch (error) {
    const messages = (error as { errors?: { text: string }[] }).errors?.map(item => item.text) ?? [String(error)];
    return { problems: [{ node: fn, message: `This JS callback does not bundle: ${messages.join("; ")}.` }] };
  }

  const pieceAt = /tet-callback:(\d+)$/;
  // The check runs on the bundle, after inlining, so it covers library code as the game's own; each problem points
  // back through the source map to where it is written.
  const lines = decodeMappings(map.mappings);
  const located = (position: number, bundle: ts.SourceFile): ts.Node => {
    const at = bundle.getLineAndCharacterOfPosition(position);
    const segment = lines[at.line]?.filter(item => item[0] <= at.character).pop();
    if (!segment) return fn;
    let source = sources.get(resolve("/", map.sources[segment[1]]));
    let offset = source?.getPositionOfLineAndCharacter(segment[2], segment[3]) ?? 0;
    const part = parts[Number(pieceAt.exec(map.sources[segment[1]])?.[1] ?? -1)];
    if (part) {
      const position = ts.createSourceFile("/part.ts", part.text, ts.ScriptTarget.Latest).getPositionOfLineAndCharacter(segment[2], segment[3]);
      const piece = part.pieces.find(item => item.at <= position && position < item.end);
      if (!piece) return fn;
      source = part.file;
      offset = piece.origin + (piece.copied ? position - piece.at : 0);
    }
    if (!source) return fn;
    let node: ts.Node = source;
    for (;;) {
      const child: ts.Node | undefined = node.getChildren(source).find(item => item.getStart(source) <= offset && offset < item.end);
      if (!child) return node;
      node = child;
    }
  };
  const refused = checkBundle(code).map(problem => ({ node: located(problem.position, problem.bundle), message: problem.message }));
  if (refused.length) return { problems: refused };

  const lowered = lower(code);
  const syntax = es5Violations(lowered);
  for (const name of caughtTwice(lowered)) {
    return { problems: [{ node: fn, message: `This class's JS callbacks name a catch variable "${name}" as another variable of ` +
      "the same function, which the devices' JS engine refuses: rename it." }] };
  }
  if (syntax.length) return { problems: [{ node: fn, message: `This JS callback does not lower to ES5: ${syntax.join(", ")}.` }] };
  return { code: lowered, problems: [] };
}

/**
 * What of its file's top level a callback uses, by the type checker, repeating on what that uses: variables that hold
 * plain data in the end, as `constants`, and other declarations, as `declarations`. A problem for each name a callback
 * cannot take: a value of the authoring API (a class, a handle: it exists only while the definition runs), or an
 * enclosing function's local whose value is not in `values` or no plain data; and for one that the `api` lacks, where
 * the types show that it is the api's.
 */
function sortNames(callback: Callback, values: ReadonlyMap<string, string | undefined>, program: ts.Program, authoring: ReadonlySet<string>,
  api: ApiNames): { declarations: Set<ts.Node>; constants: Map<ts.Declaration, { name: string; value: string }>; problems: Problem[] } {
  const { node: fn, topLevel } = callback;
  const checker = program.getTypeChecker();
  const file = fn.getSourceFile();
  const declarations = new Set<ts.Node>();
  const constants = new Map<ts.Declaration, { name: string; value: string }>();
  const problems: Problem[] = [];
  const pending: ts.Node[] = [fn];
  const visit = (node: ts.Node, root: ts.Node): void => {
    if (isType(node)) return;
    if (node.kind === ts.SyntaxKind.ThisKeyword && root === fn && !ownThis(node, fn)) {
      problems.push({ node, message: "A JS callback has no this: it runs on the devices, without the object it was made in." });
      return;
    }
    const named = ts.isPropertyAccessExpression(node) ? node.name
      : ts.isElementAccessExpression(node) && ts.isStringLiteralLike(node.argumentExpression) ? node.argumentExpression : undefined;
    if (named) {
      const owner = (node as ts.AccessExpression).expression;
      const type = checker.getTypeAtLocation(owner);
      // In a transaction's halves the api is untyped: its member tells by its own name, of a shared value's name.
      const member = type.flags & ts.TypeFlags.Any && ts.isPropertyAccessExpression(owner) && ts.isIdentifier(owner.expression) &&
        owner.expression.text === "api" && api.get("")!.names.has(named.text) ? owner.name.text : undefined;
      const known = member ? api.get(`Api${member[0].toUpperCase()}${member.slice(1)}`)
        : type.symbol?.declarations?.some(item => authoring.has(resolve(item.getSourceFile().fileName))) ? api.get(type.symbol.name) : undefined;
      if (known && !known.names.has(named.text)) {
        problems.push({ node: named, message: `No ${known.label} "${named.text}"${known.names.size ? `: there is ${[...known.names].join(", ")}` : ""}.` });
      }
    }
    if (ts.isIdentifier(node) && isValueReference(node)) {
      const symbol = checker.getSymbolAtLocation(node);
      if (symbol && symbol.flags & ts.SymbolFlags.Alias) {
        const target = checker.getAliasedSymbol(symbol);
        const origin = target.declarations?.[0]?.getSourceFile();
        if (origin && authoring.has(resolve(origin.fileName))) {
          problems.push({ node, message: `A JS callback cannot use "${node.text}" of the authoring API: it exists only while the definition runs.` });
        }
      }
      const declaration = declarationOf(node, checker); // None for an import: the bundle keeps it.
      if (declaration && declaration.getSourceFile() === file && !inside(declaration, root)) {
        const statement = statementOf(declaration)!;
        if (!isTopLevel(declaration)) {
          if (values.get(node.text) === undefined) {
            problems.push({ node, message: buildOnly(callback.enclosing?.[node.text])
              ? `A JS callback cannot use "${node.text}": it exists only in the build, which runs the game's definition once. On a ` +
                "device the callback gets its state and its event as the parts it names, as ({ local, neighbor }) => …."
              : `A JS callback cannot use "${node.text}", a local of an enclosing function: only ` +
              "plain data reaches the devices, numbers, strings, booleans, and arrays and objects of them " +
              "(docs/screens.md)." });
          }
        } else if (!declarations.has(unitOf(declaration)) && !constants.has(declaration)) {
          const unit = unitOf(declaration);
          const variable = ts.isVariableStatement(statement);
          const value = variable ? literal(topLevel?.(file, node.text)) : undefined;
          if (value !== undefined) {
            constants.set(declaration, { name: node.text, value });
          } else if (usesDefinition(unit, checker, authoring)) {
            problems.push({ node, message: `A JS callback cannot use "${node.text}": it is a game-definition value, which ` +
              "exists only while the definition runs." });
          } else if (variable && !isFunction(unit)) {
            problems.push({ node, message: `A JS callback cannot use "${node.text}": a top-level variable of the game's file reaches ` +
              "the devices only as plain data or as a const function. Move it, and what fills it, to a module of its own and import it: a module runs whole on each device." });
          } else {
            declarations.add(unit);
            pending.push(unit);
          }
        }
      }
    }
    ts.forEachChild(node, child => visit(child, root));
  };
  for (let next = pending.pop(); next; next = pending.pop()) visit(next, next);
  return { declarations, constants, problems };
}

/** Whether a value is the authoring API's (a class, a handle, an encounter's `self` or neighbor), or an object of them. */
function buildOnly(value: unknown, depth = 2): boolean {
  if (callOf(value) || refOf(value)) return true;
  return typeof value === "object" && value !== null && Object.getPrototypeOf(value) === Object.prototype &&
    depth > 0 && Object.values(value).some(item => buildOnly(item, depth - 1));
}

/** What is copied for a top-level declaration: one variable declaration of a statement, or the statement. */
function unitOf(declaration: ts.Node): ts.Node {
  let at = declaration;
  while (ts.isBindingElement(at) || ts.isBindingName(at)) at = at.parent;
  return ts.isVariableDeclaration(at) ? at : statementOf(declaration)!;
}

/** Whether `this` at `node` is that of a function or class in `root`. */
function ownThis(node: ts.Node, root: ts.Node): boolean {
  for (let at = node.parent; ; at = at.parent) {
    if (at === root || !at) return false;
    if ((ts.isFunctionLike(at) && !ts.isArrowFunction(at)) || ts.isPropertyDeclaration(at) || ts.isClassStaticBlockDeclaration(at)) return true;
  }
}

/** Whether a variable is a `const` written as a function, class or regular expression, which the definition hardly changes. */
function isFunction(node: ts.Node): boolean {
  if (!ts.isVariableDeclaration(node) || !node.initializer || !(node.parent.flags & ts.NodeFlags.Const)) return false;
  let value: ts.Expression = node.initializer;
  while (ts.isParenthesizedExpression(value) || ts.isAsExpression(value) || ts.isSatisfiesExpression(value) || ts.isNonNullExpression(value)) value = value.expression;
  return ts.isArrowFunction(value) || ts.isFunctionExpression(value) || ts.isClassExpression(value) ||
    ts.isRegularExpressionLiteral(value);
}

/** Whether a top-level statement's value comes from the authoring API (a class, a handle, a binding). */
function usesDefinition(statement: ts.Node, checker: ts.TypeChecker, authoring: ReadonlySet<string>): boolean {
  let found = false;
  const visit = (node: ts.Node): void => {
    if (found || isType(node)) return;
    if (ts.isIdentifier(node) && isValueReference(node)) {
      const symbol = checker.getSymbolAtLocation(node);
      const target = symbol && symbol.flags & ts.SymbolFlags.Alias ? checker.getAliasedSymbol(symbol) : undefined;
      const origin = target?.declarations?.[0]?.getSourceFile();
      if (origin && authoring.has(resolve(origin.fileName))) found = true;
    }
    ts.forEachChild(node, visit);
  };
  visit(statement);
  return found;
}

/** The catch variables that lowered code declares a second time in one function; a block's own variables are by now the function's. */
function caughtTwice(code: string): string[] {
  const twice: string[] = [];
  const scope = (fn: ts.Node) => {
    const names = new Set<string>(), caught: string[] = [];
    const visit = (node: ts.Node): void => {
      if (ts.isFunctionLike(node)) return scope(node);
      if (ts.isCatchClause(node) && node.variableDeclaration && ts.isIdentifier(node.variableDeclaration.name)) caught.push(node.variableDeclaration.name.text);
      else if (ts.isVariableDeclaration(node) && ts.isIdentifier(node.name) && !ts.isCatchClause(node.parent)) names.add(node.name.text);
      ts.forEachChild(node, visit);
    };
    if (ts.isFunctionLike(fn)) for (const item of fn.parameters) if (ts.isIdentifier(item.name)) names.add(item.name.text);
    ts.forEachChild(fn, visit);
    twice.push(...caught.filter((name, index) => names.has(name) || caught.indexOf(name) !== index));
  };
  scope(ts.createSourceFile("/lowered.js", code, ts.ScriptTarget.Latest, true, ts.ScriptKind.JS));
  return twice;
}

/**
 * The bundle's problems: globals a callback may not use, `Math.random` by any name, and the written forms of keeping
 * state between calls, an assignment to or a change of a top-level binding inside a function. Optimistic:
 * a write through an alias passes.
 */
export function checkBundle(code: string): { position: number; message: string; bundle: ts.SourceFile }[] {
  const bundle = ts.createSourceFile("/callback.js", code, ts.ScriptTarget.Latest, true, ts.ScriptKind.JS);
  const host: ts.CompilerHost = {
    getSourceFile: name => name === bundle.fileName ? bundle : undefined,
    getDefaultLibFileName: () => "/lib.d.ts", writeFile: () => {}, getCurrentDirectory: () => "/",
    getCanonicalFileName: name => name, useCaseSensitiveFileNames: () => true, getNewLine: () => "\n",
    fileExists: name => name === bundle.fileName, readFile: () => undefined,
  };
  const program = ts.createProgram([bundle.fileName], { allowJs: true, noLib: true, noResolve: true, noEmit: true }, host);
  const checker = program.getTypeChecker();
  const problems: { position: number; message: string; bundle: ts.SourceFile }[] = [];
  const report = (node: ts.Node, message: string) => problems.push({ position: node.getStart(bundle), message, bundle });

  // esbuild's iife: `(() => { ...module code... })();`; its function is the bundle's top level.
  const outer = bundle.statements.map(statement => ts.isExpressionStatement(statement) && ts.isCallExpression(statement.expression)
    ? ts.skipPartiallyEmittedExpressions(statement.expression.expression) : undefined)
    .map(callee => callee && ts.isParenthesizedExpression(callee) ? callee.expression : callee)
    .find(callee => callee && (ts.isArrowFunction(callee) || ts.isFunctionExpression(callee)));
  const functionOf = (node: ts.Node): ts.Node | undefined => {
    for (let at = node.parent; at; at = at.parent) if (ts.isFunctionLike(at)) return at;
    return undefined;
  };
  /** Whether a name stands in a callback itself, or in an arrow function of it, whose `arguments` are the callback's. */
  const isCallback = (node: ts.Node) => {
    let at = functionOf(node);
    while (at && ts.isArrowFunction(at)) at = functionOf(at);
    while (at?.parent && ts.isParenthesizedExpression(at.parent)) at = at.parent;
    return !!at && ts.isCallExpression(at.parent) && ts.isIdentifier(at.parent.expression) && at.parent.expression.text === "__tetRegister";
  };
  const resolved = (node: ts.Identifier) => ts.isShorthandPropertyAssignment(node.parent) && node.parent.name === node
    ? checker.getShorthandAssignmentValueSymbol(node.parent) : checker.getSymbolAtLocation(node);
  const rootOf = (node: ts.Expression): ts.Expression => {
    let at = node;
    while (ts.isPropertyAccessExpression(at) || ts.isElementAccessExpression(at) || ts.isParenthesizedExpression(at) ||
      ts.isNonNullExpression(at)) at = at.expression;
    return at;
  };
  const declarationOf = (node: ts.Identifier) => resolved(node)?.declarations?.[0];
  /** The top-level binding, or global, a target is rooted in. */
  const topLevel = (node: ts.Expression): ts.Identifier | undefined => {
    const at = rootOf(node);
    if (!ts.isIdentifier(at)) return;
    const declaration = declarationOf(at);
    if (!declaration) return at !== node || !ts.isIdentifier(node) ? at : undefined; // A global's member.
    return !ts.isParameter(declaration) && functionOf(declaration) === outer ? at : undefined;
  };
  /** What a top-level binding holds when declared: an array, a map or set, or anything else. */
  const holds = (binding: ts.Identifier): "array" | "collection" | "other" | "unknown" => {
    const declaration = declarationOf(binding);
    if (!declaration) return "unknown";
    const initializer = ts.isVariableDeclaration(declaration) ? declaration.initializer : undefined;
    if (!initializer) return ts.isVariableDeclaration(declaration) ? "unknown" : "other";
    if (ts.isArrayLiteralExpression(initializer)) return "array";
    if (ts.isNewExpression(initializer) && ts.isIdentifier(initializer.expression)) {
      const made = initializer.expression.text;
      return made === "Array" ? "array" : ["Map", "Set", "WeakMap", "WeakSet"].includes(made) ? "collection" : "other";
    }
    return ts.isObjectLiteralExpression(initializer) || ts.isFunctionLike(initializer) || ts.isClassExpression(initializer)
      ? "other" : "unknown";
  };
  const write = (target: ts.Expression, what: string) => {
    if (ts.isArrayLiteralExpression(target)) return target.elements.forEach(item => write(ts.isSpreadElement(item) ? item.expression : item, what));
    if (ts.isObjectLiteralExpression(target)) {
      return target.properties.forEach(item => ts.isPropertyAssignment(item) ? write(item.initializer, what)
        : ts.isShorthandPropertyAssignment(item) ? write(item.name, what) : ts.isSpreadAssignment(item) ? write(item.expression, what) : undefined);
    }
    if (ts.isBinaryExpression(target) && target.operatorToken.kind === ts.SyntaxKind.EqualsToken) return write(target.left, what);
    const binding = topLevel(target);
    if (binding) {
      const where = declarationOf(binding) ? "top-level" : "the global";
      report(target, `A JS callback ${what} ${where} "${binding.text}", which would keep it between calls and differ ` +
        "between devices; keep state in the class's fields.");
    }
  };
  const references = new Map<ts.Node, ts.Identifier[]>();
  const refer = (node: ts.Node): void => {
    const declaration = ts.isIdentifier(node) && isValueReference(node) ? declarationOf(node) : undefined;
    if (declaration && (declaration as ts.VariableDeclaration).name !== node) {
      references.set(declaration, [...references.get(declaration) ?? [], node as ts.Identifier]);
    }
    ts.forEachChild(node, refer);
  };
  refer(bundle);
  // The functions that may run after the bundle has loaded: those not only called in place, by an array's method or by
  // name, and those that such a function calls.
  const later = new Set<ts.Node>();
  const callers = new Map<ts.Node, ts.Node[]>(); // By function, where it is called; none if it may be called elsewhere.
  const collect = (node: ts.Node): void => {
    ts.forEachChild(node, collect);
    if (!ts.isFunctionLike(node) || node === outer) return;
    let at: ts.Node = node;
    while (ts.isParenthesizedExpression(at.parent)) at = at.parent;
    const parent = at.parent;
    const inPlace = ts.isCallExpression(parent) && (parent.expression === at ||
      (ts.isPropertyAccessExpression(parent.expression) && arrayVisitors.has(parent.expression.name.text)));
    const named = ts.isFunctionDeclaration(node) ? [node] : ts.isVariableDeclaration(parent) ? [parent, node] : inPlace ? [node] : undefined;
    const uses = named?.flatMap(item => references.get(item) ?? []);
    if (uses?.every(item => ts.isCallExpression(item.parent) && item.parent.expression === item)) {
      callers.set(node, inPlace ? [...uses, parent] : uses);
    } else {
      later.add(node);
    }
  };
  collect(bundle);
  for (let size = -1; size !== later.size;) {
    size = later.size;
    for (const [fn, uses] of callers) if (uses.some(use => later.has(functionOf(use)!))) later.add(fn);
  }
  /** Whether code runs only while the bundle loads, where it may set up top-level state. */
  const atLoad = (node: ts.Node) => !later.has(functionOf(node)!);
  // The members the bundle itself gives its objects, which the engine need not have.
  const defined = new Set<string>();
  const define = (node: ts.Node): void => {
    if ((ts.isPropertyAssignment(node) || ts.isShorthandPropertyAssignment(node) || ts.isMethodDeclaration(node) ||
      ts.isPropertyDeclaration(node) || ts.isGetAccessorDeclaration(node)) && (ts.isIdentifier(node.name) || ts.isStringLiteral(node.name))) defined.add(node.name.text);
    ts.forEachChild(node, define);
  };
  define(bundle);
  const catches = new Map<ts.Node | undefined, Set<string>>();
  const visit = (node: ts.Node): void => {
    // A global has no declaration in the bundle: unresolved, or one the checker knows itself (`globalThis`, `undefined`).
    if (ts.isIdentifier(node) && isValueReference(node) && !resolved(node)?.declarations?.length && node.text !== "arguments") {
      if (!allowedGlobals.has(node.text)) {
        report(node, `A JS callback cannot use the global "${node.text}": ${
          /^(Map|Set|WeakMap|WeakSet|Promise|Symbol|Proxy|Reflect|BigInt)$/.test(node.text) ? "the devices' JS engine lacks it" : "devices must compute the same values"}.`);
      } else if (ts.isPropertyAccessExpression(node.parent) && node.parent.expression === node && engineMembers[node.text] &&
        !engineMembers[node.text].has(node.parent.name.text)) {
        report(node.parent, `A JS callback cannot use ${node.text}.${node.parent.name.text}: the devices' JS engine lacks it.`);
      } else if (ts.isElementAccessExpression(node.parent) && node.parent.expression === node && engineMembers[node.text] &&
        ts.isStringLiteral(node.parent.argumentExpression) && !engineMembers[node.text].has(node.parent.argumentExpression.text)) {
        report(node.parent, `A JS callback cannot use ${node.text}.${node.parent.argumentExpression.text}: the devices' JS engine lacks it.`);
      } else if (node.text === "Math") {
        const parent = node.parent;
        if (ts.isPropertyAccessExpression(parent) && parent.expression === node && parent.name.text === "random") {
          report(parent, "A JS callback cannot use Math.random: draw random values as seeded captures.");
        } else if (ts.isElementAccessExpression(parent) && parent.expression === node) {
          report(parent, "A JS callback reads Math only by name, so that it cannot reach Math.random.");
        } else if (!ts.isPropertyAccessExpression(parent) || parent.expression !== node) {
          // An alias or an argument would reach the devices' Math, which has no random, and fail there only.
          report(node, "A JS callback uses Math only as Math.<name>, not as a value: given to a variable or a function, " +
            "it could reach Math.random, which the devices lack.");
        }
      }
    }
    if (ts.isIdentifier(node) && node.text === "arguments" && isValueReference(node) && isCallback(node)) {
      report(node, "A JS callback cannot use arguments: name its parts, or a rest parameter.");
    }
    const inner = !atLoad(node);
    // What the devices' engine lacks, and the lowering to ES5 does not replace.
    if (ts.isCallExpression(node) && ts.isPropertyAccessExpression(node.expression) &&
      missingMethods.has(node.expression.name.text) && !defined.has(node.expression.name.text) &&
      !(ts.isIdentifier(node.expression.expression) && engineMembers[node.expression.expression.text] && !declarationOf(node.expression.expression))) {
      report(node, `A JS callback cannot use .${node.expression.name.text}(): the devices' JS engine lacks it.`);
    }
    if ((ts.isFunctionLike(node) && (("asteriskToken" in node && node.asteriskToken) ||
      (node as ts.FunctionLikeDeclaration).modifiers?.some(item => item.kind === ts.SyntaxKind.AsyncKeyword))) || ts.isAwaitExpression(node)) {
      report(node, "A JS callback cannot use async functions or generators: the devices' JS engine lacks them.");
    }
    if (ts.isNewExpression(node) && node.arguments?.some(item => ts.isSpreadElement(item))) {
      report(node, "A JS callback cannot spread the arguments of new: the devices' JS engine cannot.");
    }
    if (ts.isHeritageClause(node) && node.types.some(item => ts.isIdentifier(item.expression) && !declarationOf(item.expression))) {
      report(node, "A JS callback cannot extend a built-in class: the devices' JS engine makes plain ones of it.");
    }
    if (ts.isBigIntLiteral(node)) report(node, "A JS callback cannot use BigInt: the devices' JS engine lacks it.");
    if (ts.isPrivateIdentifier(node)) report(node, "A JS callback cannot use #private members: the devices' JS engine lacks them.");
    if (ts.isIdentifier(node) && /[^\x00-\x7f]/.test(node.text)) {
      report(node, `A JS callback cannot use the name "${node.text}": the devices' JS engine takes only ASCII ones.`);
    }
    if (ts.isArrayLiteralExpression(node) && node.elements.some(item => ts.isOmittedExpression(item))) {
      report(node, "A JS callback cannot make an array with a hole: the devices' JS engine has none.");
    }
    if (ts.isRegularExpressionLiteral(node)) {
      if (/\(\?<|\\[pP]\{/.test(node.text)) {
        report(node, "A JS callback cannot use named groups, lookbehind or \\p in a regular expression: the devices' JS engine lacks them.");
      }
      if (functionOf(node) === outer && /[gy][a-z]*$/.test(node.text.slice(node.text.lastIndexOf("/")))) {
        report(node, "A JS callback cannot use a top-level regular expression with the flag g or y, which keeps its place between " +
          "calls and differs between devices: write it in the function.");
      }
    }
    if (ts.isCatchClause(node) && node.variableDeclaration && ts.isIdentifier(node.variableDeclaration.name)) {
      const name = node.variableDeclaration.name.text, owner = functionOf(node);
      const names = catches.get(owner) ?? catches.set(owner, new Set()).get(owner)!;
      if (names.has(name)) report(node, `A JS callback cannot name two catch variables of one function "${name}": the devices' JS engine refuses it.`);
      names.add(name);
    }
    if (inner && ts.isBinaryExpression(node) && node.operatorToken.kind >= ts.SyntaxKind.FirstAssignment &&
      node.operatorToken.kind <= ts.SyntaxKind.LastAssignment) write(node.left, "assigns to");
    if (inner && (ts.isPrefixUnaryExpression(node) || ts.isPostfixUnaryExpression(node)) &&
      (node.operator === ts.SyntaxKind.PlusPlusToken || node.operator === ts.SyntaxKind.MinusMinusToken)) write(node.operand, "changes");
    if (inner && ts.isDeleteExpression(node)) write(node.expression, "deletes from");
    if (inner && (ts.isForInStatement(node) || ts.isForOfStatement(node)) && !ts.isVariableDeclarationList(node.initializer)) {
      write(node.initializer as ts.Expression, "assigns to");
    }
    // The constructor and prototype chain lead to the real `Function` and the shared built-in prototypes.
    if ((ts.isPropertyAccessExpression(node) && ["constructor", "__proto__"].includes(node.name.text)) ||
      (ts.isElementAccessExpression(node) && (!ts.isStringLiteral(node.argumentExpression) ||
        ["constructor", "__proto__"].includes(node.argumentExpression.text)) && ts.isIdentifier(rootOf(node)) &&
        !declarationOf(rootOf(node) as ts.Identifier))) {
      report(node, "A JS callback cannot reach a constructor or prototype: it would reach what differs between devices.");
    }
    if (inner && ts.isCallExpression(node) && ts.isPropertyAccessExpression(node.expression) &&
      ts.isIdentifier(node.expression.expression) && node.expression.expression.text === "Object" &&
      !declarationOf(node.expression.expression) && objectWriters.has(node.expression.name.text) && node.arguments[0]) {
      write(node.arguments[0], `changes (Object.${node.expression.name.text})`);
    }
    if (inner && ts.isCallExpression(node) && ts.isPropertyAccessExpression(node.expression) &&
      (arrayMutators.has(node.expression.name.text) || collectionMutators.has(node.expression.name.text))) {
      const binding = topLevel(node.expression.expression);
      const kind = binding && holds(binding);
      // A method named like a mutator on an object of the game's own (`vec.add(a, b)`) is its own business.
      // In a member of one (`state.log.push(x)`), an array's are taken for what they are.
      const member = binding && !ts.isIdentifier(node.expression.expression);
      const mutates = kind === "unknown" || (member && arrayMutators.has(node.expression.name.text)) || (kind === "array" && arrayMutators.has(node.expression.name.text)) ||
        (kind === "collection" && collectionMutators.has(node.expression.name.text));
      if (binding && mutates) {
        report(node, `A JS callback changes top-level "${binding.text}" with ${node.expression.name.text}(), which would keep ` +
          "it between calls and differ between devices; keep state in the class's fields.");
      }
    }
    ts.forEachChild(node, visit);
  };
  visit(bundle);
  return problems;
}
