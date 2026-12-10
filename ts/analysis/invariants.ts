import ts from "typescript";
import { refOf, type Call } from "./authoring.js";
import { argOf, argsOf, callIn, itemsOf, literalOf, ownerOf, type Definition, type Expr } from "./definition.js";
import { es5Violations } from "./adapter-core.js";
import { utf8Length } from "./setup-keys.js";
import { InvalidDefinition, type Field } from "./game-model.js";

/** GAME1017: a malformed invariant (error), or invariants that nothing checks in this package (warning). */
export const invariantCode = 1017;

/** What reading invariants needs of the class reader. */
export interface InvariantReader {
  definition: Definition;
  /** The package's classes, in class index order, with their fields; an invariant cannot read a guest class. */
  classes: readonly { definition: object; name: string; fields: readonly Field[]; guest: boolean }[];
  /** The package's shared values, which no invariant reads yet, and the class that declares them. */
  shared: readonly string[];
  root: string | undefined;
  fail(where: Expr | Call | undefined, message: string, code?: number): never;
}

/** One invariant, lowered: its name and an ES5 function expression (`of` set: over one state of that class). */
interface Lowered { name: string; of?: string; check: string }

/**
 * The package's invariant bundle (tet/docs/neighborhood-interactions.md#game-invariants), or undefined when it declares
 * none: `cls.invariant(name, state => ...)` calls and `definePackage({ invariants })`, lowered to ES5 with the
 * class tables and the runtime that checks them over the root's snapshots.
 */
export function invariantBundle(
  reader: InvariantReader, perDevice: readonly Call[], gameWide: Expr | undefined,
): string | undefined {
  const fail: InvariantReader["fail"] = reader.fail;
  const lowered: Lowered[] = [];
  const named = (node: Expr | undefined) => {
    const name = literalOf(node);
    if (typeof name !== "string" || !name || utf8Length(name) > 255) {
      fail(node, "An invariant's name must be a literal string of 1 to 255 bytes.", invariantCode);
    }
    if (lowered.some(item => item.name === name)) fail(node, `Duplicate invariant "${name}".`, invariantCode);
    return name;
  };
  const classOf = (node: Expr, value = node.value) => {
    const found = reader.classes.find(item => item.definition === value);
    if (!found?.guest) return found;
    fail(node, `Guest class "${found.name}" cannot be read by an invariant: its views on the root have no setup start.`, invariantCode);
  };
  const fieldRef = (input: Expr) => {
    const ref = refOf(input.value);
    const part = ref?.kind === "field" && (ref.section === "state" || ref.section === "params") ? ref.section : undefined;
    // A guest class is refused at the class the field is read from: `card` of `card.state.n`.
    const of: Expr = { value: input.value, at: { ...input.at, path: [...input.at.path, { object: true }, { object: true }] } };
    const owner = part && ref?.kind === "field" ? classOf(of, ref.cls) : undefined;
    const found = owner?.fields.find(item => (item.section ?? "state") === part && item.name === (ref as { name: string }).name);
    if (!owner || !found || (found.codecKind !== "number" && found.codecKind !== "device")) {
      fail(input, "An invariant reads number and device id fields of a class's state or setup values, as `cls.state.field` or `cls.params.field`.", invariantCode);
    }
    return { owner, found, section: part! };
  };
  const field = (input: Expr): string => {
    const { owner, found } = fieldRef(input);
    return JSON.stringify([owner.name, found.name]);
  };
  // The field's total in the devices' initial states: the root's `start(class index, value index)`.
  const initial = (input: Expr) => {
    const { owner: { name }, found: { name: key }, section } = fieldRef(input);
    const owner = reader.classes.findIndex(item => item.name === name);
    return `start(${owner}, ${reader.classes[owner].fields.findIndex(item =>
      item.name === key && (item.section ?? "state") === section)})`;
  };
  const aggregate = (input: Expr | undefined): string => {
    if (typeof input?.value === "number") return String(input.value);
    const call = callIn(input?.value);
    switch (call?.kind) {
      case "total": return `total(g, [${argsOf(call).map(field).join(", ")}])`;
      case "highest": return `extreme(g, ${field(argOf(call, 0)!)}, Math.max)`;
      case "lowest": return `extreme(g, ${field(argOf(call, 0)!)}, Math.min)`;
      case "count": {
        const owner = argOf(call, 0) && classOf(argOf(call, 0)!);
        if (!owner) fail(argOf(call, 0), "count takes a device class of this package.", invariantCode);
        return `g[${JSON.stringify(owner.name)}].length`;
      }
    }
    fail(input, "Compare an aggregate (total, highest, lowest, count) with a literal number or another aggregate.", invariantCode);
  };
  const check = (input: Expr | undefined): string => {
    if (input && typeof input.value === "function") return lower(reader, input);
    const call = callIn(input?.value);
    const kind = call?.kind;
    const comparisons: Record<string, string> = { "Aggregate.atMost": "<=", "Aggregate.atLeast": ">=", "Aggregate.equals": "===" };
    let body: string;
    if (call && kind && comparisons[kind]) {
      body = `${aggregate(ownerOf(call))} ${comparisons[kind]} ${aggregate(argOf(call, 0))}`;
    } else if (call && kind === "exactlyOne") {
      body = `holders(g, ${field(argOf(call, 0)!)}) === 1`;
    } else if (call && kind === "conserved") {
      body = `total(g, [${argsOf(call).map(field).join(", ")}]) === ${argsOf(call).map(initial).join(" + ")}`;
    } else {
      fail(input, "An invariant checks a function, an aggregate comparison, exactlyOne or conserved.", invariantCode);
    }
    return `function (g, start) { return ${body}; }`;
  };

  for (const call of perDevice) {
    const owner = classOf(ownerOf(call));
    if (!owner) fail(call, "Declare an invariant on an exported device class.", invariantCode);
    const name = named(argOf(call, 0));
    const fn = argOf(call, 1);
    if (!fn || typeof fn.value !== "function") {
      fail(fn ?? call, "A class's invariant is a function of one device's state.", invariantCode);
    }
    lowered.push({ name, of: owner.name, check: lower(reader, fn) });
  }
  const list = itemsOf(gameWide);
  if (gameWide && !list) fail(gameWide, "Declare invariants as a static array.", invariantCode);
  for (const element of list ?? []) {
    const call = callIn(element.value, "invariant");
    if (!call || call.args.length !== 2) {
      fail(element, "Declare each game-wide invariant with invariant(name, check).", invariantCode);
    }
    lowered.push({ name: named(argOf(call, 0)), check: check(argOf(call, 1)) });
  }
  if (!lowered.length) return;

  // An invariant reads one state per device, setup values beside state fields, by name: a name in both is ambiguous.
  for (const { definition, name, fields } of reader.classes) {
    const read = fields.filter(item => item.codecKind === "number" || item.codecKind === "device");
    const clash = read.find(item => (item.section ?? "state") !== "state" &&
      read.some(other => other.name === item.name && (other.section ?? "state") === "state"));
    if (clash) {
      fail({ value: definition, at: { call: callIn(definition), path: [] } }, `Class "${name}" has a setup value and a state field both named "${clash.name}", which an ` +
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
 * The shared value an invariant's function names: a game-wide one's `game` is untyped, so a name counts unless another
 * class has a field of it and the function does not name the singleton class.
 */
function sharedRead({ classes, shared, root }: InvariantReader, fn: ts.Node): string | undefined {
  const names = new Set<string>();
  const visit = (node: ts.Node): void => {
    if (ts.isIdentifier(node) || ts.isStringLiteralLike(node)) names.add(node.text);
    ts.forEachChild(node, visit);
  };
  visit(fn);
  return shared.find(name => names.has(name) &&
    (names.has(root!) || !classes.some(item => item.fields.some(field => field.name === name))));
}

/**
 * An invariant's function as ES5 syntax: it may use only its parameters, its own variables and the library mQuickJS
 * provides, as it runs on the root without the game's modules. Its text is the source's, where the definition gave it:
 * a function expression, or a const initialised with one.
 */
function lower(reader: InvariantReader, input: Expr): string {
  const fail: InvariantReader["fail"] = reader.fail;
  const program = reader.definition.program;
  const checker = program.getTypeChecker();
  let fn: ts.Node = reader.definition.node(input.at);
  while (ts.isParenthesizedExpression(fn) || ts.isAsExpression(fn) || ts.isSatisfiesExpression(fn)) fn = fn.expression;
  if (ts.isIdentifier(fn)) {
    const symbol = checker.getSymbolAtLocation(fn);
    const declaration = (symbol && symbol.flags & ts.SymbolFlags.Alias ? checker.getAliasedSymbol(symbol) : symbol)?.valueDeclaration;
    // Only a const: a `let` or `var` may hold another function by the time the invariant is declared.
    if (declaration && ts.isVariableDeclaration(declaration) && declaration.initializer &&
      ts.getCombinedNodeFlags(declaration) & ts.NodeFlags.Const) fn = declaration.initializer;
  }
  if (!ts.isArrowFunction(fn) && !ts.isFunctionExpression(fn)) {
    fail(input, "An invariant's function must be written where the invariant is declared, or as a const: its text runs on the root.", invariantCode);
  }
  const node = fn;
  const read = sharedRead(reader, node);
  if (read) fail(input, `An invariant cannot read shared value "${read}" yet.`, invariantCode);
  const inside = (item: ts.Node) => item.pos >= node.pos && item.end <= node.end && item.getSourceFile() === node.getSourceFile();
  const visit = (item: ts.Node): void => {
    if (ts.isTypeNode(item)) return;
    if (ts.isPropertyAccessExpression(item)) return visit(item.expression);
    if (ts.isPropertyAssignment(item)) return visit(item.initializer);
    if (ts.isBindingElement(item)) {
      if (item.initializer) visit(item.initializer);
      return visit(item.name);
    }
    if (ts.isIdentifier(item)) {
      const symbol = checker.getSymbolAtLocation(item);
      const outside = symbol?.declarations?.find(declaration => !inside(declaration) &&
        !program.isSourceFileDefaultLibrary(declaration.getSourceFile()));
      if (outside) {
        throw new InvalidDefinition(item, `An invariant's function may use only its parameters, its own variables and the library ` +
          `mQuickJS provides; "${item.text}" is declared outside it.`, invariantCode);
      }
    }
    ts.forEachChild(item, visit);
  };
  visit(node);
  if (node.asteriskToken || ts.getModifiers(node)?.some(item => item.kind === ts.SyntaxKind.AsyncKeyword)) {
    fail(input, "An invariant's function runs synchronously: no async function or generator.", invariantCode);
  }
  const output = ts.transpileModule(`var check = (${node.getText()});\n`, { compilerOptions: {
    target: ts.ScriptTarget.ES5, module: ts.ModuleKind.None, removeComments: true,
  } }).outputText;
  return `(function () {\n${output}return check;\n})()`;
}
