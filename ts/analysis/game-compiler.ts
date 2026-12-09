import { fieldWidth, formatLayout, layoutOf, targetWidth } from "./layout.js";
import ts from "typescript";
import type { Expr, VerificationQuery, VerificationResult } from "../verification/model.js";
import { verify } from "../verification/verifier.js";
import { expressions, type Literal } from "./expressions.js";
import { capacityProblems, encodeRuntimePackage, type DeviceTypeSettings, type RuntimePackage } from "./runtime-package.js";
import { adapterTables, type AdapterBundleOptions, type AdapterEntry, type AdapterTables, type BundledAdapter } from "./adapter-core.js";
import { resolve } from "./virtual-path.js";
import type { SetupKeyHash } from "./setup-keys.js";
import { partialGameSource, runtimeGameSource } from "./runtime-game.js";
import { readDeviceClasses } from "./device-class.js";
import { deviceLimitProblems, deviceLimits, tableBudgets } from "./device-limits.js";
import { cardLayout, provisionProblems } from "./card-layout.js";
import { neighborhoodPlan, neighborhoodTimingCode } from "./neighborhood.js";
import { timelineDiagnostics } from "./timeline-budget.js";
import { verifyScopedPackage, applyScopedVerification, applyRootVerification, type ScopedOperationVerification, type ScopedRootVerification } from "./scoped-verification.js";
import { InvalidDefinition, operationPredicates, type GameModel as Game, type Target, type Predicate, type Action, type Contribution, type Operation, type Field, type DeviceTypeBudget, type DistanceThreshold } from "./game-model.js";

const maxU32 = 0xffff_ffff;
const maxTableSize = 32;
const maxActions = 8;

export interface BuildOptions {
  timeoutMs?: number;
  authoringFileName?: string;
  package?: {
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

/** What a build needs from where it runs: the filesystem (game-build.ts) or Studio's in-memory project (browser-game.ts). */
export interface GameCompilerHost {
  /** The authoring declaration files a project may import (`games/authoring.d.ts`), unless BuildOptions names one. */
  authoringFiles: readonly string[];
  /** The package name when BuildOptions names none: the project's directory name on the filesystem. */
  defaultPackageName: string;
  /** Bundles, lowers and probes the device adapters (adapter-core.ts `bundleAdapters` with the host's platform). */
  bundleAdapters(entries: readonly AdapterEntry[], classes: readonly AdapterTables[],
    options: AdapterBundleOptions): Promise<{ adapters: BundledAdapter[]; diagnostics: ts.Diagnostic[] }>;
}

/** One output file of a runtime package build, named relative to the output directory. */
export interface GameArtifact {
  name: string;
  content: string | Uint8Array;
}

export interface CompileResult {
  diagnostics: readonly ts.Diagnostic[];
  /** Each class's JS, the adapters, `invariants.js` when there are invariants, and `package.bin` last; none on errors. */
  artifacts?: readonly GameArtifact[];
  runtimePackage?: RuntimePackage;
  verification?: readonly ScopedOperationVerification[];
  /** The root class's `once` timeline events and field reports, when the package has a root class. */
  rootVerification?: ScopedRootVerification;
  /** The printout of each class's state layout (tet/docs/state-layout.md). */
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
    return 'A pausable game must declare pausedEvents: "discard": under remoteReconciliation "always", events a device made ' +
      "during a pause it had not heard of are then skipped at commitment.";
  }
  if (!allowPause && pausedEvents) return "pausedEvents applies only to a pausable game; declare allowPause: true.";
  return { allowPause };
}

/**
 * Compiles a type-checked game program into a runtime package in memory: each class's JS, its adapters and
 * `package.bin` (tet/docs/game-build.md). Uses no Node API, so the filesystem build and Studio share it.
 */
export async function compileGame(program: ts.Program, options: BuildOptions, host: GameCompilerHost,
  compilerDiagnostics: readonly ts.Diagnostic[] = []): Promise<CompileResult> {
  if (compilerDiagnostics.some(isError)) return { diagnostics: compilerDiagnostics };
  const diagnostics = [...compilerDiagnostics];
  const authoringFiles = options.authoringFileName ? [resolve(options.authoringFileName)] : host.authoringFiles;
  let game: Game | undefined;
  let classes: Game[] | undefined;
  try {
    classes = readDeviceClasses(program, authoringFiles, diagnostics,
      { setupKeyHash: options.setupKeyHash, allowPause: options.package?.allowPause });
    if (!classes) game = await readGame(program, options, authoringFiles, diagnostics);
  } catch (error) {
    if (!(error instanceof InvalidDefinition)) throw error;
    diagnostics.push(diagnostic(error.node, error.code, error.message));
    return { diagnostics };
  }
  if (diagnostics.some(isError)) return { diagnostics };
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
  // partial-root only, refused while reading the classes.
  const partial = classes?.[0]?.package?.kind === "partial";
  // A game with a full root in the default mode is built for `LocalPlay`: ABI 2 classes with global fields
  // (tet/docs/neighborhood-interactions.md#the-device-records-and-the-outbox). Only "always" stays on Bayou histories.
  const local = partial || (classes?.[0]?.package?.kind === "full" &&
    (classes[0].package.remoteReconciliation ?? "never") === "never");
  const unbuilt = (classes ?? []).map(item => fullRootConstruct(item, local)).find(item => item);
  if (unbuilt && !partial) {
    const message = `${unbuilt.message} A game with a full root cannot have it (tet/docs/game-build.md#partial-or-full).`;
    diagnostics.push(unbuilt.node ? diagnostic(unbuilt.node, 1003, message) : packageDiagnostic(message));
    return { diagnostics, verification, rootVerification };
  }

  if (diagnostics.some(isError)) return { diagnostics, verification, rootVerification };
  const games = classes ?? [game!];
  const pause = pausePolicy(games[0].package, options.package);
  if (typeof pause === "string") {
    diagnostics.push(packageDiagnostic(pause));
    return { diagnostics, verification, rootVerification };
  }
  const allowPause = pause.allowPause;
  // A stable contribution is irreversible once made, so a pausable game, which discards, could not take one back.
  const stable = allowPause ? games.flatMap(g => g.operations.filter(op => op.contribution)) : [];
  if (stable.length) {
    diagnostics.push(...stable.map(operation => {
      const message = `${operation.name}: a pausable game cannot have stable events; their effect cannot be taken back when the event is discarded.`;
      return operation.sourceNode ? diagnostic(operation.sourceNode, 1005, message) : packageDiagnostic(message);
    }));
    return { diagnostics, verification, rootVerification };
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
    return { diagnostics, verification, rootVerification };
  }
  const metadata = options.package ?? { name: host.defaultPackageName, revision: 1 };
  const shared = games[0].package;
  const logicFiles = program.getSourceFiles()
    .filter(source => !source.isDeclarationFile && !program.isSourceFileFromExternalLibrary(source))
    .map(source => source.fileName);
  const bundled = await host.bundleAdapters([...shared?.adapters ?? [], ...metadata.adapters ?? []], games.map(adapterTables), {
    compilerOptions: program.getCompilerOptions(), logicFiles, authoringFiles,
  });
  diagnostics.push(...bundled.diagnostics);
  if (diagnostics.some(isError)) return { diagnostics, verification, rootVerification };
  const sources = games.map(g => onPartial(g) ? partialGameSource(g, requests)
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
    return { diagnostics, verification, rootVerification };
  }
  let bytes: Uint8Array;
  try {
    bytes = encodeRuntimePackage(runtimePackage);
  } catch (error) {
    diagnostics.push(packageDiagnostic(error instanceof Error ? error.message : String(error)));
    return { diagnostics, verification, rootVerification };
  }
  const artifacts: GameArtifact[] = [
    ...games.map((g, index) => ({ name: g.classInfo ? `class-${g.classInfo.code}.js` : "game.js", content: sources[index] })),
    ...bundled.adapters.map(adapter => ({
      name: `adapter-${encodeURIComponent(adapter.className)}-${encodeURIComponent(adapter.deviceType)}.js`, content: adapter.code,
    })),
    ...runtimePackage.invariants ? [{ name: "invariants.js", content: runtimePackage.invariants }] : [],
    { name: "package.bin", content: bytes },
  ];
  const printout = [...games.map(g => formatLayout(g.classInfo?.name ?? "game", layoutOf(g, onPartial(g)))),
    ...budgets.printout ? [budgets.printout] : []].join("\n");
  return { diagnostics, artifacts, runtimePackage, verification, rootVerification, layouts: printout };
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
 * In the default mode (`local`) the devices play in `LocalPlay`, whose carrier spreads environment Flags and GCounters
 * as LVars under either kind of root, so an event's threshold guards and contributions inside its action are built
 * there; `observe.environment` and a reaction's are not, as no game with a full root runs them yet.
 */
function fullRootConstruct(game: Game, local: boolean): { node?: ts.Node; message: string } | undefined {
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
    // (neighborhood-interactions.md#both-kinds-of-root), but for an event's threshold guards and contributions in the
    // default mode.
    const uses = operation.captures?.some(capture => capture.observe?.kind === "environment") ? "an LVar read (observe.environment)"
      : local ? undefined
      : operationPredicates(game, operation).some(item => item.source === "lvar") ? "an LVar threshold guard"
      : operation.apply.some(item => item.kind === "contribute") ? "a contribution inside its action" : undefined;
    if (uses) return { node: operation.sourceNode, message: `Event ${name}.${operation.name} uses ${uses}, which needs the partial-root runtime.` };
  }

  const reaction = (game.reactions ?? []).find(item => item.apply.some(action => action.kind === "contribute") ||
    item.predicates.some(code => game.predicates[code - 1]?.source === "lvar"));
  if (reaction) return { node: reaction.sourceNode, message: `A reaction of class ${name} contributes or reads an LVar threshold, which needs the partial-root runtime.` };
}

/**
 * The root a runtime package needs: a device-class package's derived or declared kind, which also makes a partial-root package
 * ABI 2 (tet/docs/game-build.md#partial-or-full). Legacy single-object games have no device classes and so no partial-root
 * runtime: they always need a full root.
 */
export function requiredRoot(games: readonly Game[]): "partial" | "full" {
  return games.every(g => g.classInfo && g.requiredRoot === "partial") ? "partial" : "full";
}

async function readGame(program: ts.Program, options: BuildOptions, authoringFiles: readonly string[],
  diagnostics: ts.Diagnostic[]): Promise<Game> {
  const checker = program.getTypeChecker();
  const sources = program.getSourceFiles().filter(source => !source.isDeclarationFile && !program.isSourceFileFromExternalLibrary(source));
  const expr = expressions(checker, sources, { rejectDuplicateProperties: true });
  const factories = new Set<ts.Symbol>();
  for (const candidate of authoringFiles) {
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
      if (!keys.includes(key)) throw new InvalidDefinition(node ?? fallback, `Unsupported defineGame property "${key}".`);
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
    if (kind !== "flag" && kind !== "counter") throw new InvalidDefinition(node, "defineGame targets are flags and counters.");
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
        `${name}: A ledger guard requires a permanent contribution in a defineGame game.`));
    }

    const verification = fieldsOfOperation.get("verification");
    if (verification) {
      const raw = expr.literal(verification);
      const queries = raw === undefined ? [undefined] : Array.isArray(raw) ? raw : [raw];
      for (const query of queries) {
        const result = await verifyDefinedGame(query, options.timeoutMs);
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

async function verifyDefinedGame(value: Literal | undefined, timeoutMs?: number): Promise<VerificationResult> {
  if (value === undefined || !value || typeof value !== "object" || Array.isArray(value)) {
    return { status: "unknown", reason: "A defineGame proof must be literal model data." };
  }
  const query = value as unknown as VerificationQuery;
  if (!query.model?.fields || typeof query.model.fields !== "object" || Array.isArray(query.model.fields)) {
    return { status: "unknown", reason: "A defineGame proof must declare the bounded fields in its model." };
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

/**
 * Every global value of a class and every environment value, by code, with its width (state-layout.md#widths): the
 * layout of publication frames' blocks (publications.md#frames): a class's own global fields and monotonic globals,
 * and the environment's monotonic fields, which every class that writes one declares alike.
 */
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
