import { fileURLToPath } from "node:url";
import { resolve as resolvePath } from "node:path";
import ts from "typescript";
import { canonicalJson, type Json, type StableContribution } from "../replication/types.js";
import type { VerificationQuery, VerificationResult } from "../verification/model.js";
import { verify } from "../verification/verifier.js";
import { expressions } from "./expressions.js";
import { ledgerContribution, stableThreshold } from "./stable-literals.js";

const factories = [
  "arbitraryPredicate", "thresholdPredicate", "allPredicates", "anyPredicates", "notPredicate",
  "ledgerEffect", "arbitraryEffect", "defineOperation", "submitStable",
] as const;
type Factory = typeof factories[number];

type Finding = {
  code: 1001 | 1002 | 1003;
  node: ts.Node;
  reason: string;
};

type Declaration = {
  call: ts.CallExpression;
  factory: Factory;
  name: string;
  dependencies: Set<Declaration>;
  findings: Finding[];
  effects?: Set<Declaration>;
  unresolvedEffect?: boolean;
  contribution?: StableContribution;
  verification?: VerificationResult[];
  required: boolean;
};

export interface AnalyzerOptions {
  frameworkFileName?: string;
  resourceLimit?: number;
}

const frameworkFiles = [
  fileURLToPath(new URL("../semantics.ts", import.meta.url)),
  fileURLToPath(new URL("../../semantics.ts", import.meta.url)),
  fileURLToPath(new URL("../semantics.d.ts", import.meta.url)),
];

export interface EmitAnalysis {
  diagnostics: ts.DiagnosticWithLocation[];
  contributions: readonly StableContribution[];
}

export async function analyzeProgram(
  program: ts.Program,
  options: AnalyzerOptions = {},
): Promise<ts.DiagnosticWithLocation[]> {
  return (await analyzeForEmit(program, options)).diagnostics;
}

export async function analyzeForEmit(program: ts.Program, options: AnalyzerOptions = {}): Promise<EmitAnalysis> {
  const checker = program.getTypeChecker();
  const candidates = options.frameworkFileName ? [resolvePath(options.frameworkFileName)] : frameworkFiles;
  const frameworks = new Set(candidates.map(file => program.getSourceFile(file))
    .filter((file): file is ts.SourceFile => file !== undefined));
  if (!frameworks.size) return { diagnostics: [], contributions: [] };
  const sourceFiles = program.getSourceFiles().filter(file =>
    !file.isDeclarationFile && !frameworks.has(file) && !program.isSourceFileFromExternalLibrary(file));
  const expression = expressions(checker, sourceFiles);
  const factorySymbols = new Map<ts.Symbol, Factory>();
  const declarationTypes: ts.Type[] = [];
  for (const framework of frameworks) {
    const moduleSymbol = checker.getSymbolAtLocation(framework);
    if (!moduleSymbol) continue;
    const exports = new Map(checker.getExportsOfModule(moduleSymbol).map(symbol => [
      symbol.name, symbol.flags & ts.SymbolFlags.Alias ? checker.getAliasedSymbol(symbol) : symbol,
    ]));
    for (const factory of factories) {
      const symbol = exports.get(factory);
      if (symbol) factorySymbols.set(symbol, factory);
    }
    const declaration = exports.get("Declaration");
    if (declaration) declarationTypes.push(checker.getDeclaredTypeOfSymbol(declaration));
  }

  function isDeclarationReference(node: ts.Expression): boolean {
    const type = checker.getTypeAtLocation(node);
    if (type.flags & (ts.TypeFlags.Any | ts.TypeFlags.Unknown | ts.TypeFlags.Never)) return false;
    return declarationTypes.some(target => checker.isTypeAssignableTo(type, target));
  }

  const declarations = new Map<ts.CallExpression, Declaration>();

  function directFactory(call: ts.CallExpression): Factory | undefined {
    return factoryReference(call.expression);
  }

  function factoryReference(value: ts.Expression, respectWrites = true): Factory | undefined {
    const symbol = expression.referenceSymbol(expression.resolve(value, respectWrites), respectWrites);
    return symbol && factorySymbols.get(symbol);
  }

  const indirectSubmissions: ts.Node[] = [];

  function containsSubmission(value: ts.Expression): boolean {
    const seen = new Set<ts.Node>();
    function inspect(node: ts.Node): boolean {
      if (ts.isTypeNode(node)) return false;
      if (ts.isExpression(node)) node = expression.resolve(node, false);
      if (seen.has(node) || ts.isCallExpression(node) || ts.isFunctionLike(node)) return false;
      seen.add(node);
      return (ts.isExpression(node) && factoryReference(node, false) === "submitStable") ||
        ts.forEachChild(node, child => inspect(child) || undefined) === true;
    }
    return inspect(value);
  }

  function recordFactoryEscape(call: ts.CallExpression | ts.NewExpression): void {
    if (containsSubmission(call.expression) || call.arguments?.some(containsSubmission)) {
      indirectSubmissions.push(call);
    }
  }

  function signatureFactory(call: ts.CallExpression): Factory | undefined {
    const signature = checker.getResolvedSignature(call)?.declaration;
    if (!signature || !ts.isFunctionDeclaration(signature) || !signature.name) return;
    const symbol = expression.symbol(signature.name);
    return symbol && factorySymbols.get(symbol);
  }

  expression.scanEscapes(call => directFactory(call) !== undefined || signatureFactory(call) !== undefined);

  function collect(node: ts.Node): void {
    if (ts.isCallExpression(node)) {
      const direct = directFactory(node);
      const factory = direct ?? signatureFactory(node);
      if (factory) {
        const first = node.arguments[0];
        const fields = factory === "defineOperation" && first ? expression.properties(first) : undefined;
        const name = fields?.get("name") ?? first;
        const literalName = name && expression.literal(name);
        const declaration: Declaration = {
          call: node, factory, name: typeof literalName === "string" ? literalName : factory,
          dependencies: new Set(), findings: [], required: factory === "submitStable",
        };
        if (!direct) {
          record(declaration, 1003, node.expression, "A callable typed as a framework factory cannot be resolved statically.");
        }
        declarations.set(node, declaration);
      } else recordFactoryEscape(node);
    } else if (ts.isNewExpression(node)) {
      recordFactoryEscape(node);
    } else if (
      ts.isVariableDeclaration(node) && node.initializer &&
      (!ts.isIdentifier(node.name) || !(node.parent.flags & ts.NodeFlags.Const)) &&
      containsSubmission(node.initializer)
    ) {
      indirectSubmissions.push(node);
    } else if (
      ts.isBinaryExpression(node) && node.operatorToken.kind >= ts.SyntaxKind.FirstAssignment &&
      node.operatorToken.kind <= ts.SyntaxKind.LastAssignment && containsSubmission(node.right)
    ) {
      indirectSubmissions.push(node);
    } else if (ts.isReturnStatement(node) && node.expression && containsSubmission(node.expression)) {
      indirectSubmissions.push(node);
    }
    ts.forEachChild(node, collect);
  }

  for (const file of sourceFiles) collect(file);

  function record(declaration: Declaration, code: Finding["code"], node: ts.Node, reason: string): void {
    declaration.findings.push({ code, node, reason });
  }

  function resolveDeclaration(node: ts.Expression): Declaration | undefined {
    const resolved = expression.resolve(node);
    return ts.isCallExpression(resolved) ? declarations.get(resolved) : undefined;
  }

  function dependency(declaration: Declaration, node: ts.Expression): boolean {
    const target = resolveDeclaration(node);
    if (!target) return false;
    declaration.dependencies.add(target);
    return true;
  }

  function requireDependency(
    declaration: Declaration, node: ts.Expression, seen = new Set<ts.Expression>(),
    targets?: Set<Declaration>,
  ): boolean {
    const target = resolveDeclaration(node);
    if (target) {
      declaration.dependencies.add(target);
      targets?.add(target);
      return true;
    }
    const resolved = expression.resolve(node);
    if (!seen.has(resolved) && ts.isConditionalExpression(resolved)) {
      const condition = expression.literal(resolved.condition);
      const path = new Set(seen).add(resolved);
      if (typeof condition === "boolean") {
        return requireDependency(declaration, condition ? resolved.whenTrue : resolved.whenFalse, path, targets);
      } else {
        scanGuard(declaration, resolved.condition);
        const left = requireDependency(declaration, resolved.whenTrue, path, targets);
        const right = requireDependency(declaration, resolved.whenFalse, path, targets);
        return left && right;
      }
    }
    record(declaration, 1003, node, "The referenced declaration cannot be resolved statically.");
    scanReferences(declaration, node, false);
    return false;
  }

  type FunctionWithBody = ts.FunctionLikeDeclaration & { body: ts.ConciseBody };

  function callback(node: ts.Expression): FunctionWithBody | undefined {
    const resolved = expression.resolve(node);
    if (ts.isArrowFunction(resolved) || ts.isFunctionExpression(resolved)) return resolved;
    const symbol = expression.symbol(ts.isPropertyAccessExpression(resolved) ? resolved.name : resolved);
    const implementation = symbol?.declarations?.find(candidate =>
      (ts.isFunctionDeclaration(candidate) || ts.isMethodDeclaration(candidate)) && candidate.body);
    return implementation as FunctionWithBody | undefined;
  }

  function scanReferences(declaration: Declaration, value: ts.Expression, isCallback: boolean): void {
    const active = new Set<FunctionWithBody>();
    const visited = new Set<FunctionWithBody>();
    const visitedNodes = new Set<ts.Node>();
    function scanFunction(fn: FunctionWithBody, at: ts.Node): void {
      if (active.has(fn)) {
        record(declaration, 1003, at, "Recursive callback dependencies cannot be resolved statically.");
        return;
      }
      if (visited.has(fn)) return;
      visited.add(fn);
      active.add(fn);
      for (const parameter of fn.parameters) visit(parameter);
      visit(fn.body);
      active.delete(fn);
    }

    function visit(node: ts.Node): void {
      if (ts.isTypeNode(node) || ts.isFunctionLike(node) || visitedNodes.has(node)) return;
      visitedNodes.add(node);
      if (ts.isCallExpression(node) && dependency(declaration, node)) return;
      if ((ts.isIdentifier(node) || ts.isPropertyAccessExpression(node) || ts.isElementAccessExpression(node)) &&
          !isName(node) && dependency(declaration, node)) return;

      if (ts.isCallExpression(node)) {
        const callee = expression.unwrap(node.expression);
        if (ts.isPropertyAccessExpression(callee) &&
            (callee.name.text === "test" || callee.name.text === "run") &&
            dependency(declaration, callee.expression)) {
          for (const argument of node.arguments) visit(argument);
          return;
        }
        const fn = callback(node.expression);
        if (fn && !fn.getSourceFile().isDeclarationFile && !frameworks.has(fn.getSourceFile()) &&
            !program.isSourceFileFromExternalLibrary(fn.getSourceFile())) {
          scanFunction(fn, node);
        } else {
          record(declaration, 1003, node, "An opaque call may introduce additional dependencies or effects.");
        }
      } else if ((ts.isIdentifier(node) || ts.isPropertyAccessExpression(node) ||
                  ts.isElementAccessExpression(node)) && !isName(node)) {
        const resolved = expression.resolve(node);
        if (resolved !== node) visit(resolved);
        else if (isDeclarationReference(node)) {
          record(declaration, 1003, node, "An indirect declaration reference cannot be resolved statically.");
        }
      }

      ts.forEachChild(node, visit);
    }

    if (isCallback) {
      const fn = callback(value);
      if (fn) scanFunction(fn, value);
      else record(declaration, 1003, value, "The callback implementation cannot be resolved statically.");
    } else {
      visit(value);
    }
  }

  function scanGuard(declaration: Declaration, guard: ts.Expression): void {
    if (typeof expression.literal(guard) === "boolean") return;
    record(declaration, 1001, guard, "A control-flow guard may retract eligibility for the declaration.");
    scanReferences(declaration, guard, false);
  }

  function enclosingGuards(declaration: Declaration): void {
    let child: ts.Node = declaration.call;
    for (let parent = child.parent; parent; child = parent, parent = parent.parent) {
      if (ts.isConditionalExpression(parent) && child !== parent.condition) {
        scanGuard(declaration, parent.condition);
      } else if ((ts.isIfStatement(parent) || ts.isWhileStatement(parent) || ts.isDoStatement(parent)) &&
          child !== parent.expression) {
        scanGuard(declaration, parent.expression);
      } else if (ts.isForStatement(parent) && parent.condition && child === parent.statement) {
        scanGuard(declaration, parent.condition);
      } else if (ts.isBinaryExpression(parent) && child === parent.right &&
          (parent.operatorToken.kind === ts.SyntaxKind.AmpersandAmpersandToken ||
           parent.operatorToken.kind === ts.SyntaxKind.BarBarToken ||
           parent.operatorToken.kind === ts.SyntaxKind.QuestionQuestionToken)) {
        scanGuard(declaration, parent.left);
      } else if (ts.isCaseClause(parent) || ts.isDefaultClause(parent)) {
        const caseBlock = parent.parent;
        const switchStatement = caseBlock.parent;
        if (ts.isSwitchStatement(switchStatement)) scanGuard(declaration, switchStatement.expression);
        if (ts.isCaseClause(parent) && child !== parent.expression) scanGuard(declaration, parent.expression);
        for (const clause of caseBlock.clauses) {
          if (clause === parent && ts.isCaseClause(parent)) break;
          if (ts.isCaseClause(clause)) scanGuard(declaration, clause.expression);
        }
      } else if ((ts.isForInStatement(parent) || ts.isForOfStatement(parent)) && child === parent.statement) {
        scanGuard(declaration, parent.expression);
      } else if (declaration.factory === "submitStable" && ts.isFunctionLike(parent)) {
        record(declaration, 1003, parent, "The submission's calling context cannot be resolved statically.");
      } else if (ts.isCatchClause(parent)) {
        record(declaration, 1003, parent, "Exception-driven declaration eligibility cannot be resolved statically.");
      } else if (ts.isBlock(parent) || ts.isSourceFile(parent)) {
        for (const statement of parent.statements) {
          if (statement === child) break;
          if (ts.isIfStatement(statement) && (canExit(statement.thenStatement) ||
              (statement.elseStatement && canExit(statement.elseStatement)))) {
            scanGuard(declaration, statement.expression);
          }
        }
      }
    }
  }

  function canExit(statement: ts.Statement): boolean {
    if (ts.isReturnStatement(statement) || ts.isThrowStatement(statement) ||
        ts.isContinueStatement(statement) || ts.isBreakStatement(statement)) return true;
    if (ts.isBlock(statement)) return statement.statements.some(canExit);
    if (ts.isIfStatement(statement)) {
      return canExit(statement.thenStatement) || (statement.elseStatement !== undefined && canExit(statement.elseStatement));
    }
    return false;
  }

  function isName(node: ts.Expression): boolean {
    const parent = node.parent;
    return (ts.isVariableDeclaration(parent) || ts.isParameter(parent) ||
            ts.isPropertyAssignment(parent) || ts.isFunctionDeclaration(parent) ||
            ts.isPropertyAccessExpression(parent) || ts.isBindingElement(parent)) &&
      parent.name === node;
  }

  function scanDependencies(
    declaration: Declaration, node: ts.Expression, seen = new Set<ts.Expression>(),
  ): void {
    const list = expression.resolve(node);
    if (seen.has(list) || !ts.isArrayLiteralExpression(list)) {
      record(declaration, 1003, node, "The dependency list cannot be resolved statically.");
      scanReferences(declaration, node, false);
      return;
    }
    const path = new Set(seen).add(list);
    for (const element of list.elements) {
      if (ts.isSpreadElement(element)) scanDependencies(declaration, element.expression, path);
      else requireDependency(declaration, element);
    }
  }

  async function checkVerification(declaration: Declaration, node: ts.Expression): Promise<void> {
    const input = expression.literal(node);
    if (!input || typeof input !== "object") {
      record(declaration, 1003, node, "The verification query must be statically describable as literal data.");
      return;
    }
    const queries = Array.isArray(input) ? input : [input];
    declaration.verification = [];
    for (const query of queries) {
      const result = await verify(query as unknown as VerificationQuery, { resourceLimit: options.resourceLimit });
      declaration.verification.push(result);
      if (result.status === "disproven") {
        record(declaration, 1002, node, `Verification disproved the declared property. ${describeVerification(result)}`.trim());
      }
      if (result.status === "unknown") {
        record(declaration, 1003, node, `The declared property could not be verified. ${describeVerification(result)}`.trim());
      }
    }
  }

  for (const declaration of declarations.values()) {
    const { call, factory } = declaration;
    enclosingGuards(declaration);
    switch (factory) {
      case "arbitraryPredicate":
      case "arbitraryEffect":
        record(declaration, 1001, call, factory === "arbitraryPredicate"
          ? "An arbitrary predicate may be invalidated by a concurrent operation."
          : "An arbitrary effect has no stable application or reconciliation guarantee.");
        if (call.arguments[1]) scanReferences(declaration, call.arguments[1], true);
        break;
      case "notPredicate":
        record(declaration, 1001, call, "Negating a predicate can make an established condition false as state advances.");
        if (call.arguments[1]) requireDependency(declaration, call.arguments[1]);
        break;
      case "allPredicates":
      case "anyPredicates":
        for (const predicate of call.arguments.slice(1)) {
          if (ts.isSpreadElement(predicate)) scanDependencies(declaration, predicate.expression);
          else requireDependency(declaration, predicate);
        }
        break;
      case "submitStable": {
        const replica = call.arguments[0];
        const operation = call.arguments[1];
        const target = operation && resolveDeclaration(operation);
        if (target) declaration.name = `submitStable(${target.name})`;
        if (operation) requireDependency(declaration, operation);
        else record(declaration, 1003, call, "The submission has no declared operation.");
        // Arguments are evaluated before submission and can carry declaration
        // dependencies independently of what the application does during replay.
        if (replica) scanReferences(declaration, replica, false);
        for (const argument of call.arguments.slice(2)) scanReferences(declaration, argument, false);
        break;
      }
      case "defineOperation": {
        const fields = call.arguments[0] && expression.properties(call.arguments[0]);
        if (!fields) {
          declaration.unresolvedEffect = true;
          const spec = call.arguments[0];
          const requirement = spec && checker.getPropertyOfType(checker.getTypeAtLocation(spec), "requiresStable");
          if (requirement) {
            const type = checker.getTypeOfSymbolAtLocation(requirement, spec);
            declaration.required = checker.isTypeAssignableTo(checker.getTrueType(), type);
          }
          record(declaration, 1003, call, "The operation declaration cannot be resolved statically.");
          break;
        }
        const required = fields.get("requiresStable");
        declaration.required = required !== undefined && expression.literal(required) !== false;
        if (required && typeof expression.literal(required) !== "boolean") {
          record(declaration, 1003, required, "The stability requirement must resolve to a boolean literal.");
        }
        const dependencies = fields.get("dependencies");
        if (dependencies) scanDependencies(declaration, dependencies);
        const predicate = fields.get("predicate");
        if (predicate) requireDependency(declaration, predicate);
        const effect = fields.get("effect");
        if (effect) {
          declaration.effects = new Set();
          declaration.unresolvedEffect = !requireDependency(declaration, effect, undefined, declaration.effects);
          if ([...declaration.effects].some(target => target.factory !== "ledgerEffect" &&
              target.factory !== "arbitraryEffect")) {
            declaration.unresolvedEffect = true;
            record(declaration, 1003, effect, "The reference was not created by an effect factory.");
          }
        } else {
          declaration.unresolvedEffect = true;
          record(declaration, 1003, call, "The operation has no declared effect.");
        }
        const run = fields.get("run");
        if (run) {
          record(declaration, 1001, run, "An arbitrary operation callback may add unmodeled guards or effects.");
          scanReferences(declaration, run, true);
        }
        const verification = fields.get("verification");
        if (verification) await checkVerification(declaration, verification);
        break;
      }
      case "thresholdPredicate":
      case "ledgerEffect": {
        const descriptor = call.arguments[1];
        const validate = factory === "thresholdPredicate" ? stableThreshold : ledgerContribution;
        const value = descriptor && expression.literal(descriptor);
        if (!validate(value)) {
          record(declaration, 1003, descriptor ?? call,
            factory === "thresholdPredicate"
              ? "The ledger threshold is not a statically recognized monotone threshold."
              : "The effect is not a statically recognized permanent ledger contribution.");
        } else if (factory === "ledgerEffect") {
          declaration.contribution = compiledContribution(value);
        }
        break;
      }
    }
  }

  const diagnostics: ts.DiagnosticWithLocation[] = indirectSubmissions.map(node => ({
    ...location(node),
    category: ts.DiagnosticCategory.Error,
    source: "GAME",
    code: 1003,
    messageText: "submitStable: The framework submission escaped direct analysis.",
  }));
  const contributions = new Map<string, StableContribution>();
  const rejected = new Set<string>();
  let unresolvedEffect = false;
  for (const declaration of declarations.values()) {
    if (declaration.factory !== "defineOperation" && declaration.factory !== "submitStable") continue;
    const findings = diagnose(declaration);
    diagnostics.push(...findings);
    if (declaration.unresolvedEffect) unresolvedEffect = true;
    for (const effect of declaration.effects ?? []) {
      const contribution = effect.contribution;
      if (!contribution) {
        if (effect.factory === "ledgerEffect") unresolvedEffect = true;
        continue;
      }
      if (!findings.length && declaration.verification?.every(result => result.status === "proven") !== false) {
        contributions.set(canonicalJson(contribution as unknown as Json), contribution);
      } else {
        rejected.add(effectIdentity(contribution));
      }
    }
  }
  return {
    diagnostics,
    contributions: unresolvedEffect ? [] :
      [...contributions.values()].filter(contribution => !rejected.has(effectIdentity(contribution))),
  };
}

function effectIdentity(contribution: StableContribution): string {
  return canonicalJson({ target: contribution.target, join: contribution.join } as Json);
}

function compiledContribution(value: unknown): StableContribution | undefined {
  // The verifier accepts bigint in model data. Wire catalogs accept JSON only.
  try {
    return JSON.parse(JSON.stringify(value)) as StableContribution;
  } catch {
    return undefined;
  }
}

function describeVerification(result: Exclude<VerificationResult, { status: "proven" }>): string {
  if (result.status === "disproven") return `Counterexample: ${JSON.stringify(result.counterexample)}`;
  if (!result.candidateCounterexample) return result.reason;
  return `${result.reason} Candidate counterexample: ${JSON.stringify(result.candidateCounterexample)}`;
}

function diagnose(root: Declaration): ts.DiagnosticWithLocation[] {
  const diagnostics: ts.DiagnosticWithLocation[] = [];
  const active = new Set<Declaration>();
  const visited = new Set<Declaration>();

  function report(finding: Finding, path: Declaration[]): void {
    const { code, node, reason } = finding;
    const chain = path.map(item => item.name).join(" -> ");
    diagnostics.push({
      ...location(root.call),
      category: root.required ? ts.DiagnosticCategory.Error : ts.DiagnosticCategory.Warning,
      source: "GAME",
      code,
      messageText: `${chain}: ${reason}`,
      relatedInformation: node === root.call ? undefined : [{
        ...location(node),
        category: ts.DiagnosticCategory.Message,
        code,
        messageText: reason,
      }],
    });
  }

  function visit(declaration: Declaration, path: Declaration[]): void {
    const chain = [...path, declaration];
    if (active.has(declaration)) {
      report({ code: 1003, node: declaration.call, reason: "The dependency chain contains a cycle." }, chain);
      return;
    }
    if (visited.has(declaration)) return;
    active.add(declaration);
    visited.add(declaration);
    for (const finding of declaration.findings) report(finding, chain);
    for (const dependency of declaration.dependencies) visit(dependency, chain);
    active.delete(declaration);
  }

  visit(root, []);
  return diagnostics;
}

function location(node: ts.Node): Pick<ts.DiagnosticWithLocation, "file" | "start" | "length"> {
  return { file: node.getSourceFile(), start: node.getStart(), length: node.getWidth() };
}
