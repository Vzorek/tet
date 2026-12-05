import ts from "typescript";

export type Literal = string | number | bigint | boolean | null | Literal[] | { [key: string]: Literal };

const arrayMutators = new Set(["copyWithin", "fill", "pop", "push", "reverse", "shift", "sort", "splice", "unshift"]);
const objectMutators = new Set(["assign", "defineProperties", "defineProperty", "setPrototypeOf"]);
const reflectMutators = new Set(["defineProperty", "deleteProperty", "set", "setPrototypeOf"]);

export function expressions(
  checker: ts.TypeChecker,
  sourceFiles: readonly ts.SourceFile[],
  { rejectDuplicateProperties = false } = {},
) {
  const written = new Set<ts.Expression>();
  function mutableArray(node: ts.Expression): boolean {
    const type = checker.getTypeAtLocation(node);
    return (type.flags & (ts.TypeFlags.Any | ts.TypeFlags.Unknown)) !== 0 || checker.isArrayLikeType(type);
  }
  function symbol(node: ts.Node): ts.Symbol | undefined {
    const direct = checker.getSymbolAtLocation(node);
    return direct && (direct.flags & ts.SymbolFlags.Alias) ? checker.getAliasedSymbol(direct) : direct;
  }

  function initializer(
    node: ts.Expression, respectWrites: boolean, seen: Set<ts.Expression>,
  ): ts.Expression | undefined {
    if (ts.isIdentifier(node) && ts.isShorthandPropertyAssignment(node.parent) && node.parent.name === node) {
      const value = checker.getShorthandAssignmentValueSymbol(node.parent);
      return constInitializer(value);
    }
    if (ts.isPropertyAccessExpression(node) || ts.isElementAccessExpression(node)) {
      if (node.questionDotToken) return;
      const key = ts.isPropertyAccessExpression(node) ? node.name.text :
        staticKey(resolve(node.argumentExpression, respectWrites, seen));
      if (key === undefined) return;
      const owner = resolve(node.expression, respectWrites, seen);
      if (respectWrites && written.has(owner)) return;
      if (ts.isObjectLiteralExpression(owner)) {
        return objectProperties(owner, seen, respectWrites)?.get(key);
      }
      if (ts.isArrayLiteralExpression(owner) && /^(0|[1-9][0-9]*)$/.test(key) &&
          !owner.elements.some(ts.isSpreadElement)) {
        const element = owner.elements[Number(key)];
        if (element && !ts.isOmittedExpression(element)) return element;
      }
      return;
    }
    return constInitializer(symbol(node));
  }

  function staticKey(node: ts.Expression): string | undefined {
    return ts.isStringLiteralLike(node) || ts.isNumericLiteral(node) ? node.text : undefined;
  }

  function constInitializer(target: ts.Symbol | undefined): ts.Expression | undefined {
    const declaration = target?.valueDeclaration;
    if (declaration && ts.isVariableDeclaration(declaration) &&
        ts.isVariableDeclarationList(declaration.parent) &&
        (declaration.parent.flags & ts.NodeFlags.Const)) {
      return declaration.initializer;
    }
  }

  function unwrap(node: ts.Expression): ts.Expression {
    while (ts.isParenthesizedExpression(node) || ts.isAsExpression(node) ||
      ts.isTypeAssertionExpression(node) || ts.isSatisfiesExpression(node) ||
      ts.isNonNullExpression(node)) {
      node = node.expression;
    }
    return node;
  }

  function resolve(node: ts.Expression, respectWrites = true, path = new Set<ts.Expression>()): ts.Expression {
    const original = unwrap(node);
    const seen = new Set(path);
    for (;;) {
      node = unwrap(node);
      if (seen.has(node)) return node;
      seen.add(node);
      if (respectWrites && (written.has(node) ||
          ((ts.isPropertyAccessExpression(node) || ts.isElementAccessExpression(node)) &&
           written.has(resolve(node.expression, false, seen))))) return original;
      const next = initializer(node, respectWrites, seen);
      if (!next) return node;
      node = next;
    }
  }

  function referenceSymbol(
    node: ts.Expression, respectWrites = true, seen = new Set<ts.Expression>(),
  ): ts.Symbol | undefined {
    if (ts.isIdentifier(node)) return symbol(node);
    if ((!ts.isPropertyAccessExpression(node) && !ts.isElementAccessExpression(node)) ||
        node.questionDotToken || seen.has(node)) return;
    const active = new Set(seen).add(node);
    const key = ts.isPropertyAccessExpression(node) ? node.name.text :
      staticKey(resolve(node.argumentExpression, respectWrites, active));
    if (key === undefined) return;
    const owner = referenceSymbol(resolve(node.expression, respectWrites, active), respectWrites, active);
    if (!owner || !(owner.flags & ts.SymbolFlags.Module)) return;
    const member = checker.getExportsOfModule(owner).find(item => item.name === key);
    return member && (member.flags & ts.SymbolFlags.Alias ? checker.getAliasedSymbol(member) : member);
  }

  function properties(
    node: ts.Expression, seen = new Set<ts.Expression>(),
  ): Map<string, ts.Expression> | undefined {
    return objectProperties(resolve(node), seen, true);
  }

  function objectProperties(
    object: ts.Expression, seen: Set<ts.Expression>, respectWrites: boolean,
  ): Map<string, ts.Expression> | undefined {
    if ((respectWrites && written.has(object)) || seen.has(object) || !ts.isObjectLiteralExpression(object)) return;
    const active = new Set(seen).add(object);
    const result = new Map<string, ts.Expression>();
    for (const property of object.properties) {
      if (ts.isSpreadAssignment(property)) {
        const entries = objectProperties(resolve(property.expression, respectWrites, active), active, respectWrites);
        if (!entries) return;
        for (const [name, value] of entries) {
          if (rejectDuplicateProperties && result.has(name)) return;
          result.set(name, value);
        }
        continue;
      }
      if (!ts.isPropertyAssignment(property) && !ts.isShorthandPropertyAssignment(property)) return;
      const name = property.name;
      const key = ts.isIdentifier(name) ? name.text : ts.isComputedPropertyName(name)
        ? staticKey(resolve(name.expression, respectWrites, active)) : staticKey(name);
      if (key === undefined || key === "__proto__" || (rejectDuplicateProperties && result.has(key))) return;
      result.set(key, ts.isPropertyAssignment(property) ? property.initializer : property.name);
    }
    return result;
  }

  function literal(input: ts.Expression, seen = new Set<ts.Expression>()): Literal | undefined {
    const node = resolve(input);
    if (seen.has(node) || written.has(node)) return;
    const active = new Set(seen).add(node);
    if (ts.isStringLiteralLike(node)) return node.text;
    if (ts.isNumericLiteral(node)) {
      const value = Number(node.text);
      return Number.isFinite(value) ? value : undefined;
    }
    if (ts.isBigIntLiteral(node)) return BigInt(node.text.slice(0, -1));
    if (ts.isPrefixUnaryExpression(node) && node.operator === ts.SyntaxKind.MinusToken) {
      if (ts.isBigIntLiteral(node.operand)) return -BigInt(node.operand.text.slice(0, -1));
      if (ts.isNumericLiteral(node.operand)) {
        const value = -Number(node.operand.text);
        return Number.isFinite(value) ? value : undefined;
      }
    }
    if (node.kind === ts.SyntaxKind.TrueKeyword) return true;
    if (node.kind === ts.SyntaxKind.FalseKeyword) return false;
    if (node.kind === ts.SyntaxKind.NullKeyword) return null;
    if (ts.isArrayLiteralExpression(node)) {
      const result: Literal[] = [];
      for (const element of node.elements) {
        const value = literal(element, active);
        if (value === undefined) return;
        result.push(value);
      }
      return result;
    }
    const entries = properties(node);
    if (entries) {
      const result: Record<string, Literal> = Object.create(null);
      for (const [key, expression] of entries) {
        const value = literal(expression, active);
        if (value === undefined) return;
        result[key] = value;
      }
      return result;
    }
  }

  function markWrite(target: ts.Expression): void {
    target = unwrap(target);
    if (ts.isPropertyAccessExpression(target) || ts.isElementAccessExpression(target)) {
      markWrite(target.expression);
    }
    written.add(resolve(target, false));
  }

  function markAssignment(target: ts.Expression): void {
    target = unwrap(target);
    if (ts.isPropertyAccessExpression(target) || ts.isElementAccessExpression(target)) {
      markWrite(target.expression);
    } else {
      markWrite(target);
    }
  }

  function scanWrites(node: ts.Node): void {
    if (ts.isBinaryExpression(node) && node.operatorToken.kind >= ts.SyntaxKind.FirstAssignment &&
        node.operatorToken.kind <= ts.SyntaxKind.LastAssignment) {
      markAssignment(node.left);
    } else if ((ts.isPostfixUnaryExpression(node) || ts.isPrefixUnaryExpression(node)) &&
        (node.operator === ts.SyntaxKind.PlusPlusToken || node.operator === ts.SyntaxKind.MinusMinusToken)) {
      markAssignment(node.operand);
    } else if (ts.isDeleteExpression(node)) {
      markAssignment(node.expression);
    } else if (ts.isCallExpression(node) && ts.isPropertyAccessExpression(node.expression)) {
      const { expression: owner, name } = node.expression;
      // Only an array's mutators write: a timeline event's `push` (authoring API) leaves its handle as declared.
      if (arrayMutators.has(name.text) && mutableArray(owner)) markWrite(owner);
      if (ts.isIdentifier(owner) && node.arguments[0] &&
          ((owner.text === "Object" && objectMutators.has(name.text)) ||
           (owner.text === "Reflect" && reflectMutators.has(name.text)))) {
        markWrite(node.arguments[0]);
      }
    }
    ts.forEachChild(node, scanWrites);
  }

  function scanEscapes(knownCall: (call: ts.CallExpression) => boolean): void {
    const visited = new Set<ts.Expression>();
    function escape(argument: ts.Expression): void {
      const resolved = resolve(argument, false);
      if (visited.has(resolved)) return;
      visited.add(resolved);
      if (ts.isArrayLiteralExpression(resolved)) {
        for (const item of resolved.elements) escape(ts.isSpreadElement(item) ? item.expression : item);
      } else if (ts.isObjectLiteralExpression(resolved)) {
        for (const property of resolved.properties) {
          if (ts.isPropertyAssignment(property)) escape(property.initializer);
          if (ts.isShorthandPropertyAssignment(property)) escape(property.name);
          if (ts.isSpreadAssignment(property)) escape(property.expression);
        }
      } else if (ts.isConditionalExpression(resolved)) {
        escape(resolved.whenTrue);
        escape(resolved.whenFalse);
      } else {
        return;
      }
      markWrite(argument);
    }

    function visit(node: ts.Node): void {
      if ((ts.isCallExpression(node) && !knownCall(node)) || ts.isNewExpression(node)) {
        for (const argument of node.arguments ?? []) {
          const value = ts.isSpreadElement(argument) ? argument.expression : argument;
          escape(value);
        }
      }
      ts.forEachChild(node, visit);
    }

    for (const file of sourceFiles) visit(file);
  }

  for (const file of sourceFiles) scanWrites(file);
  return { symbol, referenceSymbol, resolve, unwrap, properties, literal, scanEscapes };
}
