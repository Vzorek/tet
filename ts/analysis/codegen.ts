import { mkdir, writeFile } from "node:fs/promises";
import { dirname, isAbsolute, relative, resolve, sep } from "node:path";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { createCompiledCatalog, type CompiledCatalog } from "../replication/compiled.js";
import type { Json } from "../replication/types.js";
import { analyzeForEmit, type AnalyzerOptions } from "./analyzer.js";
import { expressions } from "./expressions.js";
import { loadProject } from "./project.js";

export interface CompileOptions extends AnalyzerOptions {
  optimize?: boolean;
  replicaFileName?: string;
}

export interface CompileResult {
  diagnostics: readonly ts.Diagnostic[];
  files: readonly string[];
  catalog?: CompiledCatalog;
}

const replicaFiles = [
  fileURLToPath(new URL("../replication/replica.ts", import.meta.url)),
  fileURLToPath(new URL("../../replication/replica.ts", import.meta.url)),
  fileURLToPath(new URL("../replication/replica.d.ts", import.meta.url)),
];

/** Type-check and analyze the source program before emitting any files. */
export async function compileProject(project: string, outDir: string, options: CompileOptions = {}): Promise<CompileResult> {
  const output = resolve(outDir);
  const loaded = loadProject(project, {
    outDir: output,
    noEmit: false,
    noEmitOnError: true,
    emitDeclarationOnly: false,
    outFile: undefined,
  });
  const { program } = loaded;
  if (!program || hasErrors(loaded.diagnostics)) return { diagnostics: loaded.diagnostics, files: [] };

  const analyzed = await analyzeForEmit(program, options);
  const diagnostics = [...loaded.diagnostics, ...analyzed.diagnostics];
  if (hasErrors(diagnostics)) return { diagnostics, files: [] };

  const sites = options.optimize === false || !analyzed.contributions.length
    ? [] : constructorSites(program, options.replicaFileName);
  const catalog = sites.length ? createCompiledCatalog(analyzed.contributions) : undefined;
  const transformers = catalog ? { before: [embedCatalog(new Set(sites), catalog)] } : undefined;
  const generated = new Map<string, string>();
  const result = program.emit(undefined, (fileName, text, bom) => {
    const file = resolve(fileName);
    const child = relative(output, file);
    if (!child || isAbsolute(child) || child === ".." || child.startsWith(`..${sep}`)) {
      throw new Error(`The TypeScript output path leaves the requested output directory: ${file}`);
    }
    generated.set(file, bom ? `\uFEFF${text}` : text);
  }, undefined, false, transformers);
  diagnostics.push(...result.diagnostics);
  if (result.emitSkipped || hasErrors(diagnostics)) return { diagnostics, files: [] };

  for (const [file, text] of generated) {
    await mkdir(dirname(file), { recursive: true });
    await writeFile(file, text, "utf8");
  }
  return { diagnostics, files: [...generated.keys()], catalog };
}

function hasErrors(diagnostics: readonly ts.Diagnostic[]): boolean {
  return diagnostics.some(diagnostic => diagnostic.category === ts.DiagnosticCategory.Error);
}

function constructorSites(program: ts.Program, replicaFileName?: string): ts.NewExpression[] {
  const checker = program.getTypeChecker();
  const replicaSymbols = new Set<ts.Symbol>();
  for (const candidate of replicaFileName ? [resolve(replicaFileName)] : replicaFiles) {
    const source = program.getSourceFile(candidate);
    const module = source && checker.getSymbolAtLocation(source);
    if (!module) continue;
    const exported = checker.getExportsOfModule(module).find(symbol => symbol.name === "BayouReplica");
    if (exported) replicaSymbols.add(exported.flags & ts.SymbolFlags.Alias ? checker.getAliasedSymbol(exported) : exported);
  }
  if (!replicaSymbols.size) return [];

  const sources = program.getSourceFiles().filter(file =>
    !file.isDeclarationFile && !program.isSourceFileFromExternalLibrary(file));
  const expression = expressions(checker, sources);
  expression.scanEscapes(() => false);
  const sites: ts.NewExpression[] = [];
  let unsupported = false;

  function replicaConstructor(value: ts.Expression): boolean {
    const symbol = expression.referenceSymbol(expression.resolve(value));
    return symbol !== undefined && replicaSymbols.has(symbol);
  }

  function visit(node: ts.Node): void {
    if (ts.isClassLike(node) && node.heritageClauses?.some(clause =>
        clause.token === ts.SyntaxKind.ExtendsKeyword && clause.types.some(type =>
          replicaConstructor(type.expression) || replicaSymbols.has(checker.getTypeAtLocation(type.expression).symbol)))) {
      // A subclass can choose its own super arguments and catalog.
      unsupported = true;
    }
    if (ts.isNewExpression(node)) {
      const direct = replicaConstructor(node.expression);
      const signature = checker.getResolvedSignature(node)?.declaration;
      const owner = signature && ts.isConstructorDeclaration(signature) ? signature.parent : undefined;
      const signatureSymbol = owner?.name && expression.symbol(owner.name);
      if (direct || (signatureSymbol && replicaSymbols.has(signatureSymbol))) {
        const argumentsList = node.arguments;
        if (!direct || !argumentsList ||
            (argumentsList.length !== 3 && argumentsList.length !== 4) ||
            argumentsList.some(ts.isSpreadElement)) {
          unsupported = true;
        } else {
          sites.push(node);
        }
      }
    }
    ts.forEachChild(node, visit);
  }

  for (const source of sources) visit(source);
  return unsupported ? [] : sites;
}

function embedCatalog(
  sites: ReadonlySet<ts.NewExpression>, catalog: CompiledCatalog,
): ts.TransformerFactory<ts.SourceFile> {
  return context => {
    const { factory } = context;
    function visit(node: ts.Node): ts.VisitResult<ts.Node> {
      const visited = ts.visitEachChild(node, visit, context);
      if (!ts.isNewExpression(node) || !sites.has(node) || !ts.isNewExpression(visited)) return visited;
      const args = [...visited.arguments ?? []];
      if (args.length === 3) args.push(factory.createVoidExpression(factory.createNumericLiteral(0)));
      args.push(jsonExpression(factory, catalog as unknown as Json));
      return factory.updateNewExpression(visited, visited.expression, visited.typeArguments, args);
    }
    return source => ts.visitNode(source, visit, ts.isSourceFile);
  };
}

function jsonExpression(factory: ts.NodeFactory, value: Json): ts.Expression {
  if (value === null) return factory.createNull();
  if (typeof value === "boolean") return value ? factory.createTrue() : factory.createFalse();
  if (typeof value === "string") return factory.createStringLiteral(value);
  if (typeof value === "number") {
    const magnitude = factory.createNumericLiteral(Math.abs(value));
    return value < 0 ? factory.createPrefixUnaryExpression(ts.SyntaxKind.MinusToken, magnitude) : magnitude;
  }
  if (Array.isArray(value)) return factory.createArrayLiteralExpression(value.map(item => jsonExpression(factory, item)));
  return factory.createObjectLiteralExpression(Object.entries(value).map(([name, item]) =>
    factory.createPropertyAssignment(factory.createStringLiteral(name), jsonExpression(factory, item))));
}
