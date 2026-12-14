import ts from "typescript";
import { callOf, refOf } from "./authoring.js";

// What the definition's run knows and its source does not (docs/compiler.md): which function a
// value is, the enclosing locals it was made with, and what the file's top-level variables hold in the end. JS gives no
// way to ask, so before the definition runs, each function is registered beside a reader of the enclosing locals it
// names, and each file's top-level variables beside readers of them.

/** The definition's global that registers a function: its index in `Rewritten.functions`, itself, its reader. */
export const closureName = "__tetClosure";
/** The definition's global that registers a file's top-level variables: the file's path, the readers. */
export const topLevelName = "__tetTopLevel";
/** The definition's global that counts a pass of a loop: its index in `loops` (docs/compiler.md#running-the-definition). */
export const loopName = "__tetLoop";

/** The definition's global that tests a condition whose value may be a framework one: the value, the condition's index. */
export const conditionName = "__tetCondition";

/** A function made while the definition ran: where it is written, and the enclosing locals it names, read now. */
export interface Closure { node: ts.Node; read: () => Record<string, unknown> }

/** A source file as the definition runs it: `original` maps a position of `text` back to the file. */
export interface Rewritten { text: string; original: (line: number, column: number) => number }

/**
 * Rewrites `file` to register its functions, which join `functions`, and its top-level variables under `path`; to pass
 * each of `conditions` in it through the run's test, by its index (definition.ts `refuseRuntimeConditions`); and to count
 * each pass of each of its loops, which join `loops`.
 */
export function rewriteClosures(file: ts.SourceFile, path: string, checker: ts.TypeChecker, functions: ts.Node[],
  conditions: readonly ts.Node[] = [], loops: ts.Node[] = []): Rewritten {
  const inserts: { at: number; text: string }[] = [];
  const tested = new Map(conditions.filter(item => item.getSourceFile() === file).map(item => [item, conditions.indexOf(item)]));
  let last = "\n";
  const visit = (node: ts.Node): void => {
    // Around everything else at its start and end: a condition may itself be a function.
    const condition = tested.get(node);
    if (condition !== undefined) inserts.push({ at: node.getStart(file), text: `${conditionName}((` });
    visitNode(node);
    if (condition !== undefined) inserts.push({ at: node.end, text: `), ${condition})` });
  };
  const visitNode = (node: ts.Node): void => {
    // Each pass first counts itself; a body that is no block becomes one.
    const loop = ts.isIterationStatement(node, false) ? node.statement : undefined;
    const count = loop ? `${loopName}(${loops.push(node) - 1}); ` : "";
    if (loop && ts.isBlock(loop)) inserts.push({ at: loop.getStart(file) + 1, text: ` ${count}` });
    else if (loop) inserts.push({ at: loop.getStart(file), text: `{ ${count}` });
    // `export default function () {}` is written in place too.
    const unnamed = ts.isFunctionDeclaration(node) && !node.name && !!node.body;
    const written = unnamed || ((ts.isArrowFunction(node) || ts.isFunctionExpression(node)) &&
      !(ts.isNewExpression(node.parent) && node.parent.expression === node));
    const register = (): [string, string] => [`${closureName}(${functions.push(node) - 1}, `,
      `, () => ({ ${enclosingLocals(node, file, checker).join(", ")} }))`];
    const [before, after] = written ? register() : ["", ""];
    if (written) inserts.push({ at: functionStart(node as ts.FunctionLikeDeclaration, file), text: before });
    else if (ts.isFunctionDeclaration(node) && node.name && node.body && (node.parent === file || ts.isBlock(node.parent))) {
      // A function declaration is hoisted to its block's start; a top-level one is only looked up after the run.
      const [start, end] = register(), text = `${start}${node.name.text}${end}; `;
      if (node.parent === file) last += text;
      else inserts.push({ at: node.parent.getStart(file) + 1, text: ` ${text}` });
    }
    ts.forEachChild(node, visit);
    if (written) inserts.push({ at: node.end, text: after });
    if (loop && !ts.isBlock(loop)) inserts.push({ at: loop.end, text: " }" });
  };
  visit(file);
  const names = file.statements.flatMap(statement => ts.isVariableStatement(statement) &&
    !statement.modifiers?.some(item => item.kind === ts.SyntaxKind.DeclareKeyword)
    ? statement.declarationList.declarations.flatMap(item => bound(item.name)) : []);
  last += `${topLevelName}(${JSON.stringify(path)}, { ${names.map(name => `${name}: () => ${name}`).join(", ")} });`;
  inserts.push({ at: file.text.length, text: last });
  inserts.sort((a, b) => a.at - b.at); // Stable: of two ends at one position, the inner function's comes first.

  let text = "", from = 0;
  for (const item of inserts) {
    text += file.text.slice(from, item.at) + item.text;
    from = item.at;
  }
  text += file.text.slice(from);
  const starts = ts.createSourceFile(file.fileName, text, ts.ScriptTarget.Latest).getLineStarts();
  const original = (line: number, column: number) => {
    let at = starts[line] + column, shift = 0;
    for (const item of inserts) {
      if (at < item.at + shift) break;
      if (at < item.at + shift + item.text.length) return item.at;
      shift += item.text.length;
    }
    return at - shift;
  };
  return { text, original };
}

/** Where a function starts, past `export default`. */
export function functionStart(node: ts.FunctionLikeDeclaration, file: ts.SourceFile): number {
  const modifier = node.modifiers?.filter(item => item.kind !== ts.SyntaxKind.AsyncKeyword && !ts.isDecorator(item)).at(-1);
  return modifier ? modifier.end + /^\s*/.exec(file.text.slice(modifier.end))![0].length : node.getStart(file);
}

/** The names a declaration binds. */
function bound(name: ts.BindingName): string[] {
  return ts.isIdentifier(name) ? [name.text] : name.elements.flatMap(item => ts.isOmittedExpression(item) ? [] : bound(item.name));
}

/** A type, which a callback's bundle drops; not a class's `extends`, whose node is one too. */
export function isType(node: ts.Node): boolean {
  return (ts.isTypeNode(node) && !(ts.isExpressionWithTypeArguments(node) && ts.isHeritageClause(node.parent) &&
    node.parent.token === ts.SyntaxKind.ExtendsKeyword)) || ts.isInterfaceDeclaration(node) || ts.isTypeAliasDeclaration(node);
}

/** The names `fn` uses that are locals or parameters of what it is written in. */
function enclosingLocals(fn: ts.Node, file: ts.SourceFile, checker: ts.TypeChecker): string[] {
  const names = new Set<string>();
  const visit = (node: ts.Node): void => {
    if (isType(node)) return;
    if (ts.isIdentifier(node) && isValueReference(node)) {
      const declaration = declarationOf(node, checker);
      if (declaration && declaration.getSourceFile() === file && !inside(declaration, fn) && !isTopLevel(declaration)) names.add(node.text);
    }
    ts.forEachChild(node, visit);
  };
  visit(fn);
  return [...names];
}

/** What an identifier refers to, if that is no import. */
export function declarationOf(node: ts.Identifier, checker: ts.TypeChecker): ts.Declaration | undefined {
  const symbol = ts.isShorthandPropertyAssignment(node.parent) && node.parent.name === node
    ? checker.getShorthandAssignmentValueSymbol(node.parent) : checker.getSymbolAtLocation(node);
  if (!symbol || symbol.flags & ts.SymbolFlags.Alias) return;
  // Of an overloaded function, the one with the code.
  return symbol.declarations?.find(item => ts.isFunctionDeclaration(item) && item.body) ?? symbol.valueDeclaration ?? symbol.declarations?.[0];
}

export function inside(node: ts.Node, container: ts.Node): boolean {
  return node.pos >= container.pos && node.end <= container.end && node.getSourceFile() === container.getSourceFile();
}

/** The top-level statement a node is in. */
export function statementOf(node: ts.Node): ts.Statement | undefined {
  let at = node;
  while (at.parent && !ts.isSourceFile(at.parent)) at = at.parent;
  return at.parent ? at as ts.Statement : undefined;
}

export function isTopLevel(declaration: ts.Node): boolean {
  const statement = statementOf(declaration);
  return !!statement && ownBinding(declaration, statement);
}

/**
 * `value` as JS source, if it is plain data: numbers, strings, booleans, null, undefined, and arrays and plain objects of
 * them. Otherwise undefined.
 */
export function literal(value: unknown, depth = 0): string | undefined {
  if (value === undefined) return "undefined";
  if (value === null || typeof value === "string" || typeof value === "boolean") return JSON.stringify(value);
  if (typeof value === "number") return Object.is(value, -0) ? "-0" : String(value);
  if (typeof value !== "object" || depth > 8 || callOf(value) || refOf(value)) return;
  if (Array.isArray(value)) {
    const items = Array.from(value, item => literal(item, depth + 1));
    return items.includes(undefined) ? undefined : `[${items.join(", ")}]`;
  }
  const prototype = Object.getPrototypeOf(value);
  if (prototype !== Object.prototype && prototype !== null) return;
  // Not a built-in namespace such as Math or JSON, whose members are not its entries.
  if (Object.prototype.toString.call(value) !== "[object Object]") return;
  const entries = Object.entries(value).map(([key, item]) => [key, literal(item, depth + 1)] as const);
  return entries.some(([key, item]) => item === undefined || key === "__proto__") ? undefined
    : `{ ${entries.map(([key, item]) => `${JSON.stringify(key)}: ${item}`).join(", ")} }`;
}

/**
 * Whether `declaration` is one of top-level `statement`'s own bindings (a `const`, `let` or `var` name, a function, a
 * class or an enum), not a local or parameter of a function inside it.
 */
function ownBinding(declaration: ts.Node, statement: ts.Statement): boolean {
  if (ts.isFunctionDeclaration(statement) || ts.isClassDeclaration(statement) || ts.isEnumDeclaration(statement)) {
    return declaration === statement;
  }
  if (!ts.isVariableStatement(statement)) return false;
  return statement.declarationList.declarations.some(item => item === declaration ||
    (ts.isBindingElement(declaration) && declaration.pos >= item.name.pos && declaration.end <= item.name.end));
}

/** An identifier that names a value, not a property, a label or a declaration's own name. */
export function isValueReference(node: ts.Identifier): boolean {
  const parent = node.parent;
  if ((ts.isPropertyAccessExpression(parent) && parent.name === node) ||
    (ts.isPropertyAssignment(parent) && parent.name === node) ||
    (ts.isMethodDeclaration(parent) && parent.name === node) ||
    (ts.isPropertyDeclaration(parent) && parent.name === node) ||
    (ts.isGetAccessor(parent) || ts.isSetAccessor(parent)) && parent.name === node ||
    (ts.isBindingElement(parent) && parent.propertyName === node) ||
    ts.isLabeledStatement(parent) || ts.isBreakOrContinueStatement(parent) ||
    ts.isImportSpecifier(parent) || ts.isExportSpecifier(parent) || ts.isImportClause(parent) ||
    ts.isNamespaceImport(parent) || ts.isQualifiedName(parent) || ts.isPropertySignature(parent) ||
    ts.isMetaProperty(parent)) return false;
  return true;
}
