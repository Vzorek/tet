import { fieldWidth, formatLayout, layoutOf, targetWidth } from "./layout.js";
import ts from "typescript";
import type { Expr, VerificationQuery, VerificationResult } from "../verification/model.js";
import { verify } from "../verification/verifier.js";
import { capacityProblems, encodeRuntimePackage, type DeviceTypeSettings, type RuntimePackage } from "./runtime-package.js";
import { adapterTables, type AdapterBundleOptions, type AdapterEntry, type AdapterTables, type BundledAdapter } from "./adapter-core.js";
import { resolve } from "./virtual-path.js";
import type { SetupKeyHash } from "./setup-keys.js";
import { partialGameSource, runtimeGameSource } from "./runtime-game.js";
import { bundleCallbacks, unwrappedCallbacks } from "./callbacks.js";
import { readDeviceClasses } from "./device-class.js";
import { readSetups, type BuiltSetup } from "./setup-file.js";
import { argOf, callerMessage, callIn, entriesOf, itemsOf, literalOf, runDefinition, type Bundler, type Definition, type Expr as Given } from "./definition.js";
import { arenaBytes, deviceLimitProblems, deviceLimits, tableBudgets } from "./device-limits.js";
import { cardLayout, provisionProblems } from "./card-layout.js";
import { neighborhoodPlan, neighborhoodTimingCode } from "./neighborhood.js";
import { interfaceProblems } from "./device-types.js";
import { timelineDiagnostics } from "./timeline-budget.js";
import { verifyScopedPackage, applyScopedVerification, applyRootVerification, type ScopedOperationVerification, type ScopedRootVerification } from "./scoped-verification.js";
import { InvalidDefinition, operationPredicates, ruleArms, type GameModel as Game, type Target, type Predicate, type Action, type Contribution, type Operation, type Field, type SetupKey, type DeviceTypeBudget, type DistanceThreshold, type DeviceValues } from "./game-model.js";

const maxU32 = 0xffff_ffff;
const maxTableSize = 32;
const maxActions = 8;

export interface BuildOptions {
  resourceLimit?: number;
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
  /** esbuild's `build`, which bundles the game's definition to run it (definition.ts). */
  build: Bundler;
  /** Bundles, lowers and probes the device adapters (adapter-core.ts `bundleAdapters` with the host's platform). */
  bundleAdapters(entries: readonly AdapterEntry[], classes: readonly AdapterTables[],
    options: AdapterBundleOptions): Promise<{ adapters: BundledAdapter[]; diagnostics: ts.Diagnostic[] }>;
  /**
   * Loads classes, each its logic and its adapter ("" for none), into one of the devices' engines with `arenaBytes` of
   * memory, as a device does its guests and then its own; the error, or "" (simulator/bindings.cpp `loadLogic`).
   * Without it, the build cannot tell whether a class fits.
   */
  loadLogic?: (classes: readonly (readonly [logic: string, adapter: string])[], arenaBytes: number) => string;
}

/** The least memory, to 256 bytes, in which `loads`, above `from` which is too little; none up to 256 KiB. */
function smallestArena(loads: (bytes: number) => boolean, from: number): number | undefined {
  let low = from, high = 256 * 1024;
  if (!loads(high)) return undefined;
  while (high - low > 256) {
    const middle = Math.floor((low + high) / 2);
    if (loads(middle)) high = middle; else low = middle;
  }
  return high;
}

/** One output file of a runtime package build, named relative to the output directory. */
export interface GameArtifact {
  name: string;
  content: string | Uint8Array;
}

export interface CompileResult {
  diagnostics: readonly ts.Diagnostic[];
  /** Each class's JS, the adapters, `invariants.js` when there are invariants, `package.bin`, then each setup's `setup-<number>.json`; none on errors. */
  artifacts?: readonly GameArtifact[];
  runtimePackage?: RuntimePackage;
  verification?: readonly ScopedOperationVerification[];
  /** The root class's `once` timeline events and field reports, when the package has a root class. */
  rootVerification?: ScopedRootVerification;
  /** The printout of each class's state layout (docs/storage.md). */
  layouts?: string;
  /**
   * The names table's lines after its header (docs/compiler.md): for the admin's live view only,
   * never in the package. The filesystem build writes it as `names.txt` with the package's SHA-256 first.
   */
  names?: string;
  /** The setups of the project's setup files (setup-file.ts), each also an artifact `setup-<number>.json`. */
  setups?: readonly BuiltSetup[];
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
    return 'A pausable game must declare pausedEvents: "discard": under corrections "liveCorrections", events a device made ' +
      "during a pause it had not heard of are then skipped at commitment.";
  }
  if (!allowPause && pausedEvents) return "pausedEvents applies only to a pausable game; declare allowPause: true.";
  return { allowPause };
}

/**
 * Compiles a type-checked game program into a runtime package in memory: runs its definition, then builds each class's
 * JS, its adapters and `package.bin` from what the definition built (docs/compiler.md). Uses no Node API, so the
 * filesystem build and Studio share it.
 */
export async function compileGame(program: ts.Program, options: BuildOptions, host: GameCompilerHost,
  compilerDiagnostics: readonly ts.Diagnostic[] = []): Promise<CompileResult> {
  const authoringFiles = options.authoringFileName ? [resolve(options.authoringFileName)] : host.authoringFiles;
  if (compilerDiagnostics.some(isError)) {
    return { diagnostics: [...unwrappedCallbacks(program, authoringFiles), ...compilerDiagnostics] };
  }
  const diagnostics = [...compilerDiagnostics];
  let game: Game | undefined;
  let classes: Game[] | undefined;
  let definition: Definition | undefined;
  try {
    definition = await runDefinition(program, authoringFiles, host.build);
    classes = readDeviceClasses(definition, diagnostics,
      { setupKeyHash: options.setupKeyHash, allowPause: options.package?.allowPause });
    if (!classes) game = await readGame(definition, options, diagnostics);
  } catch (error) {
    if (!(error instanceof InvalidDefinition)) throw error;
    diagnostics.push({ ...diagnostic(error.node, error.code, error.message), ...error.related.length ? {
      relatedInformation: error.related.map(node => ({ ...diagnostic(node, error.code, callerMessage), category: ts.DiagnosticCategory.Message })),
    } : {} });
    return { diagnostics };
  }
  if (diagnostics.some(isError)) return { diagnostics };
  // The whole package at once: what one class sends bounds what another reads (docs/compiler.md).
  const scopedPackage = await verifyScopedPackage(classes ?? [], { resourceLimit: options.resourceLimit });
  const verification = scopedPackage.classes.flat();
  for (const [index, scoped] of (classes ?? []).entries()) applyScopedVerification(scoped, scopedPackage.classes[index], diagnostics);
  const rootClass = classes?.find(item => item.classInfo?.name === scopedPackage.root?.deviceClass);
  if (rootClass) applyRootVerification(rootClass, scopedPackage.root, diagnostics);
  // The timeline's budget, from the declared ranges and the bounds the verifier proved (GAME1015; GAME1013 for a type
  // of which not even one fits).
  if (classes?.[0]) diagnostics.push(...timelineDiagnostics(classes[0], scopedPackage.root));
  const rootVerification = scopedPackage.root;
  // Every partial-root package is emitted for the partial-root runtime, as ABI 2 (docs/rules.md step 7). A full package
  // runs its root class on the partial-root runtime and its device classes' reactions in their histories (step 8); requests are
  // partial-root only, refused while reading the classes.
  const partial = classes?.[0]?.package?.kind === "partial";
  // A game with a full root in the default mode is built for `LocalPlay`: ABI 2 classes with global fields
  // (docs/storage.md). Only "liveCorrections" stays on Bayou histories.
  const local = partial || (classes?.[0]?.package?.kind === "full" &&
    (classes[0].package.corrections ?? "pausedCorrectionsOnly") === "pausedCorrectionsOnly");
  const unbuilt = (classes ?? []).map(item => fullRootConstruct(item, local)).find(item => item);
  if (unbuilt && !partial) {
    const message = `${unbuilt.message} A game with a full root cannot have it (docs/state.md).`;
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
  const adapters = [...shared?.adapters ?? [], ...metadata.adapters ?? []];
  diagnostics.push(...interfaceProblems(games, adapters, shared?.hostInterfaces ?? {}).map(problem =>
    problem.node ? diagnostic(problem.node, 1005, problem.message) : packageDiagnostic(problem.message)));
  const bundled = await host.bundleAdapters(adapters, games.map(game => adapterTables(game)), {
    compilerOptions: program.getCompilerOptions(), logicFiles, authoringFiles,
  });
  diagnostics.push(...bundled.diagnostics);
  // JS callbacks, each bundled with the project code it uses and checked (docs/screens.md).
  diagnostics.push(...await bundleCallbacks(games, program, authoringFiles, host.build));
  if (diagnostics.some(isError)) return { diagnostics, verification, rootVerification };
  // Without indentation, as the device adapters (adapter-core.ts `lower`): the package a device caches holds 64 KiB.
  const sources = games.map(g => (onPartial(g) ? partialGameSource(g, requests, !partial, isRootClass(g)) : runtimeGameSource(g))
    .replace(/^[ \t]+/gm, ""));
  // Whether each resident class loads on a device (docs/errors.md): in one engine after the guest classes
  // it hosts, as `bayou::Host` loads them, each with its adapter for the device's type.
  const nameOf = (g: Game) => g.classInfo?.name ?? "game";
  for (const g of host.loadLogic ? games.filter(item => !item.guest) : []) {
    const hosted = games.filter(item => item.guest?.hosts.includes(games.indexOf(g)));
    const types = bundled.adapters.filter(item => item.className === nameOf(g)).map(item => item.deviceType);
    for (const type of types.length ? types : [undefined]) {
      const loaded = [...hosted, g].map(item => [sources[games.indexOf(item)],
        bundled.adapters.find(adapter => adapter.className === nameOf(item) && adapter.deviceType === type)?.code ?? ""] as const);
      const error = host.loadLogic!(loaded, arenaBytes);
      if (!error) continue;
      const needs = /not enough memory/.test(error) ? smallestArena(bytes => !host.loadLogic!(loaded, bytes), arenaBytes) : undefined;
      const kib = (bytes: number) => `${(bytes / 1024).toFixed(1)} KiB`;
      const together = [...type ? ["its adapter"] : [], ...hosted.length ? [`its guests (${hosted.map(nameOf).join(", ")})`] : []];
      diagnostics.push(packageDiagnostic(`Class ${nameOf(g)} does not load on a device: ${needs
        ? `it needs about ${kib(needs)} of memory${together.length ? ` with ${together.join(" and ")}` : ""}, and has ${kib(arenaBytes)}` : error}`));
    }
  }
  // Without the engine, a warning for the classes likeliest not to fit: those with callbacks, and hosts with their guests.
  if (!host.loadLogic && games.some(g => g.callbacks?.length || g.guest)) {
    diagnostics.push({ ...packageDiagnostic("Not checked: whether the game's classes load and fit on a device. Build " +
      "Studio's engine (studio/scripts/build-wasm.mjs), or name it in TET_ENGINE."), category: ts.DiagnosticCategory.Warning });
  }
  if (diagnostics.some(isError)) return { diagnostics, verification, rootVerification };
  // Who advertises and who hears, from the reads; each interaction's timing (docs/rules.md).
  const neighborhood = neighborhoodPlan(games, onPartial);
  diagnostics.push(...neighborhood.warnings.map(warning => warning.node
    ? diagnostic(warning.node, neighborhoodTimingCode, warning.message, false)
    : { ...packageDiagnostic(warning.message), code: neighborhoodTimingCode, category: ts.DiagnosticCategory.Warning }));
  const runtimePackage: RuntimePackage = { name: metadata.name, revision: metadata.revision, allowPause,
    // A legacy single-object game has no scopes: its shared object is every device's, replayed whole.
    ...(!classes ? { corrections: "liveCorrections" as const }
      : shared?.corrections && shared.corrections !== "pausedCorrectionsOnly"
        ? { corrections: shared.corrections } : {}),
    requiredRoot: requiredRoot(games), ...(local ? { abi: 2 as const } : {}),
    ...(shared?.expectedHours !== undefined ? { expectedHours: shared.expectedHours } : {}),
    ...(shared?.autoMergeAfter !== undefined ? { autoMergeAfter: shared.autoMergeAfter } : {}),
    keys: shared?.keys ?? [], environment: shared?.environment ?? [],
    classes: games.map((g, i) => ({
      name: g.classInfo?.name ?? "game", root: g.classInfo?.root ?? false, ownerScoped: !!g.classInfo,
      requiredKeys: g.requiredKeys ?? [], logic: sources[i],
      ...(layouts[i].layout ? { guest: layouts[i].layout } : {}),
      ...(g.provisions?.length ? { provisions: g.provisions[0].guest } : {}),
      ...neighborhood.classes[i],
      ...responds(g, games) ? { responds: responds(g, games) } : {},
    })),
    // Publications run under a full root only (docs/full-root.md).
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
  // Setup files, against the game as built: a root would refuse a setup that does not fit it.
  const setups = classes && definition ? readSetups(definition, runtimePackage, diagnostics) : [];
  if (diagnostics.some(isError)) return { diagnostics, verification, rootVerification };
  artifacts.push(...setups.map(setup => ({ name: `setup-${setup.number}.json`, content: JSON.stringify({ ...setup, file: undefined }, null, 2) + "\n" })));
  const printout = [...games.map(g => formatLayout(g.classInfo?.name ?? "game", layoutOf(g, onPartial(g))) +
    (g.literals ?? []).map(({ name, value }) => `\n  param ${name} = ${value}, fixed at build`).join("")),
    ...budgets.printout ? [budgets.printout] : []].join("\n");
  return { diagnostics, artifacts, runtimePackage, verification, rootVerification, layouts: printout,
    names: namesTable(games, shared?.keys ?? [], shared?.shared ?? [], shared?.devices), setups };
}

/**
 * The names table's lines (docs/compiler.md): per class `class INDEX NAME`, then each of its own
 * scalar fields and monotonic fields `value INDEX CODE NAME`, by the code the root's console describes it with, for a
 * param `param INDEX CODE KIND`, where KIND says where its value comes from (`setup`, `runtime` or `random`), and for
 * a value set from a labelled setup key, or the slots of a `keyed` value of fixed names, `label INDEX CODE VALUE LABEL`. Before them the
 * shared values, `shared SLOT NAME`, and after them the counts of devices, as `artefact.all.where(charged).count()`;
 * after each class's fields its events, `event INDEX CODE NAME`.
 */
export function namesTable(games: readonly Game[], keys: readonly SetupKey[], shared: readonly { name: string }[] = [],
  devices?: DeviceValues): string {
  const lines = shared.map(({ name }, slot) => `shared ${slot} ${name}`);
  for (const [at, { of, cls, field, where }] of (devices?.counts ?? []).entries()) {
    const counted = games.find(game => game.classInfo?.code === cls + 1);
    const name = (code: number) => counted?.fields[devices!.fields[code].index]?.name ?? code;
    const narrowed = where.length ? `.where(${where.map(bound => name(bound.field)).join(",")})` : "";
    lines.push(`shared ${shared.length + at} ${counted?.classInfo?.name}.all${narrowed}.${of}(${of === "count" ? "" : name(field)})`);
  }
  const labels = (index: number, code: number, key: SetupKey | undefined) => {
    for (const { value, label } of key?.labels ?? []) lines.push(`label ${index} ${code} ${value} ${label}`);
  };
  games.forEach((game, index) => {
    lines.push(`class ${index} ${game.classInfo?.name ?? "game"}`);
    const own = (item: Field | Target) => !game.classInfo || item.ownerClass === game.classInfo.code;
    const code = (item: Field | Target, at: number) => (item.ownerClass ?? 0) * 65536 + (item.fieldCode ?? at + 1);
    game.fields.forEach((field, at) => {
      if (!own(field)) return;
      lines.push(`value ${index} ${code(field, at)} ${field.name}`);
      const init = field.initializer;
      if (field.section === "params") {
        lines.push(`param ${index} ${code(field, at)} ${field.runtime ? "runtime" : init?.kind === "bundle" ? "setup" : "random"}`);
      }
      if (init?.kind === "bundle") labels(index, code(field, at), keys.find(key => key.key === init.key));
    });
    game.targets.forEach((target, at) => {
      if (!own(target)) return;
      lines.push(`value ${index} ${code(target, at)} ${target.name}`);
      const nested = game.package?.nested?.find(item => item.name === target.name);
      for (const [value, label] of nested?.fixed?.entries() ?? []) lines.push(`label ${index} ${code(target, at)} ${value} ${label}`);
    });
    // A name is one word of at most 64 bytes; an arm's and a tick's are the start of their source.
    game.operations.forEach((item, at) => lines.push(`event ${index} ${at + 1} ${item.name.replace(/[^!-~]+/g, "_").slice(0, 64)}`));
  });
  return lines.map(line => line + "\n").join("");
}

/**
 * The mask of the class indexes whose transactions a class responds to by frames (package class flag b5), 0 for none: a
 * visit resolves a guest's transactions with its host, with no frames (docs/cards.md).
 */
function responds(game: Game, games: readonly Game[]): number {
  return game.guest ? 0 : (game.transactions ?? [])
    .filter(part => part.role === "responder" && !games[part.counterpart]?.guest)
    .reduce((mask, part) => (mask | 1 << part.counterpart) >>> 0, 0);
}

/**
 * Whether a class of a full package is the game itself, the class of the root. The root runs it on the partial-root
 * runtime (ABI 2 logic in an ABI 1 package), not in a history (docs/full-root.md).
 */
export function isRootClass(game: Game): boolean {
  return !!game.classInfo?.root;
}

/**
 * The first construct of a full package's class that the runtime does not run, if any. Since step 8 a game with a full root runs
 * timeline events, reactions and `atMost` guards: its root class on the partial-root runtime, its device classes in their
 * histories. Requests are partial-root only, refused with the other partial-root-only constructs by
 * `readDeviceClasses`. Its histories still cannot hold Max fields or entries of `keyed` and `indexed` values, recorded reads, LVar thresholds or
 * contributions inside an action, and a root class may not contribute at all: the root would join it into its own
 * LVar reads, but games with a full root publish environment values from histories, so devices would never see it.
 * In the default mode (`local`) the devices play in `LocalPlay`, whose carrier spreads environment Flags and GCounters
 * as LVars under either kind of root, so an event's threshold guards and contributions inside its action are built
 * there; `observe.global` of one and a reaction's are not, as no game with a full root runs them yet.
 */
function fullRootConstruct(game: Game, local: boolean): { node?: ts.Node; message: string } | undefined {
  const name = game.classInfo?.name ?? "game";
  const target = game.targets.find(item => item.kind === "max" || item.slots);
  if (target) return { message: `${target.kind === "max" ? "Max" : "The entries of"} "${target.name}" of the game need${target.kind === "max" ? "s" : ""} a partial root or corrections "pausedCorrectionsOnly".` };

  if (isRootClass(game)) {
    const event = game.operations.find(item => item.contribution || item.apply.some(action => action.kind === "contribute"));
    if (event) return { node: event.sourceNode, message: `Root event ${name}.${event.name} changes a value of the game.` };
    return;
  }

  for (const operation of game.operations) {
    // Neighborhood, physical and global reads are recorded under both kinds of root; LVars are the partial root's
    // (docs/full-root.md), but for an event's threshold guards and contributions in the
    // default mode.
    const uses = operation.captures?.some(capture => capture.observe?.kind === "environment") ? "observe.global"
      : local ? undefined
      : operationPredicates(game, operation).some(item => item.source === "lvar") ? "a test of a value of the game"
      : operation.apply.some(item => item.kind === "contribute") ? "a change of one inside its action" : undefined;
    if (uses) return { node: operation.sourceNode, message: `Event ${name}.${operation.name} uses ${uses}, which needs the partial-root runtime.` };
  }

  const reaction = (game.reactions ?? []).find(item => ruleArms(item).some(arm => arm.apply.some(action => action.kind === "contribute") ||
    arm.predicates.some(code => game.predicates[code - 1]?.source === "lvar")));
  if (reaction) return { node: reaction.sourceNode, message: `A reaction of class ${name} changes or tests a value of the game, which needs the partial-root runtime.` };
}

/**
 * The root a runtime package needs: a device-class package's derived or declared kind, which also makes a partial-root package
 * ABI 2 (docs/state.md). Legacy single-object games have no device classes and so no partial-root
 * runtime: they always need a full root.
 */
export function requiredRoot(games: readonly Game[]): "partial" | "full" {
  return games.every(g => g.classInfo && g.requiredRoot === "partial") ? "partial" : "full";
}

/** A legacy single-object game: the default export of `definePartitionedGame(definition)`, read as plain data. */
async function readGame(source: Definition, options: BuildOptions, diagnostics: ts.Diagnostic[]): Promise<Game> {
  const definitions = source.roots.flatMap(root => callIn(root.exports.default, "definePartitionedGame") ?? []);
  if (definitions.length !== 1) {
    const at = definitions[1] ? source.node(definitions[1]) : source.roots[0]?.file;
    if (!at) throw new Error("The project has no TypeScript game source.");
    throw new InvalidDefinition(at, "The project must default-export one statically resolved framework definePartitionedGame declaration.");
  }
  const definition = definitions[0];
  const node = (expr: Given | undefined) => source.node(expr?.at ?? definition);
  const root = properties(argOf(definition, 0), "game definition");
  assertKeys(root, ["fields", "targets", "predicates", "operations"]);

  function properties(expr: Given | undefined, label: string): Map<string, Given> {
    const entries = entriesOf(expr);
    if (!entries) throw new InvalidDefinition(node(expr), `The ${label} must be a static object with distinct keys.`);
    return entries;
  }

  function assertKeys(entries: ReadonlyMap<string, Given>, keys: readonly string[]): void {
    for (const [key, expr] of entries) {
      if (!keys.includes(key)) throw new InvalidDefinition(node(expr), `Unsupported definePartitionedGame property "${key}".`);
    }
  }

  function requireValue(expr: Given | undefined, label: string): unknown {
    const value = literalOf(expr);
    if (value === undefined) throw new InvalidDefinition(node(expr), `The ${label} must be literal data.`);
    return value;
  }

  function u32(expr: Given | undefined, label: string, min = 0): number {
    const value = requireValue(expr, label);
    if (typeof value !== "number" || !Number.isInteger(value) || value < min || value > maxU32) {
      throw new InvalidDefinition(node(expr), `The ${label} must be an unsigned 32-bit integer of at least ${min}.`);
    }
    return value;
  }

  function named(entries: Map<string, Given>, category: string): [string, Given][] {
    if (entries.size > maxTableSize) throw new InvalidDefinition(source.node(definition), `At most ${maxTableSize} ${category} can be declared.`);
    return [...entries.keys()].sort().map(name => {
      const expr = entries.get(name)!;
      if (!/^[a-zA-Z][a-zA-Z0-9_]*$/.test(name) || name.includes("__")) {
        throw new InvalidDefinition(node(expr), `Invalid identifier "${name}" in the ${category} table.`);
      }
      return [name, expr];
    });
  }

  function code(expr: Given | undefined, table: readonly { name: string }[], label: string): number {
    const value = requireValue(expr, label);
    const index = table.findIndex(entry => entry.name === value);
    if (index < 0) throw new InvalidDefinition(node(expr), `Unknown ${label}: ${String(value)}.`);
    return index + 1;
  }

  const fields = named(properties(root.get("fields"), "field table"), "fields")
    .map(([name, value]) => ({ name, value: u32(value, `initial value of ${name}`) }));
  const targets = named(properties(root.get("targets"), "target table"), "targets").map(([name, expr]): Target => {
    const kind = requireValue(expr, "target kind");
    if (kind !== "flag" && kind !== "counter") throw new InvalidDefinition(node(expr), "definePartitionedGame targets are flags and counters.");
    return { name, kind };
  });
  const predicates = named(properties(root.get("predicates"), "predicate table"), "predicates").map(([name, expr]): Predicate => {
    const fieldsOfPredicate = properties(expr, "predicate");
    assertKeys(fieldsOfPredicate, ["source", "name", "atLeast"]);
    const source = requireValue(fieldsOfPredicate.get("source"), "predicate source");
    if (source !== "field" && source !== "target") throw new InvalidDefinition(node(expr), "Predicate source must be a field or target.");
    const sourceCode = code(fieldsOfPredicate.get("name"), source === "field" ? fields : targets, source);
    const value = u32(fieldsOfPredicate.get("atLeast"), "predicate threshold", source === "target" ? 1 : 0);
    if (source === "target" && targets[sourceCode - 1].kind === "flag" && value !== 1) {
      throw new InvalidDefinition(node(expr), "A flag threshold must be 1.");
    }
    return { name, source, code: sourceCode, value };
  });
  const operations: Operation[] = [];

  function actions(expr: Given | undefined, label: string): Action[] {
    if (!expr) return [];
    const array = itemsOf(expr);
    if (!array || array.length > maxActions) {
      throw new InvalidDefinition(node(expr), `The ${label} must be an array of at most ${maxActions} literal actions.`);
    }
    return array.map(element => {
      const action = properties(element, "field update");
      assertKeys(action, ["field", "kind", "value"]);
      const field = code(action.get("field"), fields, "field");
      const kind = requireValue(action.get("kind"), "update kind");
      if (kind !== "add" && kind !== "subtract") throw new InvalidDefinition(node(element), "Unsupported field update.");
      return { code: field, kind, value: u32(action.get("value"), "update amount") };
    });
  }

  for (const [name, expr] of named(properties(root.get("operations"), "operation table"), "operations")) {
    const fieldsOfOperation = properties(expr, "operation");
    assertKeys(fieldsOfOperation, ["predicate", "apply", "reconcile", "contribution", "requiresStable", "verification"]);
    const predicateName = fieldsOfOperation.get("predicate");
    const predicate = predicateName ? code(predicateName, predicates, "predicate") : 0;
    const guard = predicates[predicate - 1];
    const apply = actions(fieldsOfOperation.get("apply"), "apply list");
    const reconcile = actions(fieldsOfOperation.get("reconcile"), "reconcile list");
    const requiredNode = fieldsOfOperation.get("requiresStable");
    const required = requiredNode ? requireValue(requiredNode, "stability requirement") : false;
    if (typeof required !== "boolean") throw new InvalidDefinition(node(requiredNode ?? expr), "requiresStable must be boolean.");

    const contributionNode = fieldsOfOperation.get("contribution");
    let contribution: Contribution | undefined;
    if (contributionNode) {
      const data = properties(contributionNode, "permanent contribution");
      assertKeys(data, ["target", "value"]);
      const target = code(data.get("target"), targets, "target");
      const value = u32(data.get("value"), "contribution amount", 1);
      if (targets[target - 1].kind === "flag" && value !== 1) {
        throw new InvalidDefinition(node(contributionNode), "A flag contribution must be 1.");
      }
      contribution = { code: target, value };
    }

    const stableByConstruction = contribution !== undefined && guard?.source !== "field" && !apply.length && !reconcile.length;
    if ((required || contribution) && !stableByConstruction) {
      const path = guard ? `${name} -> ${guard.name}` : name;
      diagnostics.push(diagnostic(node(expr), 1001,
        `${path}: No permanent contribution is established by this operation's guard and updates.`));
    }
    if (!required && !contribution && guard?.source === "field") {
      diagnostics.push(diagnostic(node(expr), 1001,
        `${name} -> ${guard.name}: A concurrent operation may invalidate this mutable field predicate before replay.`,
        false));
    }
    if (!contribution && guard?.source === "target") {
      diagnostics.push(diagnostic(node(predicateName ?? expr), 1003,
        `${name}: A ledger guard requires a permanent contribution in a definePartitionedGame game.`));
    }

    const verification = fieldsOfOperation.get("verification");
    if (verification) {
      const raw = literalOf(verification);
      const queries = raw === undefined ? [undefined] : Array.isArray(raw) ? raw : [raw];
      for (const query of queries) {
        const result = await verifyDefinedGame(query, options.resourceLimit);
        if (result.status === "disproven") {
          diagnostics.push(diagnostic(node(verification), 1002,
            `${name}: The property is false in the supplied model. Counterexample: ${JSON.stringify(result.counterexample)}`,
            required || contribution !== undefined));
        } else if (result.status === "unknown") {
          diagnostics.push(diagnostic(node(verification), 1003, `${name}: The property could not be established in the supplied model. ${result.reason}`,
            required || contribution !== undefined));
        }
      }
    }
    operations.push({ name, predicate, apply, reconcile, contribution });
  }
  return { fields, targets, predicates, operations };
}

async function verifyDefinedGame(value: unknown, resourceLimit?: number): Promise<VerificationResult> {
  if (value === undefined || !value || typeof value !== "object" || Array.isArray(value)) {
    return { status: "unknown", reason: "A definePartitionedGame proof must be literal model data." };
  }
  const query = value as unknown as VerificationQuery;
  if (!query.model?.fields || typeof query.model.fields !== "object" || Array.isArray(query.model.fields)) {
    return { status: "unknown", reason: "A definePartitionedGame proof must declare the bounded fields in its model." };
  }
  const domain: Expr[] = [];
  for (const [name, sort] of Object.entries(query.model.fields)) {
    if (sort !== "int") continue;
    const field = { kind: "field", name } as const;
    domain.push({ kind: "ge", left: field, right: { kind: "int", value: 0 } });
    domain.push({ kind: "le", left: field, right: { kind: "int", value: maxU32 } });
  }
  if (query.model.invariant) domain.push(query.model.invariant);
  return verify({ ...query, model: { ...query.model, invariant: { kind: "and", operands: domain } } }, { resourceLimit });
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
 * Every global value of a class and every environment value, by code, with its width (docs/storage.md): the
 * layout of publication frames' blocks (docs/radio.md): a class's own global fields and monotonic globals,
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
