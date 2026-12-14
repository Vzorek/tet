import { fieldWidth, formatLayout, layoutOf, targetWidth } from "./layout.js";
import ts from "typescript";
import type { Expr, VerificationQuery, VerificationResult } from "../verification/model.js";
import { verify } from "../verification/verifier.js";
import { capacityProblems, encodeRuntimePackage, maxPackageSize, type DeviceTypeSettings, type RuntimePackage } from "./runtime-package.js";
import { formatSizes, packageSizes, type PackageSizes } from "./package-size.js";
import { adapterTables, checkNames, type AdapterBundleOptions, type AdapterEntry, type AdapterTables, type BundledAdapter } from "./adapter-core.js";
import { resolve } from "./virtual-path.js";
import type { SetupKeyHash } from "./setup-keys.js";
import { partialGameSource } from "./runtime-game.js";
import { bundleCallbacks, unwrappedCallbacks } from "./callbacks.js";
import { readDeviceClasses } from "./device-class.js";
import { settleArmWarnings } from "./unreachable-arms.js";
import { readSetups, type BuiltSetup } from "./setup-file.js";
import { argOf, callerMessage, callIn, entriesOf, itemsOf, literalOf, runDefinition, type Bundler, type Definition, type Expr as Given } from "./definition.js";
import { arenaBytes, deviceLimitProblems, deviceLimits, tableBudgets } from "./device-limits.js";
import { cardLayout, provisionProblems } from "./card-layout.js";
import { neighborhoodPlan, neighborhoodTimingCode } from "./neighborhood.js";
import { tickCostCode, tickCostWarnings } from "./tick-cost.js";
import { lateAloneCode, lateAloneWarnings } from "./late-alone.js";
import { interfaceProblems } from "./device-types.js";
import { timelineDiagnostics } from "./timeline-budget.js";
import { applyIgnores } from "./game-diagnostics.js";
import { reachabilityFindings, unlinkedClasses, type Finding } from "./reachability.js";
import { ruleLifetimeDiagnostics } from "./rule-lifetime.js";
import { flowSummary, invariantProblems, invariantRulesCode } from "./invariant-checks.js";
import { verifyScopedPackage, applyScopedVerification, applyRootVerification, type ScopedOperationVerification, type ScopedRootVerification } from "./scoped-verification.js";
import { InvalidDefinition, InvalidDefinitions, maxRefusals, operationPredicates, ruleArms, type GameModel as Game, type Target, type Predicate, type Action, type Contribution, type Operation, type Field, type SetupKey, type DeviceTypeBudget, type DistanceThreshold, type DeviceValues, type Late, type RootTimelineEvent } from "./game-model.js";

const maxU32 = 0xffff_ffff;
const maxTableSize = 32;
const maxActions = 8;

export interface BuildOptions {
  resourceLimit?: number;
  authoringFileName?: string;
  package?: {
    name: string;
    revision: number;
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
   * Loads classes, each its logic, its adapter ("" for none) and the setup names it renders with (`checkNames`), into one
   * of the devices' engines with `arenaBytes` of memory, as a device does its guests and then its own, and renders each
   * once from its initial state, on a board of
   * `deviceType`'s render API, every type's for none; the error, or "", a render's beginning with `render: `
   * (simulator/bindings.cpp `loadLogic`). Without it, the build cannot tell whether a class fits.
   */
  loadLogic?: (classes: readonly (readonly [logic: string, adapter: string, names: string])[], arenaBytes: number,
    deviceType?: string) => string;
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
  /** The warnings and information that `tet-ignore` comments quieted (docs/errors.md#ignoring-a-warning). */
  ignored?: readonly ts.Diagnostic[];
  /** Each class's JS, the adapters, `invariants.js` when there are invariants, `package.bin`, then each setup's `setup-<number>.json`; none on errors. */
  artifacts?: readonly GameArtifact[];
  runtimePackage?: RuntimePackage;
  verification?: readonly ScopedOperationVerification[];
  /** The root class's `once` timeline events and field reports, when the package has a root class. */
  rootVerification?: ScopedRootVerification;
  /** The printout of each class's state layout (docs/storage.md). */
  layouts?: string;
  /** The flow of each class's numbers, and the totals each transaction keeps, for the build printout (docs/compiler.md). */
  flow?: string;
  /**
   * The names table's lines after its header (docs/compiler.md): for the admin's live view only,
   * never in the package. The filesystem build writes it as `names.txt` with the package's SHA-256 first.
   */
  names?: string;
  /** The setups of the project's setup files (setup-file.ts), each also an artifact `setup-<number>.json`. */
  setups?: readonly BuiltSetup[];
  /** What takes the package's bytes, once it is encoded: also when it is too big (docs/compiler.md#package-size). */
  sizes?: PackageSizes;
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

function findingDiagnostic({ node, code, category, message }: Finding): ts.Diagnostic {
  return node ? { ...diagnostic(node, code, message), category } : { ...packageDiagnostic(message), code, category };
}

function isError(diagnostic: ts.Diagnostic): boolean { return diagnostic.category === ts.DiagnosticCategory.Error; }

/**
 * Compiles a type-checked game program into a runtime package in memory: runs its definition, then builds each class's
 * JS, its adapters and `package.bin` from what the definition built (docs/compiler.md). Uses no Node API, so the
 * filesystem build and Studio share it.
 */
export async function compileGame(program: ts.Program, options: BuildOptions, host: GameCompilerHost,
  compilerDiagnostics: readonly ts.Diagnostic[] = []): Promise<CompileResult> {
  const read: Game[] = [];
  const result = await compileProgram(program, options, host, compilerDiagnostics, read);
  const located = result.diagnostics.map(item => placed(item, read));
  // `tet-ignore` comments quiet warnings (docs/errors.md#ignoring-a-warning); an unused one is told only of a whole build.
  const { diagnostics, ignored } = applyIgnores(program, located, !located.some(isError));
  return { ...result, diagnostics, ...ignored.length ? { ignored } : {} };
}

/**
 * A diagnostic of the build that has no place in the source, placed: at the declaration of the class its message
 * names (`Class player ...`, `class "player"`), else at `definePackage`. So that every message of the build points at
 * the author's code, also those of the checks that run on the package as a whole (capacity, engine, 64 KiB).
 */
function placed(diagnostic: ts.Diagnostic, classes: readonly Game[]): ts.Diagnostic {
  if (diagnostic.file || diagnostic.source !== "GAME" || !classes.length) return diagnostic;
  const text = ts.flattenDiagnosticMessageText(diagnostic.messageText, "\n");
  const named = [...text.matchAll(/\b[Cc]lass "?([A-Za-z][A-Za-z0-9_]*)/g)].map(match => match[1]);
  const node = named.map(name => classes.find(item => item.classInfo?.name === name)?.node).find(item => item)
    ?? classes[0].package?.node;
  return node ? { ...diagnostic, file: node.getSourceFile(), start: node.getStart(), length: node.getWidth() } : diagnostic;
}

async function compileProgram(program: ts.Program, options: BuildOptions, host: GameCompilerHost,
  compilerDiagnostics: readonly ts.Diagnostic[], read: Game[]): Promise<CompileResult> {
  const authoringFiles = options.authoringFileName ? [resolve(options.authoringFileName)] : host.authoringFiles;
  if (compilerDiagnostics.some(isError)) {
    return { diagnostics: [...unwrappedCallbacks(program, authoringFiles), ...compilerDiagnostics] };
  }
  const diagnostics = [...compilerDiagnostics];
  let classes: Game[] | undefined;
  let definition: Definition | undefined;
  try {
    definition = await runDefinition(program, authoringFiles, host.build);
    classes = readDeviceClasses(definition, diagnostics,
      { setupKeyHash: options.setupKeyHash });
    await settleArmWarnings(diagnostics);
    if (!classes) {
      const at = definition.roots[0]?.file;
      if (!at) throw new Error("The project has no TypeScript game source.");
      throw new InvalidDefinition(at, "The project must default-export a definePackage declaration of its device classes.");
    }
  } catch (error) {
    if (!(error instanceof InvalidDefinition)) throw error;
    // Every refusal of the stage that refused (docs/errors.md).
    for (const refusal of error instanceof InvalidDefinitions ? error.all : [error]) {
      const related = [...refusal.notes, ...refusal.related.map(node => ({ node, message: callerMessage }))];
      diagnostics.push({ ...diagnostic(refusal.node, refusal.code, refusal.message), ...related.length ? {
        relatedInformation: related.map(({ node, message }) => ({ ...diagnostic(node, refusal.code, message), category: ts.DiagnosticCategory.Message })),
      } : {} });
    }
    if (error instanceof InvalidDefinitions && error.capped) {
      diagnostics.push({ ...packageDiagnostic(`The build stopped after ${maxRefusals} errors.`), code: 1003,
        category: ts.DiagnosticCategory.Message });
    }
    return { diagnostics };
  }
  read.push(...classes ?? []);
  if (diagnostics.some(isError)) return { diagnostics };
  // The whole package at once: what one class sends bounds what another reads (docs/compiler.md).
  const scopedPackage = await verifyScopedPackage(classes ?? [], { resourceLimit: options.resourceLimit });
  const verification = scopedPackage.classes.flat();
  for (const [index, scoped] of (classes ?? []).entries()) applyScopedVerification(scoped, scopedPackage.classes[index], diagnostics);
  // Rules that a bounds-only guard on a counter that only grows stops after so many firings (GAME1031).
  for (const scoped of classes ?? []) diagnostics.push(...ruleLifetimeDiagnostics(scoped));
  const rootClass = classes?.find(item => item.classInfo?.name === scopedPackage.root?.deviceClass);
  if (rootClass) applyRootVerification(rootClass, scopedPackage.root, diagnostics);
  // The timeline's budget, from the declared ranges and the bounds the verifier proved (GAME1015; GAME1013 for a type
  // of which not even one fits).
  if (classes?.[0]) diagnostics.push(...timelineDiagnostics(classes[0], scopedPackage.root, rootClass));
  const rootVerification = scopedPackage.root;
  // Every package is built for the partial-root runtime, of the format version: with a full root, its devices play in `LocalPlay`
  // with global fields (docs/storage.md). Requests are partial-root only, refused while reading the classes.
  const partial = classes[0]?.package?.kind === "partial";
  const unbuilt = classes.map(fullRootConstruct).find(item => item);
  if (unbuilt && !partial) {
    const message = `${unbuilt.message} A game with a full root cannot have it (docs/state.md).`;
    diagnostics.push(unbuilt.node ? diagnostic(unbuilt.node, 1003, message) : packageDiagnostic(message));
  }

  // What is measured needs only the classes as read, not what was proved: past an error of the proofs, the limits,
  // adapters and callbacks are checked all the same, and the build stops after them (docs/errors.md).
  const games = classes;
  // Capacity errors share GAME1005 with the package index limits.
  const layouts = games.map(cardLayout);
  const requests = games.flatMap(g => g.requests ?? []);
  const limits = [...games.flatMap(g => deviceLimitProblems(g, requests)),
    ...layouts.flatMap(layout => layout.problems), ...provisionProblems(games)];
  diagnostics.push(...limits.map(problem =>
    problem.node ? diagnostic(problem.node, 1005, problem.message) : packageDiagnostic(problem.message)));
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
  const sources = games.map(g => partialGameSource(g, requests, !partial, isRootClass(g)).replace(/^[ \t]+/gm, ""));
  // Whether each resident class loads on a device (docs/errors.md): in one engine after the guest classes
  // it hosts, as `bayou::Host` loads them, each with its adapter for the device's type; and renders once there.
  const nameOf = (g: Game) => g.classInfo?.name ?? "game";
  for (const g of host.loadLogic ? games.filter(item => !item.guest) : []) {
    const hosted = games.filter(item => item.guest?.hosts.includes(games.indexOf(g)));
    const types = bundled.adapters.filter(item => item.className === nameOf(g)).map(item => item.deviceType);
    for (const type of types.length ? types : [undefined]) {
      const loaded = [...hosted, g].map(item => {
        const adapter = bundled.adapters.find(other => other.className === nameOf(item) && other.deviceType === type)?.code ?? "";
        return [sources[games.indexOf(item)], adapter, checkNames(adapter, shared?.keys ?? [])] as const;
      });
      const error = host.loadLogic!(loaded, arenaBytes, type);
      if (!error) continue;
      const rendering = error.startsWith("render: ");
      const needs = /not enough memory|out of memory/.test(error)
        ? smallestArena(bytes => !host.loadLogic!(loaded, bytes, type), arenaBytes) : undefined;
      const kib = (bytes: number) => `${(bytes / 1024).toFixed(1)} KiB`;
      const together = [...type ? ["its adapter"] : [], ...hosted.length ? [`its guests (${hosted.map(nameOf).join(", ")})`] : []];
      const fails = rendering ? `does not render on a device${type ? ` of type ${type}` : ""}` : "does not load on a device";
      diagnostics.push(packageDiagnostic(`Class ${nameOf(g)} ${fails}: ${needs
        ? `it needs about ${kib(needs)} of memory${together.length ? ` with ${together.join(" and ")}` : ""}, and has ${kib(arenaBytes)}`
        : rendering ? error.slice("render: ".length) : error}`));
    }
  }
  // Without the engine, a warning: any class may not fit, its rules alone (docs/errors.md#limits).
  if (!host.loadLogic) {
    diagnostics.push({ ...packageDiagnostic("Not checked: whether the game's classes load and fit on a device. Build " +
      "Studio's engine (studio/scripts/build-wasm.mjs), or name it in TET_ENGINE."), category: ts.DiagnosticCategory.Warning });
  }
  if (diagnostics.some(isError)) return { diagnostics, verification, rootVerification };
  // Who advertises and who hears, from the reads; each interaction's timing (docs/rules.md).
  const neighborhood = neighborhoodPlan(games);
  diagnostics.push(...neighborhood.warnings.map(warning => warning.node
    ? diagnostic(warning.node, neighborhoodTimingCode, warning.message, false)
    : { ...packageDiagnostic(warning.message), code: neighborhoodTimingCode, category: ts.DiagnosticCategory.Warning }));
  // Ticks under a second apart, and what their firings cost (docs/storage.md).
  diagnostics.push(...tickCostWarnings(games, shared?.expectedHours ?? 8).map(warning => warning.node
    ? diagnostic(warning.node, tickCostCode, warning.message, false)
    : { ...packageDiagnostic(warning.message), code: tickCostCode, category: ts.DiagnosticCategory.Warning }));
  // A late entry placed only if nothing in between involved another, where the class's own events always do.
  diagnostics.push(...lateAloneWarnings(games, shared?.latePause, shared?.timelineEvents ?? []).map(warning => warning.node
    ? diagnostic(warning.node, lateAloneCode, warning.message, false)
    : { ...packageDiagnostic(warning.message), code: lateAloneCode, category: ts.DiagnosticCategory.Warning }));
  // What can never happen, and fields nothing reads or changes (docs/errors.md#game1030).
  diagnostics.push(...reachabilityFindings(games, bundled.adapters, shared?.invariants).map(findingDiagnostic));
  const runtimePackage: RuntimePackage = { name: metadata.name, revision: metadata.revision,
    ...(shared?.corrections && shared.corrections !== "pausedCorrectionsOnly" ? { corrections: shared.corrections } : {}),
    ...(shared?.latePause ? { latePause: shared.latePause } : {}),
    ...lateEvents(shared?.timelineEvents ?? []),
    requiredRoot: requiredRoot(games),
    ...(shared?.expectedHours !== undefined ? { expectedHours: shared.expectedHours } : {}),
    ...(shared?.autoMergeAfter !== undefined ? { autoMergeAfter: shared.autoMergeAfter } : {}),
    ...(shared?.schedule?.length ? { schedule: shared.schedule } : {}),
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
    ...(shared?.invariants ? { invariants: shared.invariants } : {}),
  };
  const budgets = tableBudgets(runtimePackage);
  const capacity = [...capacityProblems(runtimePackage), ...budgets.problems];
  if (capacity.length) {
    diagnostics.push(...capacity.map(packageDiagnostic));
    return { diagnostics, verification, rootVerification };
  }
  let bytes: Uint8Array;
  try {
    bytes = encodeRuntimePackage(runtimePackage, Infinity);
  } catch (error) {
    diagnostics.push(packageDiagnostic(error instanceof Error ? error.message : String(error)));
    return { diagnostics, verification, rootVerification };
  }
  // Past what a device caches, the error says what takes the bytes, at the package's declaration (docs/compiler.md#package-size).
  const sizes = packageSizes(runtimePackage, bytes.length);
  if (bytes.length > maxPackageSize) {
    const at = definition?.roots[0]?.statement;
    const message = `The package is ${bytes.length} bytes, past the ${maxPackageSize} (64 KiB) a device caches:\n${formatSizes(sizes).split("\n").slice(1).join("\n")}`;
    diagnostics.push(at ? diagnostic(at, 1005, message) : packageDiagnostic(message));
    return { diagnostics, verification, rootVerification, sizes };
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
  const setups = definition ? readSetups(definition, runtimePackage, diagnostics) : [];
  // The declared invariants against the rules and the setups (docs/rules.md#invariants).
  for (const problem of await invariantProblems(games, setups, options.resourceLimit)) {
    diagnostics.push({ ...diagnostic(problem.node ?? problem.declaration, invariantRulesCode, problem.message, !!problem.malformed),
      ...problem.node ? { relatedInformation: [{ ...diagnostic(problem.declaration, invariantRulesCode, "The invariant."),
        category: ts.DiagnosticCategory.Message }] } : {} });
  }
  if (diagnostics.some(isError)) return { diagnostics, verification, rootVerification };
  if (definition) diagnostics.push(...unlinkedClasses(definition, runtimePackage).map(findingDiagnostic));
  artifacts.push(...setups.map(setup => ({ name: `setup-${setup.number}.json`, content: JSON.stringify({ ...setup, file: undefined }, null, 2) + "\n" })));
  const printout = [...games.map(g => formatLayout(g.classInfo?.name ?? "game", layoutOf(g)) +
    (g.literals ?? []).map(({ name, value }) => `\n  param ${name} = ${value}, fixed at build`).join("")),
    ...budgets.printout ? [budgets.printout] : []].join("\n");
  const flow = await flowSummary(games, options.resourceLimit);
  return { diagnostics, artifacts, runtimePackage, verification, rootVerification, layouts: printout, sizes, ...flow ? { flow } : {},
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
      // An entry's field is the target `<value>.<field>`; the package lists its entries under the value's name.
      const nested = target.slots ? game.package?.nested?.find(item => item.name === target.name.slice(0, target.name.indexOf("."))) : undefined;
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

/** Whether a class of a full package is the game itself, the class of the root (docs/full-root.md). */
export function isRootClass(game: Game): boolean {
  return !!game.classInfo?.root;
}

/**
 * The first construct of a full package's class that the runtime does not run, if any. The devices play in `LocalPlay`,
 * whose carrier spreads environment Flags and GCounters as LVars under either kind of root. Under a full root the class
 * reader keeps a Max and a value the root class changes as shared values
 * (`lvarUnderFull` in device-class.ts, docs/state.md#how-a-value-is-kept), so these checks only guard that. A root class
 * may not contribute at all: the root would join it into its own LVar reads, which no device sees. `observe.global`
 * makes a value shared; a reaction's changes or tests of an LVar are not built, as no game with a full root runs them.
 */
function fullRootConstruct(game: Game): { node?: ts.Node; message: string } | undefined {
  const name = game.classInfo?.name ?? "game";
  const target = game.targets.find(item => item.kind === "max");
  if (target) return { node: game.node, message: `Max "${target.name}" of the game would be an LVar, which the devices of a full root do not carry.` };

  if (isRootClass(game)) {
    const event = game.operations.find(item => item.contribution || item.apply.some(action => action.kind === "contribute"));
    if (event) return { node: event.sourceNode, message: `Root event ${name}.${event.name} changes a value of the game.` };
    return;
  }

  const observing = game.operations.find(operation => operation.captures?.some(capture => capture.observe?.kind === "environment"));
  if (observing) return { node: observing.sourceNode, message: `Event ${name}.${observing.name} uses observe.global, which needs the partial-root runtime.` };

  const reaction = (game.reactions ?? []).find(item => ruleArms(item).some(arm => arm.apply.some(action => action.kind === "contribute") ||
    arm.predicates.some(code => game.predicates[code - 1]?.source === "lvar")));
  if (reaction) return { node: reaction.sourceNode, message: `A reaction of class ${name} changes or tests a value of the game, which needs the partial-root runtime.` };
}

/** The root a runtime package needs: the device-class package's derived or declared kind (docs/state.md). */
export function requiredRoot(games: readonly Game[]): "partial" | "full" {
  return games.every(g => g.requiredRoot === "partial") ? "partial" : "full";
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

/** The timeline event types a device places at their time when it hears them late (docs/sessions.md#late-entries). */
function lateEvents(events: readonly RootTimelineEvent[]): { lateEvents?: { type: number; late: Late }[] } {
  const late = events.filter(item => item.late && item.late !== "now").map(item => ({ type: item.code, late: item.late! }));
  return late.length ? { lateEvents: late } : {};
}
