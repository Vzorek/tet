import ts from "typescript";
import { es5Violations } from "./adapter-core.js";
import { utf8Length } from "./setup-keys.js";
import type { Field } from "./game-model.js";

/** GAME1017: a malformed invariant (error), or invariants that nothing checks in this package (warning). */
export const invariantCode = 1017;

/** What reading invariants needs of the class reader. */
export interface InvariantReader {
  program: ts.Program;
  callKind(call: ts.CallExpression): string | undefined;
  resolve(node: ts.Expression): ts.Expression;
  literal(node: ts.Expression): unknown;
  /** The package's classes, in class index order, with their fields; an invariant cannot read a guest class. */
  classes: readonly { definition: ts.Expression; name: string; fields: readonly Field[]; guest: boolean }[];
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
    if (typeof name !== "string" || !name || utf8Length(name) > 255) {
      fail(node, "An invariant's name must be a literal string of 1 to 255 bytes.", invariantCode);
    }
    if (lowered.some(item => item.name === name)) fail(node, `Duplicate invariant "${name}".`, invariantCode);
    return name;
  };
  const classOf = (node: ts.Expression) => {
    const found = reader.classes.find(item => item.definition === resolve(node));
    if (!found?.guest) return found;
    fail(node, `Guest class "${found.name}" cannot be read by an invariant: its views on the root have no setup start.`, invariantCode);
  };
  const field = (input: ts.Expression): string => {
    const node = resolve(input);
    const section = ts.isPropertyAccessExpression(node) ? resolve(node.expression) : undefined;
    const part = section && ts.isPropertyAccessExpression(section) ? section.name.text : undefined;
    const owner = part === "state" || part === "info" ? classOf((section as ts.PropertyAccessExpression).expression) : undefined;
    const found = owner?.fields.find(item => (item.section ?? "state") === part &&
      item.name === (node as ts.PropertyAccessExpression).name.text);
    if (!owner || !found || (found.codecKind !== "number" && found.codecKind !== "device")) {
      fail(input, "An invariant reads number and device id fields of a class's state or setup values, as `cls.state.field` or `cls.info.field`.", invariantCode);
    }
    return JSON.stringify([owner.name, found.name]);
  };
  // The field's total in the devices' initial states: the root's `start(class index, value index)`.
  const initial = (input: ts.Expression) => {
    const [name, key] = JSON.parse(field(input)) as [string, string];
    const section = ((resolve(input) as ts.PropertyAccessExpression).expression as ts.PropertyAccessExpression).name.text;
    const owner = reader.classes.findIndex(item => item.name === name);
    return `start(${owner}, ${reader.classes[owner].fields.findIndex(item =>
      item.name === key && (item.section ?? "state") === section)})`;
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
      body = `total(g, [${call.arguments.map(field).join(", ")}]) === ${call.arguments.map(initial).join(" + ")}`;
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

  // An invariant reads one state per device, setup values beside state fields, by name: a name in both is ambiguous.
  for (const { definition, name, fields } of reader.classes) {
    const read = fields.filter(item => item.codecKind === "number" || item.codecKind === "device");
    const clash = read.find(item => (item.section ?? "state") !== "state" &&
      read.some(other => other.name === item.name && (other.section ?? "state") === "state"));
    if (clash) {
      fail(definition, `Class "${name}" has a setup value and a state field both named "${clash.name}", which an ` +
        "invariant reads by name: rename one.", invariantCode);
    }
  }

  const classes = reader.classes.map(({ name, fields }) => ({
    name, fields: fields.flatMap((item, index) =>
      item.codecKind === "number" || item.codecKind === "device" ? [item.name, index] : []),
  }));
  const code = `(function () {\nvar invariants = [\n${lowered.map(item =>
    `  { of: ${item.of === undefined ? "undefined" : JSON.stringify(item.of)}, check: ${item.check} }`).join(",\n")}\n];\n` +
    `${runtime}return { names: ${JSON.stringify(lowered.map(item => item.name))}, classes: ${JSON.stringify(classes)}, ` +
    `check: check };\n})();\n`;
  const syntax = es5Violations(code);
  if (syntax.length) fail(gameWide ?? perDevice[0], `The invariants do not lower to ES5: ${syntax.join(", ")}.`, invariantCode);
  return code;
}

// Checks every invariant over `game`, every device by class name as `{id, state}`; `start(class index, value index)`,
// for `conserved`, is that field's total in the devices' initial states. Returns the failures, `[invariant, threw,
// device ids...]`, the ids for one of a class. An InternalError (out of memory, a native callback's failure) is the
// check's, not an invariant's.
const runtime = `function total(game, fields) {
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
function outcome(check, value, start) {
  try {
    return check(value, start) ? 0 : 1;
  } catch (error) {
    if (typeof InternalError !== "undefined" && error instanceof InternalError) throw error;
    return 2;
  }
}
function check(game, start) {
  var failed = [];
  for (var i = 0; i < invariants.length; ++i) {
    var item = invariants[i], found = [[i, false], [i, true]];
    if (item.of === undefined) {
      var result = outcome(item.check, game, start);
      if (result) failed.push(found[result - 1]);
      continue;
    }
    for (var j = 0, list = game[item.of]; j < list.length; ++j) {
      var each = outcome(item.check, list[j].state);
      if (each) found[each - 1].push(list[j].id);
    }
    for (var k = 0; k < 2; ++k) if (found[k].length > 2) failed.push(found[k]);
  }
  return failed;
}
`;

/**
 * An invariant's function as ES5 syntax: it may use only its parameters, its own variables and the library mQuickJS
 * provides, as it runs on the root without the game's modules.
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
        fail(node, `An invariant's function may use only its parameters, its own variables and the library ` +
          `mQuickJS provides; "${node.text}" is declared outside it.`, invariantCode);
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
