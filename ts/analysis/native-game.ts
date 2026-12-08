import { fieldWidth, formatLayout, layoutOf, targetWidth, valueWidth, type Layout } from "./layout.js";
import { mkdir, writeFile } from "node:fs/promises";
import { basename, dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import type { Expr, VerificationQuery, VerificationResult } from "../verification/model.js";
import { verify } from "../verification/verifier.js";
import { expressions, type Literal } from "./expressions.js";
import { loadProject } from "./project.js";
import { capacityProblems, encodeRuntimePackage, type DeviceTypeSettings, type RuntimePackage } from "./runtime-package.js";
import { adapterTables, bundleAdapters, type AdapterEntry } from "./adapter-bundle.js";
import type { SetupKeyHash } from "./setup-keys.js";
import { partialGameSource, runtimeGameSource } from "./runtime-game.js";
import { readDeviceClasses } from "./device-class.js";
import { deviceLimitProblems, deviceLimits, tableBudgets } from "./device-limits.js";
import { cardLayout, provisionProblems } from "./card-layout.js";
import { neighborhoodPlan, neighborhoodTimingCode } from "./neighborhood.js";
import { timelineDiagnostics } from "./timeline-budget.js";
import { verifyScopedPackage, applyScopedVerification, applyRootVerification, type ScopedOperationVerification, type ScopedRootVerification } from "./scoped-verification.js";
import { InvalidDefinition, operationPredicates, type NativeGame as Game, type Target, type Predicate, type Action, type Contribution, type Operation, type Field, type Initializer, type Capture, type DeviceTypeBudget, type DistanceThreshold } from "./native-model.js";

const maxU32 = 0xffff_ffff;
const maxTableSize = 32;
const maxActions = 8;
const authoringFiles = [
  fileURLToPath(new URL("../native/authoring.d.ts", import.meta.url)),
  fileURLToPath(new URL("../../native/authoring.d.ts", import.meta.url)),
];

export interface NativeBuildOptions {
  timeoutMs?: number;
  authoringFileName?: string;
  /** Runtime JS is executable; native tables remain a reference-test backend. */
  backend?: "native" | "runtime";
  runtimePackage?: {
    name: string;
    revision: number;
    /** Whether the root may pause a run; also definePackage's `allowPause`. */
    allowPause?: boolean;
    /** What becomes of events made during a pause; required with `allowPause`. */
    pausedEvents?: "discard";
    /** Device adapters in addition to those declared in definePackage (the CLI's --adapter). */
    adapters?: readonly AdapterEntry[];
  };
  /** Replaces FNV-1a for setup keys; only tests use this, to force collisions. */
  setupKeyHash?: SetupKeyHash;
}

export interface NativeBuildResult {
  diagnostics: readonly ts.Diagnostic[];
  files: readonly string[];
  verification?: readonly ScopedOperationVerification[];
  /** The root class's `once` timeline events and field reports, when the package has a root class. */
  rootVerification?: ScopedRootVerification;
  /** The runtime backend's printout of each class's state layout (tet/docs/state-layout.md). */
  layouts?: string;
}

function diagnostic(node: ts.Node, code: number, messageText: string, required = true): ts.DiagnosticWithLocation {
  return {
    file: node.getSourceFile(), start: node.getStart(), length: node.getWidth(),
    code, source: "GAME", category: required ? ts.DiagnosticCategory.Error : ts.DiagnosticCategory.Warning, messageText,
  };
}

function packageDiagnostic(messageText: string): ts.Diagnostic {
  return {
    file: undefined, start: undefined, length: undefined,
    code: 1005, source: "GAME", category: ts.DiagnosticCategory.Error, messageText,
  };
}

function isError(diagnostic: ts.Diagnostic): boolean { return diagnostic.category === ts.DiagnosticCategory.Error; }

/**
 * Whether the game is pausable, from definePackage and the build options, or why the two are invalid. Pausing is a
 * feature a game asks for; a pausable game must declare what becomes of events made during a pause, and the only
 * policy is to discard them.
 */
function pausePolicy(declared: { allowPause?: boolean; pausedEvents?: "discard" } | undefined,
  requested: { allowPause?: boolean; pausedEvents?: "discard" } | undefined): { allowPause: boolean } | string {
  if (declared?.allowPause !== undefined && requested?.allowPause !== undefined && declared.allowPause !== requested.allowPause) {
    return `definePackage declares allowPause ${declared.allowPause} but the build asks for ${requested.allowPause}`;
  }
  const allowPause = declared?.allowPause ?? requested?.allowPause ?? false;
  const pausedEvents = declared?.pausedEvents ?? requested?.pausedEvents;
  if (allowPause && pausedEvents !== "discard") {
    return 'A pausable game must declare pausedEvents: "discard": events a device made during a pause it had not heard of ' +
      "are then skipped at commitment.";
  }
  if (!allowPause && pausedEvents) return "pausedEvents applies only to a pausable game; declare allowPause: true.";
  return { allowPause };
}

export async function buildNativeGame(project: string, outDir: string, options: NativeBuildOptions = {}): Promise<NativeBuildResult> {
  const { program, diagnostics: compilerDiagnostics } = loadProject(project);
  if (!program || compilerDiagnostics.some(isError)) return { diagnostics: compilerDiagnostics, files: [] };
  const diagnostics = [...compilerDiagnostics];
  let game: Game | undefined;
  let classes: Game[] | undefined;
  try {
    classes = readDeviceClasses(program, options.authoringFileName ? [resolve(options.authoringFileName)] : authoringFiles, diagnostics,
      { setupKeyHash: options.setupKeyHash, allowPause: options.runtimePackage?.allowPause });
    if (!classes) game = await readGame(program, options, diagnostics);
  } catch (error) {
    if (!(error instanceof InvalidDefinition)) throw error;
    diagnostics.push(diagnostic(error.node, error.code, error.message));
    return { diagnostics, files: [] };
  }
  if (diagnostics.some(isError)) return { diagnostics, files: [] };
  // The whole package at once: what one class sends bounds what another reads (scoped-verification.md).
  const scopedPackage = await verifyScopedPackage(classes ?? [], { timeoutMs: options.timeoutMs });
  const verification = scopedPackage.classes.flat();
  for (const [index, scoped] of (classes ?? []).entries()) applyScopedVerification(scoped, scopedPackage.classes[index], diagnostics);
  const rootClass = classes?.find(item => item.classInfo?.name === scopedPackage.root?.deviceClass);
  if (rootClass) applyRootVerification(rootClass, scopedPackage.root, diagnostics);
  // The timeline's budget, from the declared ranges and the bounds the verifier proved (GAME1015; GAME1013 for a type
  // of which not even one fits).
  if (classes?.[0]) diagnostics.push(...timelineDiagnostics(classes[0], scopedPackage.root));
  const rootVerification = scopedPackage.root;
  // Every partial-root package is emitted for the partial-root runtime, as ABI 2 (tet/docs/partial-root-games.md step 7). A full package
  // runs its root class on the partial-root runtime and its device classes' reactions in their histories (step 8); requests are
  // partial-root only, refused while reading the classes. The native reference backend emits neither.
  const runtime = options.backend === "runtime";
  const partial = classes?.[0]?.package?.kind === "partial" && runtime;
  // A game with a full root in the default mode is built for `LocalPlay`: ABI 2 classes with global fields
  // (tet/docs/neighborhood-interactions.md#the-device-records-and-the-outbox). Only "always" stays on Bayou histories.
  const local = partial || (runtime && classes?.[0]?.package?.kind === "full" &&
    (classes[0].package.remoteReconciliation ?? "never") === "never");
  const unbuilt = (classes ?? []).map(runtime ? fullRootConstruct : partialRuntimeConstruct).find(item => item);
  if (unbuilt && !partial) {
    const message = `${unbuilt.message} ${runtime
      ? "A game with a full root cannot have it (tet/docs/game-build.md#partial-or-full)."
      : "The native reference backend cannot emit it; build with the runtime backend."}`;
    diagnostics.push(unbuilt.node ? diagnostic(unbuilt.node, 1003, message) : packageDiagnostic(message));
    return { diagnostics, files: [], verification, rootVerification };
  }

  if (diagnostics.some(isError)) return { diagnostics, files: [], verification, rootVerification };
  const output = resolve(outDir);
  if (options.backend === "runtime") {
    const games = classes ?? [game!];
    const pause = pausePolicy(games[0].package, options.runtimePackage);
    if (typeof pause === "string") {
      diagnostics.push(packageDiagnostic(pause));
      return { diagnostics, files: [], verification, rootVerification };
    }
    const allowPause = pause.allowPause;
    // A stable contribution is irreversible once made, so a pausable game, which discards, could not take one back.
    const stable = allowPause ? games.flatMap(g => g.operations.filter(op => op.contribution)) : [];
    if (stable.length) {
      diagnostics.push(...stable.map(operation => {
        const message = `${operation.name}: a pausable game cannot have stable events; their effect cannot be taken back when the event is discarded.`;
        return operation.sourceNode ? diagnostic(operation.sourceNode, 1005, message) : packageDiagnostic(message);
      }));
      return { diagnostics, files: [], verification, rootVerification };
    }
    // Capacity errors share GAME1005 with the package index limits.
    const layouts = games.map(cardLayout);
    const requests = games.flatMap(g => g.requests ?? []);
    // The root class and guest classes run the partial-root runtime in every package: on the root, and on a visit's host.
    const onPartial = (g: Game) => local || isRootClass(g) || !!g.guest;
    const limits = [...games.flatMap(g => deviceLimitProblems(g, allowPause, onPartial(g) ? { requests } : undefined)),
      ...layouts.flatMap(layout => layout.problems), ...provisionProblems(games)];
    if (limits.length) {
      diagnostics.push(...limits.map(problem =>
        problem.node ? diagnostic(problem.node, 1005, problem.message) : packageDiagnostic(problem.message)));
      return { diagnostics, files: [], verification, rootVerification };
    }
    const files = games.map(g => resolve(output, g.classInfo ? `class-${g.classInfo.code}.js` : "game.js"));
    const metadata = options.runtimePackage ?? { name: basename(dirname(resolve(project))), revision: 1 };
    const shared = games[0].package;
    const logicFiles = program.getSourceFiles()
      .filter(source => !source.isDeclarationFile && !program.isSourceFileFromExternalLibrary(source))
      .map(source => source.fileName);
    const bundled = await bundleAdapters([...shared?.adapters ?? [], ...metadata.adapters ?? []], games.map(adapterTables), {
      compilerOptions: program.getCompilerOptions(), logicFiles,
      authoringFiles: options.authoringFileName ? [resolve(options.authoringFileName)] : authoringFiles,
    });
    diagnostics.push(...bundled.diagnostics);
    if (diagnostics.some(isError)) return { diagnostics, files: [], verification, rootVerification };
    const sources = games.map(g => onPartial(g) ? partialGameSource(g, requests, local && !partial && !isRootClass(g))
      : runtimeGameSource(g));
    // Who advertises and who hears, from the reads; each interaction's timing (neighborhood-interactions.md).
    const neighborhood = neighborhoodPlan(games, onPartial);
    diagnostics.push(...neighborhood.warnings.map(warning => warning.node
      ? diagnostic(warning.node, neighborhoodTimingCode, warning.message, false)
      : { ...packageDiagnostic(warning.message), code: neighborhoodTimingCode, category: ts.DiagnosticCategory.Warning }));
    const runtimePackage: RuntimePackage = { name: metadata.name, revision: metadata.revision, allowPause,
      // A legacy single-object game has no scopes: its shared object is every device's, replayed whole.
      ...(!classes ? { remoteReconciliation: "always" as const }
        : shared?.remoteReconciliation && shared.remoteReconciliation !== "never"
          ? { remoteReconciliation: shared.remoteReconciliation } : {}),
      requiredRoot: requiredRoot(games), ...(local ? { abi: 2 as const } : {}),
      ...(shared?.expectedHours !== undefined ? { expectedHours: shared.expectedHours } : {}),
      keys: shared?.keys ?? [], environment: shared?.environment ?? [],
      classes: games.map((g, i) => ({
        name: g.classInfo?.name ?? "game", singleton: g.classInfo?.singleton ?? false, ownerScoped: !!g.classInfo,
        requiredKeys: g.requiredKeys ?? [], logic: sources[i],
        ...(layouts[i].layout ? { guest: layouts[i].layout } : {}),
        ...(g.provisions?.length ? { provisions: g.provisions[0].guest } : {}),
        ...neighborhood.classes[i],
        ...responds(g, games) ? { responds: responds(g, games) } : {},
      })),
      // Publications run under a full root only (publications.md).
      adapters: bundled.adapters, deviceTypes: deviceTypes(neighborhood.distance, shared?.deviceTypes ?? []),
      ...(partial ? {} : { published: publishedValues(games) }),
      ...(local && shared?.invariants ? { invariants: shared.invariants } : {}),
    };
    const budgets = tableBudgets(runtimePackage);
    const capacity = [...capacityProblems(runtimePackage), ...budgets.problems];
    if (capacity.length) {
      diagnostics.push(...capacity.map(packageDiagnostic));
      return { diagnostics, files: [], verification, rootVerification };
    }
    let bytes: Uint8Array;
    try {
      bytes = encodeRuntimePackage(runtimePackage);
    } catch (error) {
      diagnostics.push(packageDiagnostic(error instanceof Error ? error.message : String(error)));
      return { diagnostics, files: [], verification, rootVerification };
    }
    const adapterFiles = bundled.adapters.map(adapter => resolve(output,
      `adapter-${encodeURIComponent(adapter.className)}-${encodeURIComponent(adapter.deviceType)}.js`));
    await mkdir(output, { recursive: true });
    await Promise.all(games.map((g, index) => writeFile(files[index], sources[index], "utf8")));
    await Promise.all(bundled.adapters.map((adapter, index) => writeFile(adapterFiles[index], adapter.code, "utf8")));
    files.push(...adapterFiles);
    if (runtimePackage.invariants) {
      files.push(resolve(output, "invariants.js"));
      await writeFile(files[files.length - 1], runtimePackage.invariants, "utf8");
    }
    files.push(resolve(output, "package.bin"));
    await writeFile(files[files.length - 1], bytes);
    const printout = [...games.map(g => formatLayout(g.classInfo?.name ?? "game", layoutOf(g, onPartial(g)))),
      ...budgets.printout ? [budgets.printout] : []].join("\n");
    return { diagnostics, files, verification, rootVerification, layouts: printout };
  }
  // The reference backend replays whole events: it has no final local part (neighborhood-interactions.md#remote-reconciliation).
  const shared = classes?.[0]?.package;
  if (shared?.kind === "full" && (shared.remoteReconciliation ?? "never") !== "always") {
    diagnostics.push(packageDiagnostic('The native reference backend replays whole events, local writes included: build it with ' +
      'remoteReconciliation: "always", or with the runtime backend.'));
    return { diagnostics, files: [], verification, rootVerification };
  }
  // The reference backend has no recorded game time and no ticks; omitting either would change the game.
  const timers = (classes ?? []).flatMap(g => g.operations.filter(operation => operation.timed || operation.tick));
  if (timers.length) {
    diagnostics.push(...timers.map(operation => {
      const message = `${operation.name}: timers and ticks require the runtime backend; the native reference backend records no game time.`;
      return operation.sourceNode ? diagnostic(operation.sourceNode, 1003, message) : packageDiagnostic(message);
    }));
    return { diagnostics, files: [], verification, rootVerification };
  }
  // A payload is the code byte and the recorded values at their widths, at most a device's payload bytes.
  const large = (classes ?? []).flatMap(g => g.operations.filter(operation => operationPayloadBytes(operation) > deviceLimits.payloadBytes));
  if (large.length) {
    diagnostics.push(...large.map(operation => {
      const message = `${operation.name} takes ${operationPayloadBytes(operation)} B as a payload; a device accepts at most ${deviceLimits.payloadBytes} B.`;
      return operation.sourceNode ? diagnostic(operation.sourceNode, 1005, message) : packageDiagnostic(message);
    }));
    return { diagnostics, files: [], verification, rootVerification };
  }
  const files = [resolve(output, "game.hpp"), resolve(output, "game.js")];
  const header = classes ? cppClasses(classes) : cppGame(game!);
  const javascript = jsGame(classes ? numericClasses(classes) : numericGame(game!));
  await mkdir(output, { recursive: true });
  await Promise.all([writeFile(files[0], header, "utf8"), writeFile(files[1], javascript, "utf8")]);
  return { diagnostics, files, ...(classes ? { verification } : {}) };
}

/**
 * The mask of the class indexes whose transactions a class responds to by frames (package class flag b5), 0 for none: a
 * visit resolves a guest's transactions with its host, with no frames (tet/docs/guests.md).
 */
function responds(game: Game, games: readonly Game[]): number {
  return game.guest ? 0 : (game.transactions ?? [])
    .filter(part => part.role === "responder" && !games[part.counterpart]?.guest)
    .reduce((mask, part) => (mask | 1 << part.counterpart) >>> 0, 0);
}

/**
 * Whether a class of a full package is its root class: the singleton, when the package has timeline events (a game with a full root
 * has no requests). The root runs it on the partial-root runtime (ABI 2 logic in an ABI 1 package), not in a history
 * (tet/docs/partial-root-games.md#timeline-events-in-games-with-a-full-root).
 */
export function isRootClass(game: Game): boolean {
  return !!game.classInfo?.singleton && (game.package?.timelineEvents?.length ?? 0) > 0;
}

/**
 * The first construct of a full package's class that the runtime does not run, if any. Since step 8 a game with a full root runs
 * timeline events, reactions and `atMost` guards: its root class on the partial-root runtime, its device classes in their
 * histories. Requests are partial-root only, refused with the other partial-root-only constructs by
 * `readDeviceClasses`. Its histories still cannot hold Max or KeyedCounter fields, recorded reads, LVar thresholds or
 * contributions inside an action, and a root class may not contribute at all: the root would join it into its own
 * LVar reads, but games with a full root publish environment values from histories, so devices would never see it.
 */
function fullRootConstruct(game: Game): { node?: ts.Node; message: string } | undefined {
  const name = game.classInfo?.name ?? "game";
  const target = game.targets.find(item => item.kind === "max" || item.kind === "keyed");
  if (target) return { message: `Environment field "${target.name}" (${target.kind}) needs the partial-root runtime.` };

  if (isRootClass(game)) {
    const event = game.operations.find(item => item.contribution || item.apply.some(action => action.kind === "contribute"));
    if (event) return { node: event.sourceNode, message: `Root event ${name}.${event.name} contributes to an LVar.` };
    return;
  }

  for (const operation of game.operations) {
    // Neighborhood, physical and global reads are recorded under both kinds of root; LVars are the partial root's
    // (neighborhood-interactions.md#both-kinds-of-root).
    const uses = operation.captures?.some(capture => capture.observe?.kind === "environment") ? "an LVar read (observe.environment)"
      : operationPredicates(game, operation).some(item => item.source === "lvar") ? "an LVar threshold guard"
      : operation.apply.some(item => item.kind === "contribute") ? "a contribution inside its action" : undefined;
    if (uses) return { node: operation.sourceNode, message: `Event ${name}.${operation.name} uses ${uses}, which needs the partial-root runtime.` };
  }

  const reaction = (game.reactions ?? []).find(item => item.apply.some(action => action.kind === "contribute") ||
    item.predicates.some(code => game.predicates[code - 1]?.source === "lvar"));
  if (reaction) return { node: reaction.sourceNode, message: `A reaction of class ${name} contributes or reads an LVar threshold, which needs the partial-root runtime.` };
}

/**
 * The first construct of a class that only the partial-root runtime can run, if any. A partial-root package that has one is emitted
 * for the partial-root runtime (package ABI 2, tet/docs/partial-root-games.md step 4); the native reference backend never emits
 * them.
 */
function partialRuntimeConstruct(game: Game): { node?: ts.Node; message: string } | undefined {
  const name = game.classInfo?.name ?? "game";
  const later = "the partial-root runtime";
  const note = game.package?.timelineEvents?.[0];
  if (note) return { node: note.sourceNode, message: `Timeline event "${note.name}" needs ${later}.` };
  const request = game.requests?.[0];
  if (request) return { node: request.sourceNode, message: `Request "${request.name}" needs ${later}.` };
  const reaction = game.reactions?.[0];
  if (reaction) return { node: reaction.sourceNode, message: `A reaction of class ${name} needs ${later}.` };
  const target = game.targets.find(item => item.kind === "max" || item.kind === "keyed");
  if (target) return { message: `Environment field "${target.name}" (${target.kind}) needs ${later}.` };
  const transaction = game.transactions?.[0];
  if (transaction) return { node: transaction.sourceNode, message: `Transaction "${transaction.name}" needs ${later}.` };
  const container = game.containers?.[0];
  if (container) return { node: container.node, message: `Container "${container.name}" needs ${later}.` };
  for (const operation of game.operations) {
    const uses = operation.captures?.some(capture => capture.observe) ? "a recorded read (observe)"
      : operationPredicates(game, operation).some(item => item.source === "atMost") ? "an atMost guard"
      : operationPredicates(game, operation).some(item => item.source === "lvar") ? "an LVar threshold guard"
      : operation.apply.some(item => item.kind === "contribute" || item.kind === "send" || item.kind === "push")
        ? "a contribution or request inside its action" : undefined;
    if (uses) return { node: operation.sourceNode, message: `Event ${name}.${operation.name} uses ${uses}, which needs ${later}.` };
  }
}

/**
 * The root a runtime package needs: a device-class package's derived or declared kind, which also makes a partial-root package
 * ABI 2 (tet/docs/game-build.md#partial-or-full). Legacy single-object games have no device classes and so no partial-root
 * runtime: they always need a full root.
 */
export function requiredRoot(games: readonly Game[]): "partial" | "full" {
  return games.every(g => g.classInfo && g.requiredRoot === "partial") ? "partial" : "full";
}

async function readGame(program: ts.Program, options: NativeBuildOptions, diagnostics: ts.Diagnostic[]): Promise<Game> {
  const checker = program.getTypeChecker();
  const sources = program.getSourceFiles().filter(source => !source.isDeclarationFile && !program.isSourceFileFromExternalLibrary(source));
  const expr = expressions(checker, sources, { rejectDuplicateProperties: true });
  const factories = new Set<ts.Symbol>();
  for (const candidate of options.authoringFileName ? [resolve(options.authoringFileName)] : authoringFiles) {
    const file = program.getSourceFile(candidate);
    const module = file && checker.getSymbolAtLocation(file);
    const factory = module && checker.getExportsOfModule(module).find(symbol => symbol.name === "defineGame");
    if (factory) factories.add(factory.flags & ts.SymbolFlags.Alias ? checker.getAliasedSymbol(factory) : factory);
  }

  function isFactory(call: ts.CallExpression): boolean {
    const symbol = expr.referenceSymbol(expr.resolve(call.expression));
    return symbol !== undefined && factories.has(symbol);
  }

  expr.scanEscapes(isFactory);
  const entryFiles = new Set(program.getRootFileNames().map(file => resolve(file)));
  const entries = sources.filter(source => entryFiles.has(resolve(source.fileName)));
  const definitions: ts.CallExpression[] = [];
  for (const source of entries) {
    for (const statement of source.statements) {
      if (!ts.isExportAssignment(statement) || statement.isExportEquals) continue;
      const call = expr.resolve(statement.expression);
      if (ts.isCallExpression(call) && isFactory(call)) definitions.push(call);
    }
  }
  if (definitions.length !== 1) {
    const source = definitions[1] ?? entries[0] ?? sources[0];
    if (!source) throw new Error("The project has no TypeScript game source.");
    throw new InvalidDefinition(source, "The project must default-export one statically resolved framework defineGame declaration.");
  }
  const definition = definitions[0];
  const root = properties(definition.arguments[0], "game definition");
  assertKeys(root, ["fields", "targets", "predicates", "operations"], definition);

  function properties(node: ts.Expression | undefined, label: string): Map<string, ts.Expression> {
    const entries = node && expr.properties(node);
    if (!entries) throw new InvalidDefinition(node ?? definition, `The ${label} must be a static object with distinct keys.`);
    return entries;
  }

  function assertKeys(entries: ReadonlyMap<string, ts.Expression>, keys: readonly string[], fallback: ts.Node): void {
    for (const [key, node] of entries) {
      if (!keys.includes(key)) throw new InvalidDefinition(node ?? fallback, `Unsupported native game property "${key}".`);
    }
  }

  function requireValue(node: ts.Expression | undefined, label: string): Literal {
    const value = node && expr.literal(node);
    if (value === undefined) throw new InvalidDefinition(node ?? definition, `The ${label} must be literal data.`);
    return value;
  }

  function u32(node: ts.Expression | undefined, label: string, min = 0): number {
    const value = requireValue(node, label);
    if (typeof value !== "number" || !Number.isInteger(value) || value < min || value > maxU32) {
      throw new InvalidDefinition(node ?? definition, `The ${label} must be an unsigned 32-bit integer of at least ${min}.`);
    }
    return value;
  }

  function named(entries: Map<string, ts.Expression>, category: string): [string, ts.Expression][] {
    if (entries.size > maxTableSize) throw new InvalidDefinition(definition, `At most ${maxTableSize} ${category} can be declared.`);
    return [...entries.keys()].sort().map(name => {
      const node = entries.get(name)!;
      if (!/^[a-zA-Z][a-zA-Z0-9_]*$/.test(name) || name.includes("__")) {
        throw new InvalidDefinition(node, `Invalid identifier "${name}" in the ${category} table.`);
      }
      return [name, node];
    });
  }

  function code(node: ts.Expression | undefined, table: readonly { name: string }[], label: string): number {
    const value = requireValue(node, label);
    const index = table.findIndex(entry => entry.name === value);
    if (index < 0) throw new InvalidDefinition(node ?? definition, `Unknown ${label}: ${String(value)}.`);
    return index + 1;
  }

  const fields = named(properties(root.get("fields"), "field table"), "fields")
    .map(([name, value]) => ({ name, value: u32(value, `initial value of ${name}`) }));
  const targets = named(properties(root.get("targets"), "target table"), "targets").map(([name, node]): Target => {
    const kind = requireValue(node, "target kind");
    if (kind !== "flag" && kind !== "counter") throw new InvalidDefinition(node, "Native targets support flag and counter.");
    return { name, kind };
  });
  const predicates = named(properties(root.get("predicates"), "predicate table"), "predicates").map(([name, node]): Predicate => {
    const fieldsOfPredicate = properties(node, "predicate");
    assertKeys(fieldsOfPredicate, ["source", "name", "atLeast"], node);
    const source = requireValue(fieldsOfPredicate.get("source"), "predicate source");
    if (source !== "field" && source !== "target") throw new InvalidDefinition(node, "Predicate source must be a field or target.");
    const sourceCode = code(fieldsOfPredicate.get("name"), source === "field" ? fields : targets, source);
    const value = u32(fieldsOfPredicate.get("atLeast"), "predicate threshold", source === "target" ? 1 : 0);
    if (source === "target" && targets[sourceCode - 1].kind === "flag" && value !== 1) {
      throw new InvalidDefinition(node, "A flag threshold must be 1.");
    }
    return { name, source, code: sourceCode, value };
  });
  const operations: Operation[] = [];

  function actions(node: ts.Expression | undefined, label: string): Action[] {
    if (!node) return [];
    const array = expr.resolve(node);
    if (!ts.isArrayLiteralExpression(array) || array.elements.length > maxActions) {
      throw new InvalidDefinition(node, `The ${label} must be an array of at most ${maxActions} literal actions.`);
    }
    return array.elements.map(element => {
      const action = properties(element, "field update");
      assertKeys(action, ["field", "kind", "value"], element);
      const field = code(action.get("field"), fields, "field");
      const kind = requireValue(action.get("kind"), "update kind");
      if (kind !== "add" && kind !== "subtract") throw new InvalidDefinition(element, "Unsupported field update.");
      return { code: field, kind, value: u32(action.get("value"), "update amount") };
    });
  }

  for (const [name, node] of named(properties(root.get("operations"), "operation table"), "operations")) {
    const fieldsOfOperation = properties(node, "operation");
    assertKeys(fieldsOfOperation, ["predicate", "apply", "reconcile", "contribution", "requiresStable", "verification"], node);
    const predicateName = fieldsOfOperation.get("predicate");
    const predicate = predicateName ? code(predicateName, predicates, "predicate") : 0;
    const guard = predicates[predicate - 1];
    const apply = actions(fieldsOfOperation.get("apply"), "apply list");
    const reconcile = actions(fieldsOfOperation.get("reconcile"), "reconcile list");
    const requiredNode = fieldsOfOperation.get("requiresStable");
    const required = requiredNode ? requireValue(requiredNode, "stability requirement") : false;
    if (typeof required !== "boolean") throw new InvalidDefinition(requiredNode ?? node, "requiresStable must be boolean.");

    const contributionNode = fieldsOfOperation.get("contribution");
    let contribution: Contribution | undefined;
    if (contributionNode) {
      const data = properties(contributionNode, "permanent contribution");
      assertKeys(data, ["target", "value"], contributionNode);
      const target = code(data.get("target"), targets, "target");
      const value = u32(data.get("value"), "contribution amount", 1);
      if (targets[target - 1].kind === "flag" && value !== 1) {
        throw new InvalidDefinition(contributionNode, "A flag contribution must be 1.");
      }
      contribution = { code: target, value };
    }

    const stableByConstruction = contribution !== undefined && guard?.source !== "field" && !apply.length && !reconcile.length;
    if ((required || contribution) && !stableByConstruction) {
      const path = guard ? `${name} -> ${guard.name}` : name;
      diagnostics.push(diagnostic(node, 1001,
        `${path}: No permanent contribution is established by this operation's guard and updates.`));
    }
    if (!required && !contribution && guard?.source === "field") {
      diagnostics.push(diagnostic(node, 1001,
        `${name} -> ${guard.name}: A concurrent operation may invalidate this mutable field predicate before replay.`,
        false));
    }
    if (!contribution && guard?.source === "target") {
      diagnostics.push(diagnostic(predicateName ?? node, 1003,
        `${name}: A ledger guard requires a permanent contribution in this native game subset.`));
    }

    const verification = fieldsOfOperation.get("verification");
    if (verification) {
      const raw = expr.literal(verification);
      const queries = raw === undefined ? [undefined] : Array.isArray(raw) ? raw : [raw];
      for (const query of queries) {
        const result = await verifyNative(query, options.timeoutMs);
        if (result.status === "disproven") {
          diagnostics.push(diagnostic(verification, 1002,
            `${name}: The property is false in the supplied model. Counterexample: ${JSON.stringify(result.counterexample)}`,
            required || contribution !== undefined));
        } else if (result.status === "unknown") {
          diagnostics.push(diagnostic(verification, 1003, `${name}: The property could not be established in the supplied model. ${result.reason}`,
            required || contribution !== undefined));
        }
      }
    }
    operations.push({ name, predicate, apply, reconcile, contribution });
  }
  return { fields, targets, predicates, operations };
}

async function verifyNative(value: Literal | undefined, timeoutMs?: number): Promise<VerificationResult> {
  if (value === undefined || !value || typeof value !== "object" || Array.isArray(value)) {
    return { status: "unknown", reason: "A native proof must be literal model data." };
  }
  const query = value as unknown as VerificationQuery;
  if (!query.model?.fields || typeof query.model.fields !== "object" || Array.isArray(query.model.fields)) {
    return { status: "unknown", reason: "A native proof must declare the bounded fields in its model." };
  }
  const domain: Expr[] = [];
  for (const [name, sort] of Object.entries(query.model.fields)) {
    if (sort !== "int") continue;
    const field = { kind: "field", name } as const;
    domain.push({ kind: "ge", left: field, right: { kind: "int", value: 0 } });
    domain.push({ kind: "le", left: field, right: { kind: "int", value: maxU32 } });
  }
  if (query.model.invariant) domain.push(query.model.invariant);
  return verify({ ...query, model: { ...query.model, invariant: { kind: "and", operands: domain } } }, { timeoutMs });
}

function cppGame(game: Game): string {
  return [...cppHeader(), ...cppTables(game), cppLegacyGame(game), "}", ""].join("\n");
}

function cppHeader(scoped = false, eventInputs = false): string[] {
  return [
    "#pragma once",
    ...(scoped ? ["#include <algorithm>"] : []),
    "#include <array>",
    ...(scoped ? ["#include <cstddef>"] : []),
    "#include <cstdint>",
    ...(scoped ? ["#include <optional>"] : []),
    "#include <span>",
    ...(scoped ? ["#include <string_view>"] : []),
    '#include "bricks/tet/bayou/game.hpp"',
    ...(scoped ? ['#include "bricks/tet/game/setup.hpp"', '#include "bricks/tet/root_type.hpp"'] : []),
    ...(eventInputs ? ['#include "bricks/tet/bayou/owner_link.hpp"'] : []),
    "",
    "namespace tet_generated_game {",
    "using namespace bricks::tet::bayou;",
    "",
  ];
}

function cppSymbol(prefix: string, name: string, code: number): string {
  return `inline constexpr std::uint32_t ${prefix}_${name} = ${code}u;`;
}

function cppTables(game: Game): string[] {
  const lines: string[] = [];
  for (const [prefix, table] of [
    ...(game.classInfo ? [] : [["field", game.fields], ["target", game.targets]] as const),
    ["predicate", game.predicates], ["operation", game.operations],
  ] as const) {
    table.forEach(({ name }, index) => lines.push(cppSymbol(prefix, name, index + 1)));
  }
  lines.push("", `inline constexpr std::array<Lattice, ${game.targets.length}> targets{{`);
  for (const { kind } of game.targets) lines.push(`    Lattice::${kind === "flag" ? "Flag" : "Counter"},`);
  lines.push("}};", "");

  for (const [index, operation] of game.operations.entries()) {
    const number = index + 1;
    if (operation.captures?.length) {
      lines.push(`namespace captures_${operation.name} {`);
      for (const capture of operation.captures) {
        lines.push(`inline constexpr std::uint32_t capture_${capture.name} = ${capture.code}u;`);
      }
      const offsets = recordedOffsets(operation);
      for (const capture of operation.captures) {
        // Where a recorded input sits in the payload, after the code byte.
        const offset = offsets.get(capture);
        if (offset !== undefined) {
          lines.push(`inline constexpr Placement input_${capture.name}{.offset = ${1 + offset}u, .width = ${valueWidth(capture.max)}u};`);
        }
      }
      lines.push("}");
      lines.push(`inline constexpr std::array<RandomCapture, ${operation.captures.length}> captures_${number}{{`);
      for (const capture of operation.captures) {
        const offset = offsets.get(capture);
        const recorded = offset === undefined ? "" : `, .recorded = true, .offset = ${offset}u`;
        lines.push(`    {.code = ${capture.code}u, .min = ${capture.min}u, .max = ${capture.max}u, .count = ${capture.count}u${recorded}},`);
      }
      lines.push("}};");
    }
    // A field's lower bound, and a device id field holding (`equal`) or not (`differs`) an id: a literal 0 for none,
    // another id field, an input or the device's own (state-layout.md#device-ids-as-values).
    const comparisons = { field: "GreaterEqual", equal: "Equal", differs: "NotEqual" } as const;
    const applicationGuards = operationPredicates(game, operation)
      .filter(guard => guard.source === "field" || guard.source === "equal" || guard.source === "differs");
    lines.push(`inline constexpr std::array<Predicate, ${applicationGuards.length}> predicate_${number}{{`);
    for (const applicationGuard of applicationGuards) {
      if (applicationGuard.counterpart) throw Error("a transaction's counterpart requires the runtime backend");
      const operand = applicationGuard.valueField ? `, .value_field = ${applicationGuard.valueField}u` : "";
      const capture = applicationGuard.capture
        ? `, .capture = ${applicationGuard.capture}u, .element = ${applicationGuard.element ?? 0}u` : "";
      const self = applicationGuard.self ? ", .self = true" : "";
      const comparison = comparisons[applicationGuard.source as keyof typeof comparisons];
      lines.push(`    {.field = ${applicationGuard.code - 1}u, .comparison = Compare::${comparison}, .value = ${applicationGuard.value}u${operand}${capture}${self}},`);
    }
    lines.push("}};");
    for (const key of ["apply", "reconcile"] as const) {
      lines.push(`inline constexpr std::array<Action, ${operation[key].length}> ${key}_${number}{{`);
      for (const action of operation[key]) {
        // Schedules read recorded game time, which this backend lacks; the build refuses timed events before here.
        if (!isUpdate(action)) throw Error(`${action.kind} requires the runtime backend`);
        const update = { add: "Add", subtract: "Subtract", subtractClamped: "SubtractClamped", addClamped: "AddClamped", set: "Set" }[action.kind];
        const capture = action.capture
          ? `, .capture = ${action.capture}u, .element = ${action.element ?? 0}u` : "";
        const operand = action.valueField ? `, .value_field = ${action.valueField}u` : "";
        if (action.counterpart) throw Error("a transaction's counterpart requires the runtime backend");
        const self = action.self ? ", .self = true" : "";
        lines.push(`    {.field = ${action.code - 1}u, .update = Update::${update}, .value = ${action.value}u${capture}${operand}${self}},`);
      }
      lines.push("}};");
    }
  }

  lines.push("", `inline constexpr std::array<OperationDef, ${game.operations.length}> operations{{`);
  for (const [index, operation] of game.operations.entries()) {
    const number = index + 1;
    const guard = game.predicates[operation.predicate - 1];
    const ledgerGuard = guard?.source === "target" ? guard : undefined;
    const stable = operation.contribution;
    const authorization = ledgerGuard ? "Stable" : "Unconditional";
    const threshold = ledgerGuard
      ? `, .threshold = ${ledgerGuard.code - 1}u, .threshold_value = ${ledgerGuard.value}u`
      : "";
    const contribution = stable
      ? `{.authorization = Authorization::${authorization}, .target = ${stable.code - 1}u, .value = ${stable.value}u${threshold}}`
      : "{}";
    const captures = operation.captures?.length ? `, .captures = captures_${number}` : "";
    const admission = operation.rejectOnSubmit ? ", .reject_on_submit = true" : "";
    lines.push(`    {.code = ${number}u, .predicates = predicate_${number}, .apply = apply_${number}, .reconcile = reconcile_${number}, .stable = ${contribution}${captures}${admission}},`);
  }
  lines.push("}};");
  if (game.classInfo || hasBounds(game)) {
    lines.push(`inline constexpr std::array<FieldBounds, ${game.fields.length}> bounds{{`);
    for (const field of game.fields) {
      lines.push(`    {.min = ${field.min ?? 0}u, .max = ${field.max ?? maxU32}u},`);
    }
    lines.push("}};");
  }
  // Each field's place in the state bytes, as the runtime backend lays the class out (state-layout.md#packing).
  const layout = stateLayout(game);
  lines.push(`inline constexpr std::size_t state_bytes = ${layout.bytes};`,
    `inline constexpr std::array<Placement, ${game.fields.length}> layout{{`,
    ...layout.entries.map(entry => `    {.offset = ${entry.offset}u, .width = ${entry.width}u}, // ${entry.name}`),
    "}};",
    "/// The value of the field with one-based code `code` (a `field_` symbol) in `state`.",
    "constexpr std::uint64_t field_value(std::span<const std::uint8_t> state, std::uint32_t code) {",
    "    return load_value(state, layout[code - 1]);",
    "}");
  return lines;
}

/** The layout of the scalar fields, the only state the reference backend keeps: it refuses timers and timeline events. */
function stateLayout(game: Game): Layout {
  const layout = layoutOf(game, false);
  const entries = layout.entries.filter(entry => entry.kind === "field");
  if (entries.length !== game.fields.length) throw Error("the native reference backend keeps scalar fields only");
  return { entries, bytes: layout.bytes };
}

function hasBounds(game: Game): boolean {
  return game.fields.some(field => field.min !== undefined || field.max !== undefined);
}

function cppLegacyGame(game: Game): string {
  const type = `Game<${game.fields.length}, state_bytes>`;
  return `inline constexpr ${type} game{.initial = ${type}::pack({${game.fields.map(field => `${field.value}u`).join(", ")}}, layout).value(), .operations = operations${hasBounds(game) ? ", .bounds = bounds" : ""}, .layout = layout};`;
}

function numericGame(game: Game) {
  const payloadBytes = eventPayloadBytes(game);
  return {
    ...(!game.classInfo || game.fields.every(field => field.initializer?.kind === "literal")
      ? { fields: game.fields.map(field => field.value) } : {}),
    ...(hasBounds(game)
      ? { bounds: game.fields.map(f => [f.min ?? 0, f.max ?? maxU32]) } : {}),
    ...(payloadBytes > 1 ? { eventPayloadBytes: payloadBytes } : {}),
    targets: game.targets.map(target => target.kind === "flag" ? 1 : 2),
    // Sources: field 1, target 2, a device id field holding an id 3, not holding it 4; then the operand, and 1 last
    // for the device's own id.
    predicates: game.predicates.map(predicate => [
      { field: 1, target: 2, equal: 3, differs: 4 }[predicate.source as "field" | "target" | "equal" | "differs"],
      predicate.code, predicate.value,
      ...(predicate.valueField || predicate.capture || predicate.self ? [predicate.valueField ?? 0] : []),
      ...(predicate.capture || predicate.self ? [predicate.capture ?? 0, predicate.element ?? 0] : []),
      ...(predicate.self ? [1] : []),
    ]),
    operations: game.operations.map((operation, index) => [
      index + 1,
      operation.predicates ?? operation.predicate,
      operation.apply.map(numericAction),
      operation.reconcile.map(numericAction),
      operation.contribution ? [operation.contribution.code, operation.contribution.value] : [],
      ...(operation.captures?.length || operation.rejectOnSubmit
        ? [(operation.captures ?? []).map(c => [c.code, c.min, c.max, c.count, ...(c.payloadWord ? [1] : [])])] : []),
      ...(operation.rejectOnSubmit ? [1] : []),
    ]),
  };
}

function jsGame(instructions: object): string {
  return `// Generated game registration data. Dispatch and state live in C++.\nexport default ${JSON.stringify(instructions)};\n`;
}

function numericAction(action: Action): number[] {
  if (!isUpdate(action)) throw Error(`${action.kind} requires the runtime backend`);
  const update = { add: 1, subtract: 2, subtractClamped: 3, set: 4, addClamped: 5 }[action.kind];
  return [
    action.code, update, action.value,
    ...(action.capture || action.valueField ? [action.capture ?? 0, action.element ?? 0] : []),
    ...(action.valueField ? [action.valueField] : []),
  ];
}

const scopes = { local: 1, neighborhood: 2, global: 3, environment: 4 } as const;
const sections = { info: 1, state: 2 } as const;
const codecs = { number: 1, flag: 2, counter: 3, device: 4 } as const;

type ScopedField = Field | Target;

function ownedFields(game: Game): ScopedField[] {
  return [...game.fields, ...game.targets]
    .filter(field => field.ownerClass === game.classInfo!.code)
    .sort((a, b) => a.fieldCode! - b.fieldCode!);
}

function fieldBounds(field: ScopedField): [number, number] {
  return "kind" in field ? [0, field.kind === "flag" ? 1 : maxU32] : [field.min ?? 0, field.max ?? maxU32];
}

function initializerParts(init: Initializer): [number, number, number] {
  switch (init.kind) {
    case "literal": return [1, init.value, 0];
    case "random": return [2, init.min, init.max];
    case "bundle": return [3, init.index, 0]; // The reference backend keeps sorted positions.
  }
}

function numericSetup(field: ScopedField): number[] {
  return [field.ownerClass! * 0x1_0000 + field.fieldCode!, ...fieldBounds(field), ...initializerParts(field.initializer!)];
}

function numericBinding(field: ScopedField): number[] {
  return [
    field.ownerClass!, field.fieldCode!,
    scopes[field.scope!], sections[field.section!], codecs["kind" in field ? field.kind as "flag" | "counter" : field.codecKind!],
    ...fieldBounds(field),
  ];
}

function legacyClass(game: Game): boolean {
  return game.legacyObject === true && !game.classInfo!.singleton &&
    game.fields.every(field => field.scope === "local" && field.initializer?.kind === "literal") &&
    game.targets.every(target => target.scope === "global" &&
      target.initializer?.kind === "literal" && target.initializer.value === 0);
}

/** Each recorded capture's byte offset among the operation's recorded values: they are packed in recorded order. */
function recordedOffsets(operation: Operation): Map<Capture, number> {
  const offsets = new Map<Capture, number>();
  let offset = 0;
  for (const capture of [...operation.captures ?? []].filter(item => item.payloadWord)
    .sort((a, b) => a.payloadWord! - b.payloadWord!)) {
    offsets.set(capture, offset);
    offset += capture.count * valueWidth(capture.max);
  }
  return offsets;
}

/** Bytes of an operation's payload: its code, then its recorded values. */
function operationPayloadBytes(operation: Operation): number {
  return 1 + (operation.captures ?? []).filter(item => item.payloadWord)
    .reduce((sum, capture) => sum + capture.count * valueWidth(capture.max), 0);
}

function eventPayloadBytes(game: Game): number {
  return Math.max(1, ...game.operations.map(operationPayloadBytes));
}

function numericClasses(games: Game[]): object {
  return {
    ...(games.length === 1 && legacyClass(games[0]) ? numericGame(games[0]) : {}),
    requiredRoot: games[0].requiredRoot === "full" ? 1 : 0,
    bundleKeyCount: games[0].bundleKeys!.length,
    classes: games.map(game => ({
      code: game.classInfo!.code, singleton: Number(game.classInfo!.singleton),
      ...numericGame(game),
      fieldBindings: game.fields.map(numericBinding),
      targetBindings: game.targets.map(numericBinding),
      setup: ownedFields(game).map(numericSetup),
    })),
  };
}

function cppSetup(name: string, fields: readonly ScopedField[]): string[] {
  return [
    `inline constexpr std::array<SetupField, ${fields.length}> ${name}{{`,
    ...fields.map(field => {
      const [code, min, max, kind, first, last] = numericSetup(field);
      return `    {.code = ${code}u, .bounds = {.min = ${min}u, .max = ${max}u}, .initializer = {.kind = InitKind::${["Literal", "Random", "Bundle"][kind - 1]}, .first = ${first}u, .last = ${last}u}},`;
    }),
    "}};",
    `static_assert(valid_setup(${name}));`,
  ];
}

function cppBindings(name: string, fields: readonly ScopedField[]): string[] {
  return [
    `inline constexpr std::array<FieldBinding, ${fields.length}> ${name}{{`,
    ...fields.map(field => {
      const [ownerClass, fieldCode, scope, section, codec, min, max] = numericBinding(field);
      return `    {.owner_class = ${ownerClass}u, .field_code = ${fieldCode}u, .scope = ${scope}u, .section = ${section}u, .codec = ${codec}u, .min = ${min}u, .max = ${max}u},`;
    }),
    "}};",
  ];
}

function cppNames(game: Game): string[] {
  const lines: string[] = [];
  for (const section of ["info", "state", "environment"] as const) {
    lines.push(`namespace ${section} {`);
    game.fields.forEach((field, index) => {
      if (field.section === section) lines.push(cppSymbol("field", field.name, index + 1));
    });
    game.targets.forEach((target, index) => {
      if ((target.scope === "environment" ? "environment" : "state") === section) {
        lines.push(cppSymbol("target", target.name, index + 1));
      }
    });
    lines.push("}");
  }
  return lines;
}

function cppEventPayload(bytes: number): string[] {
  return [
    `inline constexpr std::size_t event_payload_bytes = ${bytes};`,
    "using EventPayload = std::array<std::uint8_t, event_payload_bytes>;",
    "static_assert(PacketCodec<2, event_payload_bytes>::max_packet_bytes <= LinkEnvelope<>::max_payload_bytes);",
    "// Supply the recorded inputs in payload order, excluding the operation code.",
    "constexpr std::optional<EventPayload> pack_event_payload(",
    "    std::uint32_t opcode, std::span<const std::uint64_t> input) {",
    "    if (opcode == 0 || opcode > operations.size()) return std::nullopt;",
    "    return GameDefinition::payload<event_payload_bytes>(operations[opcode - 1], input);",
    "}",
  ];
}

function cppClass(game: Game, environment: readonly Target[], legacy: boolean): string[] {
  const { name, code, singleton } = game.classInfo!;
  const payloadBytes = eventPayloadBytes(game);
  const application = `operations, bounds, ${payloadBytes > 1 ? "event_payload_bytes" : "1"}, layout`;
  const owned = ownedFields(game);
  const usesEnvironment = environment.some(target => target.ownerClass !== code);
  const from = (field: ScopedField) => field.ownerClass === code
    ? `values[${owned.indexOf(field)}]`
    : `environment.values[${environment.indexOf(field as Target)}]`;
  const describe = (field: ScopedField) => field.ownerClass === code
    ? `setup_fields[${owned.indexOf(field)}]`
    : `environment_setup[${environment.indexOf(field as Target)}]`;
  return [
    `namespace class_${name} {`,
    `inline constexpr std::uint32_t class_code = ${code}u;`,
    `inline constexpr bool singleton = ${singleton};`,
    ...cppNames(game),
    ...cppBindings("field_bindings", game.fields),
    ...cppBindings("target_bindings", game.targets),
    ...cppSetup("setup_fields", owned),
    ...cppTables(game),
    `using GameDefinition = Game<${game.fields.length}, state_bytes>;`,
    ...(payloadBytes > 1 ? cppEventPayload(payloadBytes) : []),
    "// The setup's words, one a field; bind_game lays them out in the state's bytes.",
    "struct InitialValues {",
    "    GameDefinition::Values fields;",
    `    std::array<FieldValue, ${game.targets.length}> targets;`,
    "};",
    "constexpr std::optional<InitialValues> resolve_initial(",
    `    const SetupContext& owner_context${usesEnvironment ? ", const EnvironmentInitial& environment" : ""}) {`,
    ...(usesEnvironment ? ["    if (!valid_environment_initial(environment)) return std::nullopt;"] : []),
    `    std::array<FieldValue, ${owned.length}> values{};`,
    "    if (!resolve_setup(setup_fields, owner_context, values)) return std::nullopt;",
    `    return InitialValues{.fields = {${game.fields.map(from).join(", ")}}, .targets = {${game.targets.map(from).join(", ")}}};`,
    "}",
    "constexpr GameDefinition bind_game(const InitialValues& initial) {",
    "    return {.initial = GameDefinition::pack(initial.fields, layout).value_or(GameDefinition::State{}),",
    "            .operations = operations, .bounds = bounds, .layout = layout};",
    "}",
    "// Install both fields and target baselines before using the replica.",
    "constexpr auto bind_application(const InitialValues& initial) {",
    `    auto application = game_application<${application}>(bind_game(initial).initial);`,
    "    application.requires_initialization = true;",
    "    application.owner_scoped = true;",
    "    return application;",
    "}",
    "// Construct a replica for journal recovery. Installing setup enables its operation paths.",
    "constexpr auto bootstrap_application() {",
    `    auto application = game_application<${application}>(GameDefinition::State{});`,
    "    application.requires_initialization = true;",
    "    application.owner_scoped = true;",
    "    return application;",
    "}",
    "constexpr bool valid_initial(const InitialValues& initial) {",
    ...game.fields.map((field, index) =>
      `    if (!matches_setup(${describe(field)}, initial.fields[${index}])) return false;`),
    ...game.targets.map((target, index) =>
      `    if (!matches_setup(${describe(target)}, initial.targets[${index}])) return false;`),
    "    return GameDefinition::pack(initial.fields, layout) && bind_game(initial).valid();",
    "}",
    "// Each setup value as 4 bytes, little endian, fields then targets: the journal's setup prefix.",
    `inline constexpr std::size_t setup_bytes = ${4 * (game.fields.length + game.targets.length)};`,
    "constexpr Placement setup_value(std::size_t i) { return {.offset = static_cast<std::uint16_t>(4 * i), .width = 4}; }",
    "constexpr bool resolve_setup(",
    "    const SetupContext& owner_context,",
    ...(usesEnvironment ? ["    const EnvironmentInitial& environment,"] : []),
    "    std::span<std::uint8_t, setup_bytes> bytes) {",
    `    const auto initial = resolve_initial(owner_context${usesEnvironment ? ", environment" : ""});`,
    "    if (!initial) return false;",
    "    for (std::size_t i = 0; i < initial->fields.size(); ++i) store_value(bytes, setup_value(i), initial->fields[i]);",
    "    for (std::size_t i = 0; i < initial->targets.size(); ++i)",
    "        store_value(bytes, setup_value(initial->fields.size() + i), initial->targets[i]);",
    "    return true;",
    "}",
    "template<class ReplicaType>",
    "bool install_setup(ReplicaType& replica, std::span<const std::uint8_t, setup_bytes> bytes) {",
    "    InitialValues initial{};",
    "    for (std::size_t i = 0; i < initial.fields.size(); ++i)",
    "        initial.fields[i] = static_cast<FieldValue>(load_value(bytes, setup_value(i)));",
    "    for (std::size_t i = 0; i < initial.targets.size(); ++i)",
    "        initial.targets[i] = static_cast<FieldValue>(load_value(bytes, setup_value(initial.fields.size() + i)));",
    "    return valid_initial(initial) && replica.initialize(bind_game(initial).initial, initial.targets);",
    "}",
    ...(legacy ? [
      ...game.fields.map(({ name }, index) => cppSymbol("field", name, index + 1)),
      ...game.targets.map(({ name }, index) => cppSymbol("target", name, index + 1)),
      cppLegacyGame(game),
    ] : []),
    "}",
    "",
  ];
}

function cppEnvironment(targets: readonly Target[]): string[] {
  if (!targets.length) return [];
  return [
    `inline constexpr std::uint32_t environment_owner_class = ${targets[0].ownerClass}u;`,
    ...cppSetup("environment_setup", targets),
    "struct EnvironmentInitial {",
    `    std::array<FieldValue, ${targets.length}> values;`,
    "};",
    "constexpr std::optional<EnvironmentInitial> resolve_environment(const SetupContext& owner_context) {",
    "    EnvironmentInitial initial{};",
    "    if (!resolve_setup(environment_setup, owner_context, initial.values)) return std::nullopt;",
    "    return initial;",
    "}",
    "constexpr bool valid_environment_initial(const EnvironmentInitial& initial) {",
    "    for (std::size_t i = 0; i < initial.values.size(); ++i) {",
    "        if (!matches_setup(environment_setup[i], initial.values[i])) return false;",
    "    }",
    "    return true;",
    "}",
    "",
  ];
}

function cppBundleKey(value: string): string {
  const bytes = Buffer.from(value, "utf8");
  const escaped = Array.from(bytes, byte => "\\" + byte.toString(8).padStart(3, "0")).join("");
  return `    {"${escaped}", ${bytes.length}},`;
}

function cppClasses(games: Game[]): string {
  const keys = games[0].bundleKeys!;
  const environment = games[0].targets.filter(target => target.scope === "environment");
  const legacy = games.length === 1 && legacyClass(games[0]);
  return [
    ...cppHeader(true, games.some(game => eventPayloadBytes(game) > 1)),
    `inline constexpr bricks::tet::RootType required_root = bricks::tet::RootType::${games[0].requiredRoot === "full" ? "Full" : "Partial"};`,
    "constexpr bool can_host(bricks::tet::RootType capability) { return bricks::tet::supports_root(capability, required_root); }",
    "inline constexpr bool hard_root_features = bricks::tet::root_hard_features(required_root);",
    "// Binding arrays follow the scalar and target operand tables, respectively.",
    "struct FieldBinding {",
    "    std::uint32_t owner_class;",
    "    std::uint32_t field_code;",
    "    std::uint32_t scope;   // Local, neighborhood, global, environment (1 through 4)",
    "    std::uint32_t section; // Info, state (1 through 2)",
    "    std::uint32_t codec;   // Number, flag, counter, device id (1 through 4)",
    "    std::uint32_t min = 0;",
    "    std::uint32_t max = 0xffffffffu;",
    "};",
    `inline constexpr std::array<std::string_view, ${keys.length}> bundle_keys{{`,
    ...keys.map(cppBundleKey),
    "}};",
    "",
    "constexpr bool matches_setup(const SetupField& field, FieldValue value) {",
    "    if (value < field.bounds.min || value > field.bounds.max) return false;",
    "    switch (field.initializer.kind) {",
    "    case InitKind::Literal: return value == field.initializer.first;",
    "    case InitKind::Random: return value >= field.initializer.first && value <= field.initializer.last;",
    "    case InitKind::Bundle: return true;",
    "    }",
    "    return false;",
    "}",
    "",
    ...cppEnvironment(environment),
    ...games.flatMap(game => cppClass(game, environment, legacy)),
    ...(legacy ? [`using namespace class_${games[0].classInfo!.name};`, ""] : []),
    "}",
    "",
  ].join("\n");
}

/** A scalar field update, the only actions the native reference backend has; the build refuses the others first. */
function isUpdate(action: Action): action is Action & { kind: "add" | "subtract" | "subtractClamped" | "addClamped" | "set" } {
  return action.kind === "add" || action.kind === "subtract" || action.kind === "subtractClamped" ||
    action.kind === "addClamped" || action.kind === "set";
}

/**
 * Every global value of a class and every environment value, by code, with its width (state-layout.md#widths): the
 * layout of publication frames' blocks (publications.md#frames): a class's own global fields and monotonic globals,
 * and the environment's monotonic fields, which every class that writes one declares alike.
 */
/** Each device type's distance thresholds and table budgets, from `neighborhood.distance` and `deviceTypes`. */
function deviceTypes(distance: readonly DistanceThreshold[], budgets: readonly DeviceTypeBudget[]): DeviceTypeSettings[] {
  const names = [...new Set([...distance, ...budgets].map(item => item.deviceType))];
  return names.map(deviceType => {
    const { touch = -50, near = -70 } = distance.find(item => item.deviceType === deviceType) ?? {};
    const budget = budgets.find(item => item.deviceType === deviceType);
    return { deviceType, touch, near, neighborhoodBytes: budget?.neighborhoodBytes ?? deviceLimits.neighborhoodBytes,
      transactionBytes: budget?.transactionBytes ?? deviceLimits.transactionBytes };
  });
}

function publishedValues(games: readonly Game[]): { code: number; width: number }[] {
  const values = new Map<number, number>();
  const add = (code: number, width: number) => {
    if (values.has(code) && values.get(code) !== width) throw Error(`Published value ${code} has two widths`);
    values.set(code, width);
  };
  for (const game of games) {
    const own = (item: Field | Target) => !game.classInfo || item.ownerClass === game.classInfo.code;
    const code = (item: Field | Target, index: number) => (item.ownerClass ?? 0) * 65536 + (item.fieldCode ?? index + 1);
    game.fields.forEach((field, index) => {
      if (field.scope === "global" && own(field)) add(code(field, index), fieldWidth(field));
    });
    game.targets.forEach((target, index) => {
      if ((target.scope === "global" && own(target)) || target.scope === "environment") add(code(target, index), targetWidth(target));
    });
  }
  return [...values].map(([code, width]) => ({ code, width })).sort((a, b) => a.code - b.code);
}
