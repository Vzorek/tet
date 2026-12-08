import { runInNewContext } from "node:vm";
import ts from "typescript";
import { es5Violations } from "./adapter-bundle.js";
import type { Field } from "./native-model.js";

/** GAME1017: a malformed invariant (error), or invariants that nothing checks in this package (warning). */
export const invariantCode = 1017;

/** What reading invariants needs of the class reader. */
export interface InvariantReader {
  program: ts.Program;
  callKind(call: ts.CallExpression): string | undefined;
  resolve(node: ts.Expression): ts.Expression;
  literal(node: ts.Expression): unknown;
  /** The package's classes, in class index order, with their fields. */
  classes: readonly { definition: ts.Expression; name: string; fields: readonly Field[] }[];
  fail(node: ts.Node | undefined, message: string, code?: number): never;
}

/** One invariant, lowered: its name and an ES5 function expression (`of` set: over one state of that class). */
interface Lowered { name: string; of?: string; check: string }

/**
 * The package's invariant bundle (tet/docs/neighborhood-interactions.md#game-invariants), or undefined when it declares
 * none: `cls.invariant(name, state => ...)` statements and `definePackage({ invariants })`, lowered to ES5 with the
 * class tables and the runtime that checks them over the root's snapshots.
 */
export function invariantBundle(
  reader: InvariantReader, perDevice: readonly ts.CallExpression[], gameWide: ts.Expression | undefined,
): string | undefined {
  const { callKind, resolve } = reader;
  const fail: InvariantReader["fail"] = reader.fail;
  const lowered: Lowered[] = [];
  const named = (node: ts.Expression | undefined) => {
    const name = node && reader.literal(node);
    if (typeof name !== "string" || !name || Buffer.byteLength(name, "utf8") > 255) {
      fail(node, "An invariant's name must be a literal string of 1 to 255 bytes.", invariantCode);
    }
    if (lowered.some(item => item.name === name)) fail(node, `Duplicate invariant "${name}".`, invariantCode);
    return name;
  };
  const classOf = (node: ts.Expression) => reader.classes.find(item => item.definition === resolve(node));
  const field = (input: ts.Expression): string => {
    const node = resolve(input);
    const section = ts.isPropertyAccessExpression(node) ? resolve(node.expression) : undefined;
    const owner = section && ts.isPropertyAccessExpression(section) && section.name.text === "state"
      ? classOf(section.expression) : undefined;
    const found = owner?.fields.find(item => (item.section ?? "state") === "state" &&
      item.name === (node as ts.PropertyAccessExpression).name.text);
    if (!owner || !found || (found.codecKind !== "number" && found.codecKind !== "device")) {
      fail(input, "An invariant reads number and device id fields of a class's state, as `cls.state.field`.", invariantCode);
    }
    return JSON.stringify([owner.name, found.name]);
  };
  const aggregate = (input: ts.Expression): string => {
    const node = resolve(input);
    if (ts.isNumericLiteral(node)) return String(reader.literal(node));
    const kind = ts.isCallExpression(node) ? callKind(node) : undefined;
    const call = node as ts.CallExpression;
    switch (kind) {
      case "total": return `total(g, [${call.arguments.map(field).join(", ")}])`;
      case "highest": return `extreme(g, ${field(call.arguments[0])}, Math.max)`;
      case "lowest": return `extreme(g, ${field(call.arguments[0])}, Math.min)`;
      case "count": {
        const owner = classOf(call.arguments[0]);
        if (!owner) fail(call.arguments[0], "count takes a device class of this package.", invariantCode);
        return `g[${JSON.stringify(owner.name)}].length`;
      }
    }
    fail(input, "Compare an aggregate (total, highest, lowest, count) with a literal number or another aggregate.", invariantCode);
  };
  const check = (input: ts.Expression): string => {
    const node = resolve(input);
    if (ts.isArrowFunction(node) || ts.isFunctionExpression(node)) return lower(reader, node);
    const kind = ts.isCallExpression(node) ? callKind(node) : undefined;
    const call = node as ts.CallExpression;
    const comparisons: Record<string, string> = { "Aggregate.atMost": "<=", "Aggregate.atLeast": ">=", "Aggregate.equals": "===" };
    let body: string;
    if (kind && comparisons[kind] && ts.isPropertyAccessExpression(call.expression)) {
      body = `${aggregate(call.expression.expression)} ${comparisons[kind]} ${aggregate(call.arguments[0])}`;
    } else if (kind === "exactlyOne") {
      body = `holders(g, ${field(call.arguments[0])}) === 1`;
    } else if (kind === "conserved") {
      const fields = `[${call.arguments.map(field).join(", ")}]`;
      body = `total(g, ${fields}) === total(start(), ${fields})`;
    } else {
      fail(input, "An invariant checks a function, an aggregate comparison, exactlyOne or conserved.", invariantCode);
    }
    return `function (g, start) { return ${body}; }`;
  };

  for (const call of perDevice) {
    const owner = ts.isPropertyAccessExpression(call.expression) ? classOf(call.expression.expression) : undefined;
    if (!owner) fail(call, "Declare an invariant on an exported device class.", invariantCode);
    const name = named(call.arguments[0]);
    const node = call.arguments[1] && resolve(call.arguments[1]);
    if (!node || !(ts.isArrowFunction(node) || ts.isFunctionExpression(node))) {
      fail(call.arguments[1] ?? call, "A class's invariant is a function of one device's state.", invariantCode);
    }
    lowered.push({ name, of: owner.name, check: lower(reader, node) });
  }
  const list = gameWide && resolve(gameWide);
  if (gameWide && !(list && ts.isArrayLiteralExpression(list))) fail(gameWide, "Declare invariants as a static array.", invariantCode);
  for (const element of list && ts.isArrayLiteralExpression(list) ? list.elements : []) {
    const call = resolve(element);
    if (!ts.isCallExpression(call) || callKind(call) !== "invariant" || call.arguments.length !== 2) {
      fail(element, "Declare each game-wide invariant with invariant(name, check).", invariantCode);
    }
    lowered.push({ name: named(call.arguments[0]), check: check(call.arguments[1]) });
  }
  if (!lowered.length) return;

  const tables = reader.classes.map(({ name, fields }) => ({
    name, fields: Object.fromEntries(fields.flatMap((item, index) =>
      (item.section ?? "state") === "state" && (item.codecKind === "number" || item.codecKind === "device") ? [[item.name, index]] : [])),
  }));
  const code = `(function () {\nvar classes = ${JSON.stringify(tables)};\nvar invariants = [\n${lowered.map(item =>
    `  { of: ${item.of === undefined ? "undefined" : JSON.stringify(item.of)}, check: ${item.check} }`).join(",\n")}\n];\n` +
    `var names = ${JSON.stringify(lowered.map(item => item.name))};\n${runtime}})();\n`;
  const syntax = es5Violations(code);
  if (syntax.length) fail(gameWide ?? perDevice[0], `The invariants do not lower to ES5: ${syntax.join(", ")}.`, invariantCode);
  const problem = probe(code);
  if (problem) fail(gameWide ?? perDevice[0], `The invariants do not load: ${problem}`, invariantCode);
  return code;
}

// Checks every invariant over one view's rows, `[class index, device id, value 0, value 1, ...]` (`api.rows(view)`);
// `start()` reads the devices' initial states only when a check asks for them. Returns the failures: `[invariant]`, or
// `[invariant, device ids...]` for one of a class. An invariant that throws does not hold.
const runtime = `var api = __mjaculusModules["tet-invariants"];
function snapshot(rows) {
  var game = {};
  for (var c = 0; c < classes.length; ++c) game[classes[c].name] = [];
  for (var i = 0; i < rows.length; ++i) {
    var type = classes[rows[i][0]];
    if (!type) continue;
    var state = {};
    for (var name in type.fields) {
      if (Object.prototype.hasOwnProperty.call(type.fields, name)) state[name] = rows[i][2 + type.fields[name]];
    }
    game[type.name].push({ id: rows[i][1], state: state });
  }
  return game;
}
function total(game, fields) {
  var sum = 0;
  for (var i = 0; i < fields.length; ++i) {
    var list = game[fields[i][0]];
    for (var j = 0; j < list.length; ++j) sum += list[j].state[fields[i][1]];
  }
  return sum;
}
function extreme(game, field, pick) {
  var list = game[field[0]], out;
  for (var j = 0; j < list.length; ++j) out = out === undefined ? list[j].state[field[1]] : pick(out, list[j].state[field[1]]);
  return out === undefined ? 0 : out;
}
function holders(game, field) {
  var held = 0, list = game[field[0]];
  for (var j = 0; j < list.length; ++j) if (list[j].state[field[1]] !== 0) ++held;
  return held;
}
function holds(check, value, start) {
  try {
    return !!check(value, start);
  } catch (error) {
    return false;
  }
}
api.register(names, function (view) {
  var game = snapshot(api.rows(view)), first, failed = [];
  var start = function () { return first || (first = snapshot(api.rows(2))); };
  for (var i = 0; i < invariants.length; ++i) {
    var item = invariants[i];
    if (item.of === undefined) {
      if (!holds(item.check, game, start)) failed.push([i]);
      continue;
    }
    var ids = [i], list = game[item.of];
    for (var j = 0; j < list.length; ++j) if (!holds(item.check, list[j].state)) ids.push(list[j].id);
    if (ids.length > 1) failed.push(ids);
  }
  return failed;
});
`;

/**
 * An invariant's function as ES5: it may use only its parameters, its own variables and standard JavaScript, as it
 * runs on the root without the game's modules.
 */
function lower(reader: InvariantReader, fn: ts.ArrowFunction | ts.FunctionExpression): string {
  const fail: InvariantReader["fail"] = reader.fail;
  const checker = reader.program.getTypeChecker();
  const inside = (node: ts.Node) => node.pos >= fn.pos && node.end <= fn.end && node.getSourceFile() === fn.getSourceFile();
  const visit = (node: ts.Node): void => {
    if (ts.isTypeNode(node)) return;
    if (ts.isPropertyAccessExpression(node)) return visit(node.expression);
    if (ts.isPropertyAssignment(node)) return visit(node.initializer);
    if (ts.isBindingElement(node)) {
      if (node.initializer) visit(node.initializer);
      return visit(node.name);
    }
    if (ts.isIdentifier(node)) {
      const symbol = checker.getSymbolAtLocation(node);
      const outside = symbol?.declarations?.find(declaration => !inside(declaration) &&
        !reader.program.isSourceFileDefaultLibrary(declaration.getSourceFile()));
      if (outside) {
        fail(node, `An invariant's function may use only its parameters, its own variables and standard ` +
          `JavaScript; "${node.text}" is declared outside it.`, invariantCode);
      }
    }
    ts.forEachChild(node, visit);
  };
  visit(fn);
  if (fn.asteriskToken || ts.getModifiers(fn)?.some(item => item.kind === ts.SyntaxKind.AsyncKeyword)) {
    fail(fn, "An invariant's function runs synchronously: no async function or generator.", invariantCode);
  }
  const output = ts.transpileModule(`var check = (${fn.getText()});\n`, { compilerOptions: {
    target: ts.ScriptTarget.ES5, module: ts.ModuleKind.None, removeComments: true,
  } }).outputText;
  return `(function () {\n${output}return check;\n})()`;
}

/** Loads the bundle against a stub: it must register once, a list of names and a check function. */
function probe(code: string): string | undefined {
  const calls: unknown[][] = [];
  try {
    runInNewContext(code, { __mjaculusModules: { "tet-invariants": { register: (...args: unknown[]) => calls.push(args), rows: () => [] } } },
      { timeout: 1000 });
  } catch (error) {
    const message = (error as { message?: unknown } | null)?.message;
    return typeof message === "string" ? message : String(error);
  }
  if (calls.length !== 1 || !Array.isArray(calls[0][0]) || typeof calls[0][1] !== "function") return "it must register once.";
}
