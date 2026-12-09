import { dirname, resolve } from "./virtual-path.js";
import ts from "typescript";
import { callOf, refOf, type Call, type Ref, type Trace } from "./authoring.js";
import {
  argOf, argsOf, callIn, entriesOf, itemsOf, literalOf, locAt, ownerOf, type Definition, type Expr,
} from "./definition.js";
import {
  InvalidDefinition, containerActions, type Action, type AdapterDeclaration, type Capture, type Container, type DeviceTypeBudget, type EnvironmentInitializer, type FieldScope,
  type Initializer, type GameModel, type NeighborCondition, type NeighborhoodDeclaration, type ObservationKind, type Operand,
  type Operation, type PackageMetadata, type PhysicalField, type Predicate, type TransactionRole,
  type RemoteReconciliation, type RootTimelineEvent, type SetupKey, type Target,
} from "./game-model.js";
import { deviceLimits } from "./device-limits.js";
import { frameProblems, partialFrames } from "./partial-frames.js";
import { maxId } from "./layout.js";
import { compareUtf8, stableSetupKey, utf8Length, type SetupKeyHash } from "./setup-keys.js";
import { invariantBundle, invariantCode } from "./invariants.js";

const maxEntries = 32;
const maxElements = 64;
// Games with a full root only: the owner link's bound on one operation's recorded words, set when its datagram held
// 184 bytes (9 of link envelope and 48 of worst-case codec overhead left 25 u32 words with the opcode). The runtime's
// 8-word slot (`deviceLimits.payloadWords`) is lower still. In a game with a partial root, the limit is the one-frame size
// check (GAME1013).
const maxU32 = 0xffff_ffff;
/** A KeyedCounter has one slot per value of its setup key's range. */
const maxKeyedSlots = 16;
/** Request or timeline event data: no element fits a frame past one byte each. */
const maxDataElements = partialFrames.datagramBytes;
/** Shortest schedule delay: a self-scheduling event submits at most one event per second of game time. */
export const minScheduleDelay = 1000;
/** Game-wide neighborhood timing without `definePackage({ neighborhood })`: the state carrier's former constants. */
export const defaultAdvertiseEvery = 5000;
export const defaultLeaveAfter = 20_000;
/** Shortest advertisement period: a resident's airtime allows about four frames a second in all. */
export const minAdvertiseEvery = 1000;
/** Shortest tick period, as for a self-scheduling event: at most one firing a second per tick. */
export const minTickPeriod = minScheduleDelay;
/** The default and longest span of one merged run of a tick. */
export const defaultMaxMerge = 10_000;
// A package stores key names, labels and device type names as str8.
const maxShortString = 255;
/** The most legs and data words of one transaction; their escrow is a fixed record in RAM. */
export const maxTransactionLegs = 4;
export const maxTransactionData = 4;
/** `giveUpAfter`: its default, and its bounds. */
export const defaultGiveUpAfter = 20_000;
const minGiveUpAfter = 1000;
const maxGiveUpAfter = 3_600_000;
/** Framework calls that are predicates, where an event takes its guard. */
const guardKinds = ["elapsed", "due", "ReadableU32Field.atLeast", "ReadableU32Field.atMost", "ReadableU32Field.is",
  "ReadableU32Field.isNot", "ObservedValue.atLeast",
  "ContainerField.has", "ElementValue.is", "ElementValue.isNot", "ElementValue.inBits", "ElementValue.notInBits",
  "DeviceField.is", "DeviceField.isNot", "DeviceField.present", "DeviceField.absent",
  "LvarThreshold.atLeast", "present", "absent", "Stale.heardWithin"];
/** A container test by the predicate it calls (tet/docs/state-layout.md#containers). */
const containerTests: Record<string, Predicate["test"]> = { "ContainerField.has": "has", "ReadableU32Field.atLeast": "atLeast",
  "ReadableU32Field.atMost": "atMost", "DeviceField.is": "is", "DeviceField.isNot": "isNot",
  "ElementValue.is": "is", "ElementValue.isNot": "isNot", "ElementValue.inBits": "inBits", "ElementValue.notInBits": "notInBits" };
/** A binding's `range`, by its code in the package (`partial::Distance`). */
const ranges = ["touch", "near", "far"] as const;

export interface DeviceClassOptions {
  /** Replaces FNV-1a for setup keys; only tests use this, to force collisions. */
  setupKeyHash?: SetupKeyHash;
  /** The build option `--allow-pause`, which a game with a partial root cannot have. */
  allowPause?: boolean;
}

/** Warning: a partial-root package declares a merge action that differs from its event action and so never runs. */
/** Information: which kind (partial or full) the build derived for a package without `root`, and why. */
export const derivedRootCode = 1010;
/** Error: a construct that a game with a partial root cannot have, or a read or write of another class's fields. */
export const scopeRuleCode = 1011;
/** Error: an event, request, timeline event or beacon that may not fit one radio frame. */
export const frameSizeCode = 1013;

/**
 * Error: a construct its game's `remoteReconciliation` does not allow, such as a merge action writing a local field
 * while local effects are final (tet/docs/neighborhood-interactions.md#remote-reconciliation).
 */
export const reconciliationCode = 1016;
/** Error: an onLeave event reads a field of the neighbor that left; it sees only its id (tet/docs/guests.md). */
export const leaveReadCode = 1018;
const reconciliations: readonly RemoteReconciliation[] = ["never", "always"];

/** A construct the derivation weighs, with what to call it in a diagnostic. */
/**
 * `local`: a construct `LocalPlay` runs, so a game with a full root has it too in the default mode, where its devices
 * play in `LocalPlay` (tet/docs/neighborhood-interactions.md#both-kinds-of-root); only `"always"` refuses it.
 */
type Construct = { node: ts.Node; what: string; why?: string; local?: boolean };
/** Where a diagnostic points: a value of the definition, a call, or a source node. */
type Where = Expr | Call | ts.Node | undefined;

/**
 * The device classes a definition built (tet/docs/game-build.md#running-the-definition), as game models; undefined when
 * no root file default-exports a package or device classes.
 */
export function readDeviceClasses(
  definition: Definition, diagnostics: ts.Diagnostic[], readOptions: DeviceClassOptions = {},
): GameModel[] | undefined {
  const isClass = (value: unknown) => !!callIn(value, "DeviceClass");
  const exportsClasses = (value: unknown) =>
    !!callIn(value, "definePackage") || (Array.isArray(value) ? value : [value]).some(isClass);
  const definitions = definition.roots.filter(root => "default" in root.exports && exportsClasses(root.exports.default));
  if (!definitions.length) return;
  if (definitions.length !== 1) {
    throw new InvalidDefinition(definitions[1].statement ?? definitions[1].file, "A game package must have one default export of its device classes.");
  }
  const exported = definitions[0];
  const exportNode: ts.Node = exported.statement ?? exported.file;
  const exportedValue: Expr = { value: exported.exports.default, at: { start: exported.statement?.expression ?? exported.file, path: [] } };
  const wrapper = callIn(exportedValue.value, "definePackage");

  function nodeOf(where: Where): ts.Node {
    if (!where) return exportNode;
    if ("site" in where) return definition.node(where);
    if ("at" in where) return definition.node(where.at);
    return where;
  }

  function exportedClasses(): Expr[] {
    const input = wrapper ? entriesOf(argOf(wrapper, 0))?.get("classes") : exportedValue;
    if (!input) fail(wrapper, "A package requires a static classes array.");
    if (wrapper && !Array.isArray(input.value)) fail(input, "A package requires a static classes array.");
    return itemsOf(input) ?? [input];
  }

  // Constructs a game with a partial root cannot have (the scope rule), and constructs only a game with a partial root has. Without a declared root
  // the first decide the package's kind; see tet/docs/partial-root-games.md#scope-rule.
  const fullOnly: Construct[] = [];
  const partialOnly: Construct[] = [];
  let declaredRoot: "partial" | "full" | undefined;
  let allowPause: boolean | undefined;
  let pausedEvents: "discard" | undefined;
  let reconciliation: RemoteReconciliation | undefined;
  let reconciliationNode: Expr | undefined;
  let adaptersNode: Expr | undefined;
  let neighborhoodNode: Expr | undefined;
  let deviceTypesNode: Expr | undefined;
  let expectedHours: number | undefined;
  let invariantsNode: Expr | undefined;
  for (const problem of definition.trace.problems) {
    fail({ value: undefined, at: locAt(problem.site, problem.arg < 0 ? [] : [{ arg: problem.arg }]) }, problem.message);
  }
  if (wrapper) {
    if (wrapper.args.length !== 1) fail(wrapper, "definePackage requires one static object.");
    const options = properties(argOf(wrapper, 0),
      ["root", "allowPause", "pausedEvents", "remoteReconciliation", "classes", "adapters", "neighborhood", "deviceTypes",
        "expectedHours", "invariants"], "package");
    invariantsNode = options.get("invariants");
    neighborhoodNode = options.get("neighborhood");
    deviceTypesNode = options.get("deviceTypes");
    const root = options.get("root");
    const value = root ? literalOf(root) : "partial";
    if (value !== "partial" && value !== "full") fail(root ?? wrapper, "Package root must be partial or full.");
    if (root) declaredRoot = value;
    const pausable = options.get("allowPause");
    const allowed = pausable && literalOf(pausable);
    if (pausable && typeof allowed !== "boolean") fail(pausable, "Package allowPause must be true or false.");
    allowPause = allowed as boolean | undefined;
    const paused = options.get("pausedEvents");
    const policy = paused && literalOf(paused);
    if (paused && policy !== "discard") fail(paused, "Package pausedEvents must be discard.");
    pausedEvents = policy as "discard" | undefined;
    reconciliationNode = options.get("remoteReconciliation");
    const remote = reconciliationNode && literalOf(reconciliationNode);
    if (reconciliationNode && !reconciliations.includes(remote as RemoteReconciliation)) {
      fail(reconciliationNode, 'Package remoteReconciliation must be "never" or "always".');
    }
    reconciliation = remote as RemoteReconciliation | undefined;
    const hoursNode = options.get("expectedHours");
    const hours = hoursNode && literalOf(hoursNode);
    if (hoursNode && !(Number.isInteger(hours) && (hours as number) >= 1 && (hours as number) <= 255)) {
      fail(hoursNode, "Package expectedHours must be a whole number of hours from 1 to 255.");
    }
    expectedHours = hours as number | undefined;
    adaptersNode = options.get("adapters");
    const why = "every game with a partial root may be paused, and pausing drops nothing";
    if (pausable) fullOnly.push({ node: nodeOf(pausable), what: "allowPause", why });
    if (paused) fullOnly.push({ node: nodeOf(paused), what: "pausedEvents", why });
    // Nothing reconciles in a game with a partial root: it has no global state and no history.
    if (reconciliationNode && reconciliation !== "never") {
      fullOnly.push({ node: nodeOf(reconciliationNode), what: `remoteReconciliation: "${reconciliation}"`,
        why: "nothing reconciles in a game with a partial root: it has no global state, so only \"never\" applies" });
    }
  }
  if (readOptions.allowPause) {
    fullOnly.push({ node: exportNode, what: "the build option --allow-pause", why: "every game with a partial root may be paused" });
  }
  const declarations = exportedClasses();
  if (!declarations.length) fail(exportNode, "A package requires at least one device class.");
  const constructors = declarations.map(item => item.value).filter(isClass) as object[];
  if (declarations.length !== constructors.length || new Set(constructors).size !== constructors.length) {
    fail(exportNode, "Export distinct static, immutable device class declarations.");
  }

  function fail(where: Where, message: string, code?: number): never {
    const related = !where || !("site" in where || "at" in where) ? [] : definition.callers("at" in where ? where.at : where);
    throw new InvalidDefinition(nodeOf(where), message, code, related);
  }

  function nameOf(node: Expr | undefined, label: string): string {
    return identifier(node, literalOf(node), label);
  }

  function identifier(node: Where, name: unknown, label: string): string {
    if (typeof name !== "string" || !/^[a-zA-Z][a-zA-Z0-9_]*$/.test(name) || name.includes("__")) {
      fail(node, `The ${label} must be a literal identifier with letters, digits, or single underscores.`);
    }
    return name;
  }

  function u32(node: Expr | undefined, label: string, min = 0, max = maxU32): number {
    const value = literalOf(node);
    if (typeof value !== "number" || !Number.isInteger(value) || value < min || value > max) {
      fail(node, `The ${label} must be a literal integer from ${min} through ${max}.`);
    }
    return value;
  }

  // A timer duration in ms: a number, which `seconds(n)` and `minutes(n)` spell in larger units.
  function milliseconds(input: Expr | undefined): number {
    return u32(input, "timer duration in milliseconds");
  }

  const arities = new Map([
    ["object", 1], ["definePackage", 1], ["setup.random.u32", 2], ["elapsed", 1], ["due", 0],
    ["DeviceClass.schedule", 2], ["DeviceClass.cancel", 1], ["DeviceClass.provisions", 1], ["physical.number", 1], ["physical.Flag", 0],
    ["random.u32", 2], ["random.list", 2], ["random.capture", 1], ["CapturedList.at", 1],
    ["event.u32", 2], ["event.list", 2], ["event.capture", 1],
    ["ReadableU32Field.atLeast", 1], ["U32Field.add", 1], ["U32Field.subtract", 1], ["U32Field.set", 1],
    ["U32Field.subtractClamped", 1], ["U32Field.addClamped", 1], ["FlagField.raise", 0], ["GCounterField.add", 1],
    ["ReadableU32Field.atMost", 1], ["ReadableU32Field.is", 1], ["ReadableU32Field.isNot", 1], ["ObservedValue.atLeast", 1],
    ["LvarThreshold.atLeast", 1],
    ["observe.neighborhood.max", 1], ["observe.neighborhood.sum", 1], ["observe.global", 1],
    ["MaxField.max", 1], ["KeyedCounterField.add", 2], ["KeyedCounterField.at", 1],
    ["TimelineEvent.push", 1], ["Request.send", 1], ["present", 1], ["absent", 1], ["Stale.heardWithin", 1],
    ["transaction", 2], ["Transaction.move", 3], ["Transaction.moveUpTo", 3], ["Transaction.onSettled", 1],
    ["Transaction.onFailed", 1],
    ["event.device", 0], ["local.device", 0], ["neighborhood.device", 0], ["global.device", 0],
    ["DeviceField.set", 1], ["DeviceField.clear", 0], ["DeviceField.is", 1], ["DeviceField.isNot", 1],
    ["DeviceField.present", 0], ["DeviceField.absent", 0], ["ElementValue.is", 1], ["ElementValue.isNot", 1],
    ["ElementValue.inBits", 1], ["ElementValue.notInBits", 1],
  ]);
  const scopes = new Set(["local", "neighborhood", "global", "environment"]);
  const eventsByClass = new Map(constructors.map(definition => [definition, new Map<string, Call>()]));
  // Root-class declarations and reactions, in call order; codes are given by name once all are known.
  const timelineEventCalls: Call[] = [];
  const requestCalls: Call[] = [];
  const reactionCalls: Call[] = [];
  // Transactions and their `move`, `respond`, `onSettled` and `onFailed` calls, in call order.
  const transactionCalls: Call[] = [];
  const transactionMembers: Call[] = [];
  const transactionStatements = ["Transaction.move", "Transaction.moveUpTo", "Transaction.respond", "Transaction.onSettled",
    "Transaction.onFailed"];
  // `host.provisions(guest)` calls; card-layout.ts checks them once every class is known.
  const provisionCalls: Call[] = [];
  // `cls.invariant(name, check)` calls; invariants.ts reads them with the package's `invariants`.
  const invariantCalls: Call[] = [];

  function register(call: Call): void {
    const events = eventsByClass.get(call.owner as object);
    if (!events) fail(call, "Register events on an exported device class.");
    const name = nameOf(argOf(call, 0), "event name");
    if (events.has(name)) fail(call, `Duplicate event "${name}".`);
    events.set(name, call);
    if (events.size > maxEntries) fail(call, `At most ${maxEntries} events are supported.`);
  }

  // `const won = root.timelineEvent(...)`, `const claim = root.request(...)`, and `player.on(won, ...)`.
  function declareRootMember(call: Call, kind: string): void {
    if (!eventsByClass.has(call.owner as object)) fail(call, "Declare it on an exported device class.");
    if (kind === "DeviceClass.on") {
      if (call.args.length < 2 || call.args.length > 3) fail(call, "on requires a timeline event, an optional guard and an action.");
      reactionCalls.push(call);
      return;
    }
    if (kind === "DeviceClass.timelineEvent") {
      if (call.args.length < 2 || call.args.length > 3) fail(call, "timelineEvent requires a name, data and optional options.");
      timelineEventCalls.push(call);
    } else {
      if (call.args.length < 3 || call.args.length > 4) {
        fail(call, "request requires a name, an event.capture binding, an optional guard and an action.");
      }
      // Partial-root only: a request takes effect almost at once, as a push, which a Bayou game cannot do in commit order.
      partialOnly.push({ node: nodeOf(call), what: "a request type" });
      requestCalls.push(call);
    }
  }

  // What the definition called, in call order: every device class must be the package's, every call have its arity.
  for (const call of definition.trace.calls) {
    const kind = call.kind;
    if (kind === "DeviceClass") {
      if (!eventsByClass.has(definition.trace.classes.find(item => callOf(item) === call)!)) {
        fail(call, "Export each static DeviceClass constructor from the game package.");
      }
      if (call.args.length < 2 || call.args.length > 3) fail(call, "A device class requires a name, a schema, and optional options.");
      continue;
    }
    const arity = arities.get(kind);
    if (arity !== undefined && call.args.length !== arity) fail(call, `${kind} requires ${arity} arguments.`);
  }
  const stray = unusedRecords(definition.trace, exported.exports.default);
  if (stray) {
    fail(stray, `This ${actionKinds.has(stray.kind) ? "action" : "predicate"} is not part of any event, reaction, transaction ` +
      "or invariant: the definition made it, and nothing it declares uses it.");
  }
  for (const call of definition.trace.statements) {
    const kind = call.kind;
    if (kind === "DeviceClass.registerEvent" || kind === "DeviceClass.onEnter" || kind === "DeviceClass.onLeave" ||
        kind === "DeviceClass.tick") {
      register(call);
    }
    if (kind === "DeviceClass.timelineEvent" || kind === "DeviceClass.request" || kind === "DeviceClass.on") {
      declareRootMember(call, kind);
    }
    if (kind === "DeviceClass.provisions") provisionCalls.push(call);
    if (kind === "DeviceClass.invariant") invariantCalls.push(call);
    if (kind === "transaction") transactionCalls.push(call);
    if (transactionStatements.includes(kind)) transactionMembers.push(call);
  }

  function frameworkCall(input: Expr | undefined, kind: string, message: string): Call {
    const call = callIn(input?.value, kind);
    if (!call) fail(input, message);
    return call;
  }

  // `{ hosts: ["box"] }`: names are resolved once every class is known.
  function guestOptions(node: Expr) {
    const input = properties(node, ["hosts"], "guest class options").get("hosts");
    if (!input) fail(node, `A guest class requires hosts.`);
    const list = itemsOf(input);
    if (!list) fail(input, `Declare guest hosts as a static array of names.`);
    const hosts = list.map(element => nameOf(element, `guest hosts entry`));
    if (new Set(hosts).size !== hosts.length) fail(input, `Guest hosts lists a name twice.`);
    if (!hosts.length) fail(input, `A guest class requires at least one host class.`);
    return { node, hosts, hostNodes: list };
  }

  function properties(input: Expr | undefined, keys: readonly string[], label: string): Map<string, Expr> {
    const entries = entriesOf(input);
    if (!entries) fail(input, `Declare ${label} with a static object with distinct keys.`);
    for (const [name, value] of entries) {
      if (!keys.includes(name)) fail(value, `Unsupported ${label} property "${name}".`);
    }
    return entries;
  }

  type BundleUse = {
    node: Call; kind: SetupKey["kind"]; min: number; max: number; labels?: SetupKey["labels"];
  };
  const bundle = new Map<string, { descriptor: Extract<Initializer, { kind: "bundle" }>; uses: BundleUse[] }>();
  /** KeyedCounter targets and their declarations; their slots come from the key's range once keys are resolved. */
  const keyedNodes = new Map<Target, Call>();

  function shortString(node: Where, value: string, label: string): void {
    if (value.length === 0 || utf8Length(value) > maxShortString) {
      fail(node, `The ${label} must be 1 through ${maxShortString} UTF-8 bytes.`);
    }
  }

  // Optional `{ values: { label: value } }` names allowed values for setup tools.
  function bundleLabels(
    input: Expr | undefined, kind: SetupKey["kind"], min: number, max: number,
  ): SetupKey["labels"] | undefined {
    if (!input) return;
    const values = properties(input, ["values"], "setup bundle options").get("values");
    const entries = entriesOf(values);
    if (!entries || entries.size === 0 || entries.size > 255) {
      fail(values ?? input, "Setup labels require a static object with 1 through 255 distinct names.");
    }
    const labels = [...entries].map(([label, node]) => {
      shortString(node, label, "setup label");
      const literal = literalOf(node);
      const value = kind === "flag" && typeof literal === "boolean" ? Number(literal) : literal;
      if (typeof value !== "number" || !Number.isInteger(value) || value < min || value > max) {
        fail(node, `Setup label "${label}" must be a literal value from ${min} through ${max}.`);
      }
      return { label, value };
    });
    if (new Set(labels.map(item => item.value)).size !== labels.length) {
      fail(values, "Setup labels must name distinct values.");
    }
    return labels.sort((a, b) => a.value - b.value || (a.label < b.label ? -1 : 1));
  }

  function initializer(
    input: Expr | undefined, kind: "number" | "flag" | "counter", min: number, max: number,
  ): Initializer {
    const call = callIn(input?.value);
    switch (call?.kind) {
      case "setup.fromBundle": {
        if (call.args.length < 1 || call.args.length > 2) fail(call, "setup.fromBundle requires a key and optional labels.");
        const name = literalOf(argOf(call, 0));
        if (typeof name !== "string") fail(call, "Use a nonempty literal setup bundle key.");
        shortString(argOf(call, 0), name, "setup bundle key");
        const keyKind = kind === "flag" ? "flag" : "number";
        const use = { node: call, kind: keyKind, min, max, labels: bundleLabels(argOf(call, 1), keyKind, min, max) } as const;
        const existing = bundle.get(name);
        if (existing) {
          existing.uses.push(use);
          return existing.descriptor;
        }
        const descriptor = { kind: "bundle" as const, key: 0, name };
        bundle.set(name, { descriptor, uses: [use] });
        return descriptor;
      }
      case "setup.random.u32": {
        if (kind === "flag") fail(call, "A flag initializer must be a boolean or setup bundle value.");
        const low = u32(argOf(call, 0), "setup random minimum", min, max);
        const high = u32(argOf(call, 1), "setup random maximum", low, max);
        return { kind: "random", min: low, max: high };
      }
    }
    if (kind === "flag") {
      const value = input ? literalOf(input) : false;
      if (typeof value !== "boolean") fail(input, "A flag initializer must be a literal boolean or setup bundle value.");
      return { kind: "literal", value: Number(value) };
    }
    return { kind: "literal", value: input ? u32(input, "initial field value", min, max) : 0 };
  }

  if (constructors.length > maxEntries) fail(exportNode, `At most ${maxEntries} device classes are supported.`);
  const classes = constructors.map(definition => {
    const call = callOf(definition)!;
    const [nameNode, schemaNode, optionsNode] = argsOf(call);
    const name = nameOf(nameNode, "device-class name");
    const options = optionsNode && properties(optionsNode, ["singleton", "guest"], "device class options");
    const singletonNode = options && options.get("singleton");
    const singleton = singletonNode ? literalOf(singletonNode) : false;
    if (typeof singleton !== "boolean") fail(singletonNode, "Use a literal boolean singleton option.");
    const guestNode = options && options.get("guest");
    const guest = guestNode && guestOptions(guestNode);
    if (guest && singleton) fail(guestNode, "A guest class runs on no resident of its own; it cannot be the singleton.");
    return { definition, call, name, singleton, schemaNode, guest };
  }).sort((a, b) => a.name < b.name ? -1 : a.name === b.name ? 0 : 1);
  const names = new Set<string>();
  let singletonClass: object | undefined;
  for (const { guest } of classes) {
    for (const [index, host] of (guest?.hosts ?? []).entries()) {
      const target = classes.find(item => item.name === host);
      if (!target) fail(guest!.hostNodes[index], `Guest class host "${host}" is not a device class of this package.`);
      if (target.guest) fail(guest!.hostNodes[index], `Guest class host "${host}" is itself a guest class; a host must be a resident.`);
    }
  }
  for (const { definition, call, name, singleton } of classes) {
    if (names.has(name)) fail(call, `Duplicate device class "${name}".`);
    names.add(name);
    if (singleton) {
      if (singletonClass) fail(call, "A game package supports only one singleton device class.");
      singletonClass = definition;
    }
  }
  // A singleton that declares a request or a timeline event is the root class: the root plays it. Its state has one
  // writer, the root: its own events (organizer inputs through its device adapter) and its request rules change it.
  for (const call of [...timelineEventCalls, ...requestCalls]) {
    if (call.owner !== singletonClass) {
      fail(call, "Declare requests and timeline events on the singleton class, which the root plays.");
    }
  }
  const rootDefinition = timelineEventCalls.length || requestCalls.length ? singletonClass : undefined;
  for (const call of reactionCalls) {
    if (call.owner === rootDefinition) fail(call, "Reactions belong to non-root classes; the root class acts in its request rules.");
  }

  const games = classes.map(({ definition, name, singleton, schemaNode, guest }, index) => {
    const classInfo = { name, code: index + 1, singleton };
    const game: GameModel = { classInfo, fields: [], targets: [], predicates: [], operations: [] };
    if (guest) {
      game.guest = {
        hosts: guest.hosts.map(host => classes.findIndex(item => item.name === host)),
        node: nodeOf(guest.node),
      };
    }
    for (const call of provisionCalls.filter(call => call.owner === definition)) {
      const guest = classes.findIndex(item => item.definition === argOf(call, 0)?.value);
      if (guest < 0) fail(argOf(call, 0), "provisions names an exported device class.");
      (game.provisions ??= []).push({ guest, node: nodeOf(call) });
    }
    const legacy = !!callIn(schemaNode.value, "object");
    const schema = legacy
      ? new Map([["state", schemaNode]])
      : properties(schemaNode, ["info", "physical", "state"], "the device schema");
    const physicalNode = schema.get("physical");
    if (physicalNode) game.physical = physicalFields(physicalNode, definition, name, !!guest);
    let fieldCode = 0;
    for (const section of ["info", "state"] as const) {
      const input = schema.get(section);
      if (section === "info" && !input) continue;
      const object = frameworkCall(input, "object", `Declare device ${section} with a static object codec.`);
      const codecs = entriesOf(argOf(object, 0));
      if (!codecs) fail(object, `Device ${section} requires a static object with distinct codec keys.`);
      for (const name of [...codecs.keys()].sort()) {
        const input = codecs.get(name)!;
        identifier(input, name, `${section} field name`);
        const codec = callIn(input.value);
        if (!codec) fail(input, "Declare each field with a supported codec.");
        const [scopeName, factory] = codec.kind.split(".");
        const lvar = scopeName === "environment" && (factory === "Max" || factory === "KeyedCounter");
        if (scopeName === "local" && (factory === "ring" || factory === "stack" || factory === "array")) {
          if (section === "info") fail(codec, "Declare containers in a device class's state.");
          (game.containers ??= []).push(container(codec, name, factory));
          continue;
        }
        if (!scopes.has(scopeName) || (!["number", "Flag", "GCounter", "device"].includes(factory) && !lvar)) {
          fail(codec, "Use a scoped number, Flag, GCounter or device codec, or an environment Max or KeyedCounter.");
        }
        const scope = scopeName as FieldScope;
        if (factory === "device") {
          // A device id (tet/docs/state-layout.md#device-ids-as-values): none at first, six bytes in the state.
          if (scope === "environment" || section === "info") fail(codec, "Declare device id fields in a device class's state.");
          if (codec.args.length) fail(codec, "A device field takes no arguments: it holds none at first.");
          game.fields.push({ name, scope, section, initializer: { kind: "literal", value: 0 }, ownerClass: classInfo.code,
            fieldCode: ++fieldCode, codecKind: "device", min: 0, max: maxU32, value: 0 });
          if (scope === "global") {
            fullOnly.push({ node: nodeOf(codec), what: `global field "${name}"`, why: "games with a partial root have no global scope" });
          }
          if (game.fields.length > maxEntries) {
            fail(codec, `At most ${maxEntries} scalar fields and ${maxEntries} monotonic fields are supported per class.`);
          }
          continue;
        }
        const codecKind = factory === "number" ? "number" : factory === "Flag" ? "flag"
          : factory === "Max" ? "max" : factory === "KeyedCounter" ? "keyed" : "counter";
        if (scope === "environment" && (!singleton || section === "info" || codecKind === "number")) {
          fail(codec, "Declare environment Flags, GCounters, Maxes and KeyedCounters in the singleton device class state.");
        }
        if (scope === "global") {
          fullOnly.push({ node: nodeOf(codec), what: `global field "${name}"`, why: "games with a partial root have no global scope" });
        }
        if (scope === "neighborhood" && definition === rootDefinition) {
          fullOnly.push({ node: nodeOf(codec), what: `neighborhood field "${name}" of the root class`,
            why: "the root never moves, so no device would read it" });
        }
        if (codecKind === "max" || codecKind === "keyed") {
          partialOnly.push({ node: nodeOf(codec), what: `environment.${factory} "${name}"` });
        }
        if (codecKind === "keyed") {
          if (codec.args.length < 1 || codec.args.length > 2) fail(codec, "KeyedCounter requires a setup key and optional labels.");
          const key = literalOf(argOf(codec, 0));
          if (typeof key !== "string") fail(argOf(codec, 0), "Use a nonempty literal setup key.");
          shortString(argOf(codec, 0), key, "setup bundle key");
          // The counter reads only the key's range, not a value of the root's row; it still shares the key's labels.
          const use = { node: codec, kind: "number" as const, min: 0, max: maxU32,
            labels: bundleLabels(argOf(codec, 1), "number", 0, maxU32) };
          const existing = bundle.get(key);
          if (existing) existing.uses.push(use);
          else bundle.set(key, { descriptor: { kind: "bundle", key: 0, name: key }, uses: [use] });
          game.targets.push({ name, scope, section, ownerClass: classInfo.code, fieldCode: ++fieldCode, kind: "keyed", key });
          keyedNodes.set(game.targets[game.targets.length - 1], codec);
          continue;
        }
        let min = 0;
        let max = codecKind === "flag" ? 1 : maxU32;
        let initial = argOf(codec, 0);
        if ((codecKind === "number" || codecKind === "max") && codec.args.length === 2) {
          const limits = properties(argOf(codec, 0), ["min", "max"], "integer codec bounds");
          min = u32(limits.get("min"), "integer codec minimum");
          max = u32(limits.get("max"), "integer codec maximum", min);
          initial = argOf(codec, 1);
        } else if (codecKind === "max") {
          if (codec.args.length < 1 || codec.args.length > 2) fail(codec, "Max requires a range and an optional initializer.");
          const limits = properties(argOf(codec, 0), ["min", "max"], "Max bounds");
          min = u32(limits.get("min"), "Max minimum");
          max = u32(limits.get("max"), "Max maximum", min);
          initial = argOf(codec, 1);
        } else if (codec.args.length > 1) {
          fail(codec, "Provide one initializer, with optional bounds before a number initializer.");
        }
        const init = codecKind === "max" && !initial
          ? { kind: "literal" as const, value: min } : initializer(initial, codecKind === "max" ? "number" : codecKind, min, max);
        const metadata = { name, scope, section, initializer: init, ownerClass: classInfo.code, fieldCode: ++fieldCode };
        if (codecKind === "number" || (section === "info" && codecKind !== "max")) {
          game.fields.push({ ...metadata, codecKind, min, max, value: init.kind === "literal" ? init.value : min });
        } else if (codecKind === "max") {
          game.targets.push({ ...metadata, kind: "max", min, max });
        } else {
          game.targets.push({ ...metadata, kind: codecKind });
        }
        if (game.fields.length > maxEntries || game.targets.length > maxEntries) {
          fail(codec, `At most ${maxEntries} scalar fields and ${maxEntries} monotonic fields are supported per class.`);
        }
      }
    }
    return { definition, game };
  });

  /**
   * `local.ring|stack(capacity, element)` or `local.array(size, element, fill?)` (tet/docs/state-layout.md#containers):
   * an element is `local.device()`, 48 bits, or `{ min, max, bits }` of at most 32 bits, by default the fewest whose
   * all-ones pattern, the empty slot, lies above `max` (at most 32). A range that reaches the all-ones pattern is refused.
   */
  function container(codec: Call, name: string, kind: Container["kind"]): Container {
    const [capacityNode, elementNode, fillNode] = argsOf(codec);
    if (codec.args.length < 2 || codec.args.length > (kind === "array" ? 3 : 2)) {
      fail(codec, `local.${kind} takes a capacity and an element${kind === "array" ? ", then an optional fill value" : ""}.`);
    }
    const capacity = u32(capacityNode, `${kind} capacity`, 1, 255);
    const device = !!callIn(elementNode.value, "local.device");
    let bits = 48;
    let min = 0;
    let max = maxId - 1;
    if (!device) {
      const range = properties(elementNode, ["min", "max", "bits"], "a container element");
      if (!range.get("max") && !range.get("bits")) fail(elementNode, "A container element declares its max, its bits or both.");
      min = range.get("min") ? u32(range.get("min"), "element minimum") : 0;
      bits = range.get("bits") ? u32(range.get("bits"), "element bits", 1, 32)
        : Math.min(32, Math.max(1, Math.ceil(Math.log2(u32(range.get("max"), "element maximum") + 2))));
      max = range.get("max") ? u32(range.get("max"), "element maximum", min) : 2 ** bits - 2;
      if (max >= 2 ** bits - 1) {
        fail(elementNode, `A ${bits}-bit element holds at most ${2 ** bits - 2}: its all-ones value marks an empty slot.`, 1005);
      }
    }
    if (device && fillNode) fail(fillNode, "A device array holds none at first: it takes no fill value.");
    const fill = fillNode ? u32(fillNode, "array fill", min, max) : min;
    return { name, kind, capacity, bits, device, min, max, fill, node: nodeOf(codec) };
  }

  /**
   * A class's physical state, in name order (tet/docs/neighborhood-interactions.md#physical-state): what its poll
   * function reports and its events may read, each value with a range like an event input's.
   */
  function physicalFields(input: Expr, definition: object, name: string, guest: boolean): PhysicalField[] {
    const object = frameworkCall(input, "object", "Declare device physical state with a static object codec.");
    const codecs = entriesOf(argOf(object, 0));
    if (!codecs) fail(object, "Device physical state requires a static object with distinct codec keys.");
    if (guest) fail(input, `Guest class "${name}" declares no physical state: a guest has no hardware of its own.`);
    if (definition === rootDefinition) {
      fail(input, `The root class declares no physical state: polling on the root is not built.`);
    }
    return [...codecs.keys()].sort().map(field => {
      const node = codecs.get(field)!;
      identifier(node, field, "physical field name");
      const codec = callIn(node.value);
      const kind = codec?.kind;
      if (!codec || (kind !== "physical.number" && kind !== "physical.Flag")) {
        fail(node, "Declare each physical field with physical.number(range) or physical.Flag().");
      }
      if (kind === "physical.Flag") return { name: field, codecKind: "flag" as const, min: 0, max: 1 };
      const limits = properties(argOf(codec, 0), ["min", "max"], "physical number bounds");
      const min = u32(limits.get("min"), "physical minimum");
      return { name: field, codecKind: "number" as const, min, max: u32(limits.get("max"), "physical maximum", min) };
    });
  }

  const root = games.find(({ definition }) => definition === singletonClass);
  const environmentTargets = root?.game.targets.filter(target => target.scope === "environment") ?? [];
  const bundleKeys = [...bundle.keys()].sort();
  const keys = setupKeys(bundleKeys);
  for (const [target, node] of keyedNodes) {
    const key = keys.find(item => item.name === target.key)!;
    if (key.max - key.min + 1 > maxKeyedSlots) {
      fail(node, `KeyedCounter "${target.name}" has a slot per value of setup key "${key.name}", at most ` +
        `${maxKeyedSlots}; the fields using the key allow ${key.min} through ${key.max}.`);
    }
    target.min = key.min;
    target.max = key.max;
  }
  const environment = environmentInitializers();
  const metadata: PackageMetadata = {
    keys, environment, adapters: adapterDeclarations(), neighborhood: neighborhoodDeclaration(), deviceTypes: budgets(),
    ...(allowPause !== undefined ? { allowPause } : {}), ...(pausedEvents ? { pausedEvents } : {}),
    ...(reconciliation ? { remoteReconciliation: reconciliation } : {}),
    ...(expectedHours !== undefined ? { expectedHours } : {}),
  };

  // Timing per interaction and distance thresholds per device type; see tet/docs/neighborhood-interactions.md.
  function neighborhoodDeclaration(): NeighborhoodDeclaration {
    const declared: NeighborhoodDeclaration = {
      advertiseEvery: defaultAdvertiseEvery, leaveAfter: defaultLeaveAfter, pairs: [], distance: [],
      ...(neighborhoodNode ? { node: nodeOf(neighborhoodNode) } : {}),
    };
    if (!neighborhoodNode) return declared;
    const options = properties(neighborhoodNode, ["advertiseEvery", "leaveAfter", "pairs", "distance"], "neighborhood");
    const timing = (entries: Map<string, Expr>) => {
      const every = entries.get("advertiseEvery");
      const leave = entries.get("leaveAfter");
      const advertiseEvery = every && milliseconds(every);
      if (advertiseEvery !== undefined && advertiseEvery < minAdvertiseEvery) {
        fail(every, `A class advertises at most once a second: advertiseEvery must be at least ${minAdvertiseEvery} ms.`);
      }
      const leaveAfter = leave && milliseconds(leave);
      if (leaveAfter === 0) fail(leave, "leaveAfter must be more than 0 ms.");
      return { ...(advertiseEvery !== undefined ? { advertiseEvery } : {}), ...(leaveAfter !== undefined ? { leaveAfter } : {}) };
    };
    Object.assign(declared, timing(options));
    const pairsNode = options.get("pairs");
    const pairs = itemsOf(pairsNode);
    if (pairsNode && !pairs) fail(pairsNode, "Declare neighborhood pairs as a static array.");
    for (const element of pairs ?? []) {
      const entries = properties(element, ["listener", "neighbor", "advertiseEvery", "leaveAfter"], "neighborhood pair");
      const classOf = (key: "listener" | "neighbor") => {
        const node = entries.get(key);
        const found = node && classes.find(item => item.definition === node.value);
        if (!found) fail(node ?? element, `A neighborhood pair's ${key} must be a device class of this package.`);
        if (found.guest) {
          fail(node, `Guest class "${found.name}" has no radio: it neither advertises nor hears advertisements.`);
        }
        return found.name;
      };
      const listener = classOf("listener");
      const neighbor = classOf("neighbor");
      if (declared.pairs.some(pair => pair.listener === listener && pair.neighbor === neighbor)) {
        fail(element, `The neighborhood pair ${listener} hearing ${neighbor} is declared twice.`);
      }
      declared.pairs.push({ listener, neighbor, ...timing(entries), node: nodeOf(element) });
    }
    const distanceNode = options.get("distance");
    const byType = entriesOf(distanceNode);
    if (distanceNode && !byType) fail(distanceNode, "Declare distance thresholds as a static object of device types.");
    for (const [deviceType, node] of byType ?? []) {
      if (!deviceType || utf8Length(deviceType) > maxShortString) {
        fail(node, `A device type name must have 1 to ${maxShortString} UTF-8 bytes.`);
      }
      const entries = properties(node, ["touch", "near"], "distance thresholds");
      const dbm = (key: "touch" | "near") => {
        const value = literalOf(entries.get(key));
        if (typeof value !== "number" || !Number.isInteger(value) || value < -128 || value > 127) {
          fail(entries.get(key) ?? node, `The ${key} threshold must be a literal integer in dBm from -128 through 127.`);
        }
        return value;
      };
      const touch = dbm("touch");
      const near = dbm("near");
      if (touch <= near) fail(node, `Device type "${deviceType}": the touch threshold (${touch} dBm) must be above near (${near} dBm).`);
      declared.distance.push({ deviceType, touch, near });
    }
    declared.distance.sort((a, b) => compareUtf8(a.deviceType, b.deviceType));
    return declared;
  }

  // RAM budgets of the neighbor and transaction tables per device type.
  function budgets(): DeviceTypeBudget[] {
    const byType = entriesOf(deviceTypesNode);
    if (deviceTypesNode && !byType) fail(deviceTypesNode, "Declare deviceTypes as a static object of device types.");
    return [...byType ?? []].map(([deviceType, node]) => {
      shortString(node, deviceType, "device type");
      const entries = properties(node, ["neighborhoodBytes", "transactionBytes"], "device type");
      const bytes = (key: "neighborhoodBytes" | "transactionBytes", fallback: number) => {
        const value = entries.has(key) ? literalOf(entries.get(key)!) : fallback;
        if (typeof value !== "number" || !Number.isInteger(value) || value < 1 || value > 0xffff) {
          fail(entries.get(key)!, `${key} must be a literal integer from 1 through 65535.`);
        }
        return value;
      };
      return { deviceType, neighborhoodBytes: bytes("neighborhoodBytes", deviceLimits.neighborhoodBytes),
        transactionBytes: bytes("transactionBytes", deviceLimits.transactionBytes), node: nodeOf(node) };
    });
  }

  // A key's allowed values satisfy every field that reads it; values are never clamped.
  function setupKeys(names: readonly string[]): SetupKey[] {
    const owners = new Map<number, string>();
    const result = names.map((name): SetupKey => {
      const { descriptor, uses } = bundle.get(name)!;
      const kind = uses[0].kind;
      const conflict = uses.find(use => use.kind !== kind);
      if (conflict) fail(conflict.node, `Setup key "${name}" is used as both a number and a flag.`);
      const min = Math.max(...uses.map(use => use.min));
      const max = Math.min(...uses.map(use => use.max));
      if (min > max) {
        fail(uses[uses.length - 1].node, `Setup key "${name}" has no value allowed by every field using it.`);
      }
      const labelled = uses.filter(use => use.labels);
      const labels = labelled[0]?.labels ?? [];
      const different = labelled.find(use => JSON.stringify(use.labels) !== JSON.stringify(labels));
      if (different) fail(different.node, `Setup key "${name}" declares different labels in different fields.`);
      const outside = labels.find(item => item.value < min || item.value > max);
      if (outside) {
        fail(labelled[0].node, `Setup label "${outside.label}" is outside ${min} through ${max}, the range every field using "${name}" allows.`);
      }
      const key = stableSetupKey(name, readOptions.setupKeyHash);
      const previous = owners.get(key);
      if (previous !== undefined) {
        fail(uses[0].node, `Setup keys "${previous}" and "${name}" both hash to 0x${key.toString(16)}; rename one of them.`);
      }
      owners.set(key, name);
      descriptor.key = key;
      return { key, name, kind, min, max, labels };
    });
    return result.sort((a, b) => a.key - b.key);
  }

  // The root resolves these once per session; every device then installs the same values.
  function environmentInitializers(): EnvironmentInitializer[] {
    return environmentTargets.map((target): EnvironmentInitializer => {
      const code = target.ownerClass! * 0x1_0000 + target.fieldCode!;
      const init: Initializer = target.initializer ?? { kind: "literal", value: 0 };
      switch (init.kind) {
        case "literal": return { code, kind: "literal", value: init.value };
        case "random": return { code, kind: "random", min: init.min, max: init.max };
        case "bundle": return { code, kind: "bundle", key: init.key };
      }
    }).sort((a, b) => a.code - b.code);
  }

  function adapterDeclarations(): AdapterDeclaration[] {
    if (!adaptersNode) return [];
    const byClass = entriesOf(adaptersNode);
    if (!byClass) fail(adaptersNode, "Declare device adapters as a static object of class names.");
    const result: AdapterDeclaration[] = [];
    for (const [className, input] of byClass) {
      if (!names.has(className)) fail(input, `Device adapters name unknown device class "${className}".`);
      const byDeviceType = entriesOf(input);
      if (!byDeviceType) fail(input, "Declare a class's device adapters as a static object of device types.");
      for (const [deviceType, pathNode] of byDeviceType) {
        shortString(pathNode, deviceType, "device type");
        const path = literalOf(pathNode);
        if (typeof path !== "string" || !path) fail(pathNode, "A device adapter must be a literal relative path.");
        // Paths are relative to the file that spells them, like an import.
        const node = nodeOf(pathNode);
        const base = dirname(node.getSourceFile().fileName);
        result.push({ className, deviceType, path: resolve(base, path), node });
      }
    }
    return result;
  }

  // Timeline event and request data are event inputs (`event.u32`, `event.list`), in name order with list elements
  // contiguous. Their only limit is the one-frame size check, so no name or element cap applies.
  function dataCaptures(input: Expr | undefined, label: string): Capture[] {
    const values = entriesOf(input);
    if (!values) fail(input, `Declare ${label} as a static object of event inputs.`);
    let word = 0;
    return [...values.keys()].sort().map((key, index): Capture => {
      const value = values.get(key)!;
      identifier(value, key, `${label} name`);
      const spec = callIn(value.value, "event.list");
      const list = !!spec;
      const count = spec ? u32(argOf(spec, 0), "event list length", 1, maxDataElements) : 1;
      const call = frameworkCall(spec ? argOf(spec, 1) : value, "event.u32", `Declare ${label} with event.u32 or event.list.`);
      const min = u32(argOf(call, 0), "event lower bound");
      const max = u32(argOf(call, 1), "event upper bound", min);
      const capture: Capture = { name: key, code: index + 1, min, max, count, payloadWord: word + 1, ...(list ? { list } : {}) };
      word += count;
      return capture;
    });
  }

  // Timeline event and request types are package-wide, coded by name from 1.
  const timelineEvents = timelineEventCalls.map(call => {
    const name = nameOf(argOf(call, 0), "timeline event name");
    const captures = dataCaptures(argOf(call, 1), "timeline event data");
    let once = false;
    if (argOf(call, 2)) {
      const value = properties(argOf(call, 2), ["once"], "timeline event options").get("once");
      const literal = value && literalOf(value);
      if (value && typeof literal !== "boolean") fail(value, "Use a literal boolean once option.");
      once = literal === true;
    }
    return { call, timelineEvent: { name, code: 0, data: captures, once, sourceNode: nodeOf(call) } as RootTimelineEvent };
  }).sort((a, b) => a.timelineEvent.name < b.timelineEvent.name ? -1 : 1);
  timelineEvents.forEach((item, index) => {
    if (index && timelineEvents[index - 1].timelineEvent.name === item.timelineEvent.name) {
      fail(item.call, `Duplicate timeline event "${item.timelineEvent.name}".`);
    }
    item.timelineEvent.code = index + 1;
  });
  metadata.timelineEvents = timelineEvents.map(item => item.timelineEvent);

  const requests = requestCalls.map(call => {
    const name = nameOf(argOf(call, 0), "request name");
    const binding = callIn(argOf(call, 1)?.value, "event.capture");
    if (!binding) fail(argOf(call, 1), "Declare a request's data with a static event.capture binding.");
    const captures = dataCaptures(argOf(binding, 0), "request data");
    return { call, binding, name, code: 0, captures };
  }).sort((a, b) => a.name < b.name ? -1 : 1);
  requests.forEach((item, index) => {
    if (index && requests[index - 1].name === item.name) fail(item.call, `Duplicate request "${item.name}".`);
    item.code = index + 1;
  });

  // Transactions are package-wide, coded by name from 1 (tet/docs/neighborhood-interactions.md#transactions).
  type LegSide = { owner: object; field: GameModel["fields"][number] };
  type DeclaredTransaction = {
    call: Call; name: string; code: number; initiator: object; responder: object;
    onPart: "loss" | "doubling"; giveUpAfter: number; data: Capture[];
    legs: { from: LegSide; to: LegSide; amount: number; datum?: number; upTo?: boolean }[];
    respond?: Call; settled?: Call; failed?: Call;
  };
  const transactions = transactionCalls.map((call): DeclaredTransaction => {
    const name = nameOf(argOf(call, 0), "transaction name");
    const options = properties(argOf(call, 1), ["initiator", "responder", "onPart", "giveUpAfter", "data"], "transaction options");
    const party = (key: "initiator" | "responder") => {
      const node = options.get(key);
      const found = node && classes.find(item => item.definition === node.value);
      if (!found) fail(node ?? call, `A transaction's ${key} must be a device class of this package.`);
      if (found.definition === rootDefinition) {
        fail(node, "The root class takes no part in transactions: the root never moves.", scopeRuleCode);
      }
      return found;
    };
    const initiatorClass = party("initiator");
    const responderClass = party("responder");
    const initiator = initiatorClass.definition;
    const responder = responderClass.definition;
    if (initiator === responder) fail(call, "A transaction is between two different classes: one could not tell its legs' directions.");
    // A guest meets only its hosts, during a visit, which resolves the transaction whole (guests.md).
    const hosts = (guest: typeof initiatorClass, host: typeof initiatorClass) =>
      !guest.guest || (!host.guest && guest.guest.hosts.includes(host.name));
    if (!hosts(initiatorClass, responderClass) || !hosts(responderClass, initiatorClass)) {
      fail(call, "A guest class trades only with a class that hosts it, during a visit.");
    }
    const onPartNode = options.get("onPart");
    const onPart = literalOf(onPartNode);
    if (onPart !== "loss" && onPart !== "doubling") {
      fail(onPartNode ?? call, 'A transaction declares onPart: "loss" or "doubling", its only failure when the two part midway.');
    }
    const giveUpNode = options.get("giveUpAfter");
    const giveUpAfter = giveUpNode ? milliseconds(giveUpNode) : defaultGiveUpAfter;
    if (giveUpAfter < minGiveUpAfter || giveUpAfter > maxGiveUpAfter) {
      fail(giveUpNode, `A transaction's giveUpAfter must be from ${minGiveUpAfter} through ${maxGiveUpAfter} ms.`);
    }
    const dataNode = options.get("data");
    const data = dataNode ? dataCaptures(dataNode, "transaction data") : [];
    if (data.some(item => item.list)) fail(dataNode, "Transaction data are event.u32 values, not lists.");
    if (data.length > maxTransactionData) fail(dataNode, `A transaction carries at most ${maxTransactionData} data words.`);
    return { call, name, code: 0, initiator, responder, onPart, giveUpAfter, data, legs: [] };
  }).sort((a, b) => a.name < b.name ? -1 : 1);
  transactions.forEach((item, index) => {
    if (index && transactions[index - 1].name === item.name) fail(item.call, `Duplicate transaction "${item.name}".`);
    item.code = index + 1;
  });
  const classOf = (definition: object) => classes.find(item => item.definition === definition)!;
  const className = (definition: object) => classOf(definition).name;
  for (const member of transactionMembers) {
    const kind = member.kind;
    const tx = transactions.find(item => item.call === callOf(member.owner));
    if (!tx) fail(member, "Use a transaction declared with transaction(name, options).");
    if (kind === "Transaction.move" || kind === "Transaction.moveUpTo") {
      const side = (input: Expr | undefined): LegSide => {
        const ref = fieldOf(input?.value);
        const owner = ref?.section === "state" ? ref.cls : undefined;
        if (!owner || (owner !== tx.initiator && owner !== tx.responder)) {
          fail(input, `A leg of "${tx.name}" moves a state field of ${className(tx.initiator)} or ${className(tx.responder)}.`);
        }
        const game = games.find(item => item.definition === owner)!.game;
        const name = ref!.name;
        const found = game.fields.find(item => item.name === name && item.section === "state");
        if (!found || found.scope !== "local" || found.codecKind !== "number") {
          fail(input, `A leg moves an amount: "${name}" must be a local.number field of class "${className(owner)}".`);
        }
        return { owner, field: found };
      };
      const from = side(argOf(member, 0));
      const to = side(argOf(member, 1));
      if (from.owner === to.owner) fail(member, "A leg moves from one side's field to the other side's.");
      // Each leg checks its own field's funds and room, so two legs on one field could overdraw it together.
      if (tx.legs.some(leg => [leg.from.field, leg.to.field].some(field => field === from.field || field === to.field))) {
        fail(member, `"${tx.name}" moves a field in one leg at most.`);
      }
      const room = Math.min(from.field.max! - from.field.min!, to.field.max! - to.field.min!);
      if (room < 1) fail(member, "A leg's fields have no room to move a unit.");
      // The amount is a literal, or one of the transaction's data words, which its start gives.
      const given = argOf(member, 2)!;
      const datum = refOf(given.value);
      const word = datum?.kind === "capture" && datum.data && callOf(datum.binding) === tx.call
        ? tx.data.findIndex(item => item.name === datum.name) : undefined;
      if (word === -1) fail(given, `"${(datum as { name: string }).name}" is no data word of "${tx.name}".`);
      // As much as fits: only a visit holds both sides' states to tell how much that is (tet/docs/guests.md).
      const upTo = kind === "Transaction.moveUpTo";
      if (upTo && word === undefined) fail(given, "moveUpTo takes its most as a data word, which then says what moved.");
      if (upTo && tx.data[word!].min !== 0) fail(given, "moveUpTo may move nothing: its data word's minimum must be 0.");
      if (upTo && !classOf(tx.initiator).guest && !classOf(tx.responder).guest) {
        fail(member, "moveUpTo moves as much as fits, which only a visit can tell: one side must be a guest class.");
      }
      const amount = word === undefined ? u32(given, "leg amount", 1, room) : 0;
      tx.legs.push({ from, to, amount, ...(word !== undefined ? { datum: word + 1 } : {}), ...(upTo ? { upTo } : {}) });
      if (tx.legs.length > maxTransactionLegs) fail(member, `A transaction has at most ${maxTransactionLegs} legs.`);
      continue;
    }
    const key = kind === "Transaction.respond" ? "respond" : kind === "Transaction.onSettled" ? "settled" : "failed";
    if (tx[key]) fail(member, `Transaction "${tx.name}" declares ${kind.slice("Transaction.".length)} once.`);
    if (key === "respond" && member.args.length > 2) fail(member, "respond takes an optional guard and an optional action.");
    tx[key] = member;
  }
  for (const tx of transactions) {
    if (!tx.legs.length) fail(tx.call, `Transaction "${tx.name}" moves nothing: give it a leg with move(from, to, n).`);
  }
  const isPredicate = (input: Expr) => {
    const kind = callIn(input.value)?.kind;
    return !!kind && (kind === "all" || guardKinds.includes(kind));
  };

  function declared<T extends { call: Call }>(list: readonly T[], input: Expr | undefined, label: string): T {
    const found = list.find(item => item.call === callOf(input?.value));
    if (!found) fail(input, `Use a ${label} declared with the root class's ${label} method.`);
    return found;
  }

  /**
   * Where a rule runs: a device event, the root class's own event (an organizer input; one writer, journaled on the
   * root), a device's reaction to a timeline event, or the root's rule for a device's request.
   */
  type Context = "event" | "root" | "reaction" | "rule" | "transaction";
  /** The root runs it: root state has one writer and its LVar reads are recorded on the root, in either kind of game. */
  const onRoot = (context: Context) => context === "root" || context === "rule";

  function lowerEvents(definition: object, game: GameModel): void {
    const events = eventsByClass.get(definition)!;
    const fieldCodes = new Map(game.fields.map(({ name, section }, index) => [`${section}.${name}`, index + 1]));
    const targetCodes = new Map(game.targets
      .map(({ name, scope }, index) => [`${scope === "environment" ? "environment" : "state"}.${name}`, index + 1]));

    // The scope rule: a class reads another class's fields only through observe or an LVar threshold, and writes them
    // only by contributing to an LVar or sending a request. This holds in games with a partial or a full root alike.
    function refuseForeign(node: Where, input: Expr, access: "read" | "write"): void {
      const ref = fieldOf(input.value);
      if (!ref || ref.cls === definition || !isClass(ref.cls)) return;
      fail(node, access === "read"
        ? `A class reads another class's fields only through observe or an LVar threshold; "${ref.name}" is not this class's.`
        : `A class changes another class's fields only by contributing to an LVar or sending a request; "${ref.name}" is not this class's.`,
      scopeRuleCode);
    }

    function scalarCode(value: unknown): number | undefined {
      const ref = fieldOf(value);
      if (ref?.cls !== definition) return;
      const code = fieldCodes.get(`${ref.section}.${ref.name}`);
      if (code !== undefined && game.fields[code - 1].codecKind !== "flag" && game.fields[code - 1].codecKind !== "device") {
        return code;
      }
    }

    /** A device id field of this class. */
    function deviceCode(value: unknown): number | undefined {
      const ref = fieldOf(value);
      if (ref?.cls !== definition) return;
      const code = fieldCodes.get(`${ref.section}.${ref.name}`);
      if (code !== undefined && game.fields[code - 1].codecKind === "device") return code;
    }

    /** A container of this class's state (tet/docs/state-layout.md#containers), 1-based. */
    function containerCode(value: unknown): number | undefined {
      const ref = fieldOf(value);
      if (ref?.cls !== definition || ref.section !== "state") return;
      const index = (game.containers ?? []).findIndex(item => item.name === ref.name);
      return index < 0 ? undefined : index + 1;
    }

    function ownContainer(call: Call): { code: number; container: Container } {
      const code = containerCode(call.owner);
      if (code === undefined) {
        refuseForeign(call, ownerOf(call), "read");
        fail(call, "Use a container of this device class's state.");
      }
      return { code, container: game.containers![code - 1] };
    }

    /** `c.at(i)`, `i` a literal within its capacity, `c.last()` or `c.size()`: a container read as an operand. */
    function containerElement(input: Expr | undefined): Operand & { device: boolean } | undefined {
      const call = callIn(input?.value);
      const kind = call?.kind;
      if (!call || !kind || !["ContainerField.at", "ContainerField.last", "ContainerField.size"].includes(kind)) return;
      const { code, container } = ownContainer(call);
      if (kind === "ContainerField.size") return { value: 0, container: code, device: false };
      const position = kind === "ContainerField.last" ? -1 : u32(argOf(call, 0), "element index", 0, container.capacity - 1);
      return { value: 0, container: code, position, device: container.device };
    }

    function targetCode(value: unknown): number | undefined {
      const ref = fieldOf(value);
      if (ref?.section !== "state") return;
      if (ref.cls === root?.definition) {
        const shared = targetCodes.get(`environment.${ref.name}`);
        if (shared !== undefined) return shared;
      }
      if (ref.cls === definition) return targetCodes.get(`state.${ref.name}`);
    }

    function updateCode(call: Call): number {
      const code = scalarCode(call.owner);
      if (code === undefined || game.fields[code - 1].section !== "state") {
        refuseForeign(call, ownerOf(call), "write");
        fail(call, "Update a number field in this device class's state.");
      }
      return code;
    }

    function contributionCode(call: Call, kind: Target["kind"]): number {
      const code = targetCode(call.owner);
      if (code === undefined || game.targets[code - 1].kind !== kind) {
        const ref = fieldOf(call.owner);
        if (ref && root && ref.cls === root.definition && definition !== root.definition) {
          fail(call, "Only environment fields accept contributions from outside the singleton device class.", scopeRuleCode);
        }
        refuseForeign(call, ownerOf(call), "write");
        fail(call, "Contribute to this device class's state or a singleton environment field.");
      }
      return code;
    }

    type CaptureSlot = { descriptor: Capture; list: boolean };
    /**
     * `matches`: whether a capture is the binding's (timeline event and transaction data are `note.data.x`, not a
     * capture binding's).
     * `resolve`: a neighbor binding's slot for `n.id` or `n.state.f`, made the first time the event reads it.
     * `present`: a neighbor binding's guard tests `present(n)`.
     */
    type Binding = {
      call: Call; slots: Map<string, CaptureSlot>; matches?: (ref: Extract<Ref, { kind: "capture" }>) => boolean;
      resolve?: (ref: Ref, at: Expr) => CaptureSlot | undefined;
      neighbor?: { present: boolean };
    };
    /** The binding's capture named by `ref`, if it is one of the binding's. */
    const ownCapture = (captures: Binding | undefined, ref: Ref | undefined) => ref?.kind === "capture" && captures &&
      (captures.matches ? captures.matches(ref) : !ref.data && callOf(ref.binding) === captures.call) ? ref : undefined;

    /**
     * A recorded value the device adds after the binding's others, once it is read: a bound value, a device id or a
     * heard time.
     */
    function extra(captures: Binding, name: string, descriptor: Omit<Capture, "name" | "code" | "count" | "payloadWord">): CaptureSlot {
      const known = captures.slots.get(name);
      if (known) return known;
      const all = [...captures.slots.values()].map(slot => slot.descriptor);
      const slot = { list: false, descriptor: {
        name, code: Math.max(0, ...all.map(item => item.code)) + 1, count: 1,
        payloadWord: Math.max(0, ...all.map(item => item.payloadWord ? item.payloadWord + item.count - 1 : 0)) + 1,
        ...descriptor,
      } };
      if (all.reduce((sum, item) => sum + item.count, 0) >= maxElements) {
        fail(captures.call, `At most ${maxElements} capture elements are supported per event.`);
      }
      captures.slots.set(name, slot);
      return slot;
    }

    /** The game time at which a neighborhood read was heard: one word per aggregate, one per bound neighbor. */
    function heardSlot(captures: Binding, slot: CaptureSlot, node: Where): CaptureSlot {
      const kind = slot.descriptor.observe?.kind;
      if (kind === "neighborValue") {
        const owner = [...captures.slots.values()].find(item => item.descriptor.code === slot.descriptor.observe!.of)!;
        return extra(captures, "id__heard", { min: 0, max: maxU32, observe: { kind: "heard", code: 0, of: owner.descriptor.code } });
      }
      if (kind !== "neighborhoodMax" && kind !== "neighborhoodSum" && kind !== "global") {
        fail(node, "Only neighborhood and global reads (observe.neighborhood, a bound neighbor's state, observe.global) are heard at a time.");
      }
      return extra(captures, `${slot.descriptor.name}__heard`,
        { min: 0, max: maxU32, observe: { kind: "heard", code: 0, of: slot.descriptor.code } });
    }

    /**
     * `cls.physical.f` of this class: one recorded word, polled when the event is made, over the field's declared
     * range. Undefined for anything else.
     */
    function physicalSlot(input: Expr, captures: Binding | undefined): CaptureSlot | undefined {
      const ref = fieldOf(input.value);
      if (ref?.section !== "physical") return;
      if (ref.cls !== definition) fail(input, `A class reads only its own physical state; "${ref.name}" is not this class's.`);
      const index = (game.physical ?? []).findIndex(item => item.name === ref.name);
      if (index < 0 || !captures) fail(input, `"${ref.name}" is no physical field of class "${game.classInfo!.name}".`);
      const field = game.physical![index];
      return extra(captures, `physical.${ref.name}`, { min: field.min, max: field.max, observe: { kind: "physical", code: index } });
    }

    // `charger.state.open.atLeast(1)`, alone or in `all`: tests of the bound class's own neighborhood number fields.
    function conditions(input: Expr, bound: GameModel, boundDefinition: unknown): NeighborCondition[] {
      const tests: Call[] = [];
      const visit = (expression: Expr) => {
        const call = callIn(expression.value);
        if (call?.kind === "all") {
          for (const child of argsOf(call)) visit(child);
          return;
        }
        if (!call) fail(expression, "A neighbor's where is an atLeast or atMost test, or an all of them.");
        tests.push(call);
      };
      visit(input);
      return tests.map(test => {
        const kind = test.kind;
        if (kind !== "ReadableU32Field.atLeast" && kind !== "ReadableU32Field.atMost") {
          fail(test, "A neighbor's where tests its neighborhood fields with atLeast or atMost of a literal.");
        }
        const ref = fieldOf(test.owner);
        const field = ref && ref.cls === boundDefinition && ref.section === "state"
          ? bound.fields.find(item => item.name === ref.name && item.section === "state") : undefined;
        if (!field || field.scope !== "neighborhood") {
          fail(test, `A neighbor's where tests neighborhood fields of class "${bound.classInfo!.name}", which it advertises.`);
        }
        const value = u32(argOf(test, 0), "where operand");
        const code = field.ownerClass! * 0x1_0000 + field.fieldCode!;
        return kind === "ReadableU32Field.atLeast" ? { code, min: value, max: maxU32 } : { code, min: 0, max: value };
      });
    }

    /**
     * `neighbor(cls, { range, where })`: its owner word first; each value it reads, and its heard time, as the event
     * reads them. In an onEnter or onLeave event it is always bound, so its owner is at least 1.
     */
    function neighborBinding(call: Call, encounter?: "enter" | "leave"): Binding {
      if (definition === rootDefinition) {
        fail(call, "The root class takes no part in neighborhood interactions: the root never moves.", scopeRuleCode);
      }
      if (call.args.length < 1 || call.args.length > 2) fail(call, "neighbor requires a device class and optional options.");
      const boundDefinition = argOf(call, 0)!.value;
      const bound = games.find(item => item.definition === boundDefinition)?.game;
      if (!bound) fail(argOf(call, 0), "Bind a device class of this package.");
      // A visit binds a guest's event to its host, and a host's onEnter and onLeave to the guest it hosts (guests.md).
      const visiting = game.guest ? game.guest.hosts.includes(bound.classInfo!.code - 1)
        : !!encounter && !!bound.guest?.hosts.includes(game.classInfo!.code - 1);
      if (game.guest && !visiting) {
        fail(call, "A guest class has no radio and hears no residents: it binds only its host.");
      }
      if (bound.guest && !visiting) {
        fail(argOf(call, 0), "Guests publish nothing: a guest class is bound only by its host's onEnter and onLeave.");
      }
      if (boundDefinition === rootDefinition) {
        fail(argOf(call, 0), "The root class takes no part in neighborhood interactions: the root never moves.", scopeRuleCode);
      }
      const options = argOf(call, 1) ? properties(argOf(call, 1), ["range", "where"], "neighbor options") : new Map<string, Expr>();
      const rangeNode = options.get("range");
      const range = rangeNode ? ranges.indexOf(literalOf(rangeNode) as typeof ranges[number]) : ranges.length - 1;
      if (range < 0) fail(rangeNode, 'A neighbor\'s range is "touch", "near" or "far".');
      if (game.guest && options.get("where")) {
        fail(options.get("where"), "A guest's binding has no where: a visit binds its host whatever it advertises.");
      }
      const where = options.get("where") ? conditions(options.get("where")!, bound, boundDefinition) : [];
      // Its 6-byte device id.
      const owner: CaptureSlot = { list: false, descriptor: {
        name: "id", code: 1, min: 0, max: maxId, count: 1, payloadWord: 1, id: true,
        observe: { kind: "neighbor", code: bound.classInfo!.code - 1, range, where },
      } };
      const captures: Binding = { call, slots: new Map([["id", owner]]), neighbor: { present: false } };
      captures.resolve = (ref, at) => {
        if (ref.kind === "capture" && callOf(ref.binding) === call && ref.name === "id") return owner;
        if (ref.kind !== "neighborValue" || callOf(ref.binding) !== call) return;
        const name = ref.name;
        // Out of reach, the neighbor has no values to read.
        if (encounter === "leave") {
          fail(at, `onLeave sees only the neighbor's id: read "${name}" in onEnter, or record the id.`, leaveReadCode);
        }
        const field = [...bound.fields, ...bound.targets].find(item =>
          item.name === name && item.section === "state" && item.scope === "neighborhood");
        if (!field) {
          fail(at, `"${name}" is no neighborhood field of class "${bound.classInfo!.name}": a neighbor advertises only those.`);
        }
        // A full root keeps a monotonic field in its stable ledger, which a device does not advertise.
        if ("kind" in field) partialOnly.push({ node: nodeOf(at), what: `a bound neighbor's monotonic field "${name}"` });
        const flag = "kind" in field ? field.kind === "flag" : field.codecKind === "flag";
        const counter = "kind" in field && field.kind !== "flag";
        const low = "kind" in field ? 0 : field.min ?? 0;
        const high = flag ? 1 : counter ? maxU32 : (field as { max?: number }).max ?? maxU32;
        // A device id field travels and is recorded in its six bytes, as a binding's own id is.
        const id = !("kind" in field) && field.codecKind === "device";
        return extra(captures, `state.${name}`, { min: id ? 0 : low, max: id ? maxId : high, ...(id ? { id } : {}),
          observe: { kind: "neighborValue", code: field.ownerClass! * 0x1_0000 + field.fieldCode!, of: owner.descriptor.code } });
      };
      return captures;
    }

    function bounds(input: Expr | undefined, namespace: "event" | "random"): Pick<Capture, "min" | "max"> {
      const call = frameworkCall(input, `${namespace}.u32`, `Declare this capture with ${namespace}.u32.`);
      const min = u32(argOf(call, 0), `${namespace} lower bound`);
      const max = u32(argOf(call, 1), `${namespace} upper bound`, min);
      return { min, max };
    }

    // A read of other devices' values names a field of a scope, of any class, and what to take over the owners it covers.
    const observations: Record<string, { kind: ObservationKind; scope: FieldScope }> = {
      "observe.environment": { kind: "environment", scope: "environment" },
      "observe.neighborhood.max": { kind: "neighborhoodMax", scope: "neighborhood" },
      "observe.neighborhood.sum": { kind: "neighborhoodSum", scope: "neighborhood" },
      "observe.global": { kind: "global", scope: "global" },
    };

    function observation(call: Call, name: string, code: number): Capture {
      const kindName = call.kind;
      const { kind, scope } = observations[kindName];
      if (kind === "global") {
        fullOnly.push({ node: nodeOf(call), what: "observe.global", why: "a game with a partial root has no global state" });
      } else if (kind === "environment") {
        partialOnly.push({ node: nodeOf(call), what: `${kindName} in event.capture` });
      }
      if (game.guest) fail(call, "A guest class has no radio and hears no residents: it cannot read them.");
      const ref = fieldOf(argOf(call, 0)?.value);
      const owner = ref && games.find(item => item.definition === ref.cls)?.game;
      const field = owner && ref.section === "state" ? [...owner.fields, ...owner.targets].find(item =>
        item.name === ref.name && item.section === "state" && item.ownerClass === owner.classInfo!.code) : undefined;
      if (!owner || !field) fail(argOf(call, 0), "Read a state field of a device class of this package.");
      if (field.scope !== scope) {
        fail(argOf(call, 0), `${kindName} reads a ${scope} field; "${ref!.name}" is ${field.scope ?? "local"}.`);
      }
      if (owner.guest) fail(argOf(call, 0), "Guests publish nothing: a guest class's fields cannot be read.");
      if (kind === "global") {
        // One owner publishes it, so a read names one value; the root class's state is the root's own play, not published.
        if (!owner.classInfo!.singleton) fail(argOf(call, 0), "observe.global reads a global field of the singleton class.");
        if (owner === game) fail(argOf(call, 0), "A class reads its own global fields from its state, not through observe.global.");
        globalReads.push(call);
      }
      const target = "kind" in field ? field : undefined;
      if (!target && (field as { codecKind?: string }).codecKind === "device") {
        fail(argOf(call, 0), `${kindName} reads numbers; "${ref!.name}" is a device id field, which a neighbor binding reads.`);
      }
      // A full root keeps a monotonic field in its stable ledger, which a device does not advertise.
      if (target && kind !== "environment") partialOnly.push({ node: nodeOf(call), what: `${kindName} of monotonic field "${ref!.name}"` });
      if (kind === "environment") {
        if (call.args.length !== (target?.kind === "keyed" ? 2 : 1)) {
          fail(call, target?.kind === "keyed" ? "Read a KeyedCounter at a slot: observe.environment(field, slot)."
            : "observe.environment takes a slot only for a KeyedCounter.");
        }
      } else if (call.args.length !== 1) fail(call, `${kindName} takes one field.`);
      const flag = target ? target.kind === "flag" : (field as { codecKind?: string }).codecKind === "flag";
      const low = target ? target.kind === "max" ? target.min ?? 0 : 0 : (field as { min?: number }).min ?? 0;
      const high = flag ? 1 : target ? target.kind === "max" ? target.max ?? maxU32 : maxU32 : (field as { max?: number }).max ?? maxU32;
      // A sum may exceed the field's range; the device saturates it at u32.
      const sum = kind === "neighborhoodSum";
      const slot = target?.kind === "keyed" ? keyedSlot(argOf(call, 1), target, undefined, "event") : undefined;
      return {
        name, code, min: sum ? 0 : low, max: sum ? maxU32 : high, count: 1,
        observe: { kind, code: field.ownerClass! * 0x1_0000 + field.fieldCode!, ...(slot ? { slot } : {}) },
      };
    }

    function binding(input: Expr, encounter?: "enter" | "leave"): Binding {
      const call = callIn(input.value);
      const kind = call?.kind;
      if (call && kind === "neighbor") return neighborBinding(call, encounter);
      if (!call || (kind !== "random.capture" && kind !== "event.capture")) {
        fail(input, "Register captures with a static random.capture, event.capture or neighbor binding.");
      }
      const values = entriesOf(argOf(call, 0));
      if (!values || values.size > maxEntries) {
        fail(call, `Captures require a static object with up to ${maxEntries} distinct keys.`);
      }
      let elements = 0;
      let inputWords = 0;
      const slots = new Map<string, CaptureSlot>();
      const reads: CaptureSlot[] = [];
      for (const name of [...values.keys()].sort()) {
        const value = values.get(name)!;
        identifier(value, name, "capture name");
        const spec = callIn(value.value);
        const specKind = spec?.kind;
        if (spec && specKind && specKind in observations) {
          if (kind !== "event.capture") fail(value, "Use event.capture to bind recorded reads.");
          const slot = { list: false, descriptor: observation(spec, name, slots.size + 1) };
          if (++elements > maxElements) fail(value, `At most ${maxElements} capture elements are supported per event.`);
          slots.set(name, slot);
          reads.push(slot);
          continue;
        }
        if (specKind === "event.device") {
          // A 6-byte device id input, such as a card adapter's host.
          if (kind !== "event.capture") fail(value, "Use event.capture to bind recorded event inputs.");
          elements += 1;
          if (elements > maxElements) fail(value, `At most ${maxElements} capture elements are supported per event.`);
          slots.set(name, { list: false, descriptor: { name, code: slots.size + 1, min: 0, max: maxId, count: 1,
            id: true, payloadWord: inputWords + 1 } });
          inputWords += 1;
          continue;
        }
        const recorded = specKind === "event.u32" || specKind === "event.list";
        if (recorded && kind !== "event.capture") fail(value, "Use event.capture to bind recorded event inputs.");
        const namespace = recorded ? "event" : "random";
        const list = !!spec && specKind === `${namespace}.list`;
        const count = list ? u32(argOf(spec!, 0), `${namespace} list length`, 1, maxElements) : 1;
        const range = bounds(list ? argOf(spec!, 1) : value, namespace);
        elements += count;
        if (elements > maxElements) fail(value, `At most ${maxElements} capture elements are supported per event.`);
        const descriptor: Capture = { name, code: slots.size + 1, ...range, count };
        if (recorded) {
          descriptor.payloadWord = inputWords + 1;
          inputWords += count;
        }
        slots.set(name, { list, descriptor });
      }
      // The device records reads after the device adapter's inputs, one word each.
      for (const slot of reads) slot.descriptor.payloadWord = ++inputWords;
      return { call, slots };
    }

    function captureSlot(input: Expr, captures: Binding | undefined): CaptureSlot {
      const ref = refOf(input.value);
      const bound = ref && captures?.resolve?.(ref, input);
      if (bound) return bound;
      const own = ownCapture(captures, ref);
      if (!own) fail(input, "The operand must use the capture binding registered on this event.");
      const slot = captures!.slots.get(own.name);
      if (!slot) fail(input, `Unknown capture "${own.name}".`);
      return slot;
    }

    /**
     * A device id an id field takes or is compared with: a neighbor binding's `.id`, a bound neighbor's device field, a
     * transaction's `counterpart` in its rules, an `event.device()` input, `self.id`, or a device field of this class.
     * Undefined for anything else.
     */
    function idOperand(input: Expr | undefined, captures: Binding | undefined): Operand | undefined {
      const element = containerElement(input);
      if (element) return element.device ? { value: 0, container: element.container, position: element.position } : undefined;
      const ref = refOf(input?.value);
      if (!input || !ref) return;
      if (ref.kind === "self") return { value: 0, self: true };
      if (ref.kind === "counterpart" && captures && callOf(ref.tx) === captures.call &&
          transactions.some(item => item.call === captures.call)) return { value: 0, counterpart: true };
      const code = deviceCode(input.value);
      if (code !== undefined) return { value: 0, valueField: code };
      const bound = captures?.resolve?.(ref, input);
      if (bound?.descriptor.id) return { value: 0, capture: bound.descriptor.code, element: 0 };
      if (bound || ref.kind === "field") return;
      const own = ownCapture(captures, ref);
      const slot = own ? captures!.slots.get(own.name) : undefined;
      if (slot?.descriptor.id) return { value: 0, capture: slot.descriptor.code, element: 0 };
    }

    function deviceId(input: Expr | undefined, captures: Binding | undefined): Operand {
      const id = idOperand(input, captures);
      if (!id) {
        fail(input, "A device id comes from a neighbor binding's id, a bound neighbor's device field, a transaction's " +
          "counterpart, an event.device() input, self.id or a device field.");
      }
      return id;
    }

    function operand(input: Expr | undefined, captures: Binding | undefined): Operand {
      if (literalOf(input) === undefined && idOperand(input, captures)) {
        fail(input, "A device id is no number: it only sets or is compared with a device field.");
      }
      if (literalOf(input) !== undefined) return { value: u32(input, "update amount") };
      const element = containerElement(input);
      if (element) return { value: 0, container: element.container, position: element.position };
      const call = callIn(input?.value, "CapturedList.at");
      if (call) {
        const slot = captureSlot(ownerOf(call), captures);
        if (!slot.list) fail(input, "Only captured lists support indexed operands.");
        const element = u32(argOf(call, 0), "capture index", 0, slot.descriptor.count - 1);
        return { value: 0, capture: slot.descriptor.code, element };
      }
      const ref = refOf(input?.value);
      if (input && ref) {
        const bound = captures?.resolve?.(ref, input) || physicalSlot(input, captures);
        if (bound) return { value: 0, capture: bound.descriptor.code, element: 0 };
        const code = scalarCode(input.value);
        if (code !== undefined) return { value: 0, valueField: code };
        if (ref.kind === "field") {
          refuseForeign(input, input, "read");
          fail(input, "Use a numeric scalar field from this device class as the operand.");
        }
        const slot = captureSlot(input, captures);
        if (slot.list) fail(input, "Select a captured list element with a literal .at(index) call.");
        return { value: 0, capture: slot.descriptor.code, element: 0 };
      }
      fail(input, "An update amount must be a literal u32, a numeric device field, or a registered capture.");
    }

    // A KeyedCounter slot: a literal of the key's range or an info field initialised from the key; in root rules also
    // request data within the key's range.
    function keyedSlot(input: Expr | undefined, target: Target, captures: Binding | undefined, context: Context): Operand {
      const range = `${target.min} through ${target.max}`;
      const usage = `A slot of KeyedCounter "${target.name}" is a literal from ${range} or an info field initialised from ` +
        `setup key "${target.key}"${onRoot(context) ? ", or request data or event input within that range" : ""}.`;
      if (!input) fail(input, usage);
      if (literalOf(input) !== undefined) return { value: u32(input, `slot of "${target.name}"`, target.min, target.max) };
      const code = scalarCode(input.value);
      if (code !== undefined) {
        const field = game.fields[code - 1];
        const init = field.initializer;
        if (field.section !== "info" || init?.kind !== "bundle" || init.name !== target.key) fail(input, usage);
        return { value: 0, valueField: code };
      }
      if (!onRoot(context)) fail(input, usage);
      const slot = captureSlot(input, captures);
      if (slot.descriptor.min < target.min! || slot.descriptor.max > target.max!) fail(input, usage);
      return { value: 0, capture: slot.descriptor.code, element: 0 };
    }

    function flatten<T>(input: Expr, read: (call: Call) => T, limit: number): T[] {
      const active = new Set<unknown>();
      const memo = new Map<unknown, T[]>();

      function visit(expression: Expr): T[] {
        const value = expression.value;
        const cached = memo.get(value);
        if (cached) return cached;
        if (active.has(value)) fail(expression, "A sequence cannot contain itself.");
        const object = typeof value === "object" && value !== null;
        if (object) active.add(value);
        const result: T[] = [];
        const call = callIn(value);
        const children = itemsOf(expression) ?? (call?.kind === "sequence" ? argsOf(call) : undefined);
        if (children) {
          for (const child of children) {
            result.push(...visit(child));
            if (result.length > limit) fail(expression, `This action supports at most ${limit} updates.`);
          }
        } else if (call) {
          result.push(read(call));
        } else {
          fail(expression, "An action must be a static field action, action array, or sequence.");
        }
        if (object) {
          active.delete(value);
          memo.set(value, result);
        }
        return result;
      }

      return visit(input);
    }

    function readGuards(dependency: Expr): Call[] {
      const guards: Call[] = [];
      const activeGuards = new Set<unknown>();
      const visit = (expression: Expr): void => {
        const value = expression.value;
        // `c ? a : b` written as the guard reads as a condition the device tests; it runs to one of them at definition time,
        // so refuse it here. Through a const it is a choice the definition makes (game-build.md#running-the-definition).
        // `&&`, `||` and `??` between framework values are refused anywhere, by type (definition.ts).
        if (ts.isConditionalExpression(nodeOf(expression))) fail(expression, "Device classes support only static expressions.");
        if (activeGuards.has(value)) fail(expression, "A predicate conjunction cannot contain itself.");
        if (typeof value === "object" && value !== null) activeGuards.add(value);
        const call = callIn(value);
        if (call?.kind === "all") {
          if (!call.args.length) fail(call, "A predicate conjunction requires at least one dependency.");
          for (const child of argsOf(call)) visit(child);
        } else {
          if (!call || !guardKinds.includes(call.kind)) {
            fail(call ?? expression, "An event dependency must be a field atLeast or atMost predicate, a recorded read or LVar " +
              "threshold, heardWithin, present, absent, elapsed, due, or an all conjunction.");
          }
          guards.push(call);
          if (guards.length > maxEntries) fail(expression, `At most ${maxEntries} predicates are supported per event.`);
        }
        activeGuards.delete(value);
      };
      visit(dependency);
      return guards;
    }

    // The LVar target, and slot for a KeyedCounter, an LVar threshold tests.
    function lvarThreshold(call: Call, captures: Binding | undefined, context: Context): { code: number; slot?: Operand } {
      const at = callIn(call.owner, "KeyedCounterField.at");
      const code = targetCode(at ? at.owner : call.owner);
      const target = code === undefined ? undefined : game.targets[code - 1];
      if (!target || target.scope !== "environment") fail(call, "Test an environment field of the root class.");
      if (target.kind === "keyed" && !at) fail(call, "Test one slot of a KeyedCounter: field.at(slot).atLeast(x).");
      return { code: code!, ...(at ? { slot: keyedSlot(argOf(at, 0), target, captures, context) } : {}) };
    }

    function predicates(
      guards: readonly Call[], captures: Binding | undefined, context: Context, prefix: string, due?: number,
    ): number[] {
      return guards.map((guard, index) => {
        const name = `${prefix}${guards.length > 1 ? index + 1 : ""}`;
        const kind = guard.kind;
        const push = (predicate: Omit<Predicate, "name">) => {
          game.predicates.push({ name, ...predicate });
          return game.predicates.length;
        };
        if (kind === "elapsed" || kind === "due") {
          if (context !== "event" && context !== "root") fail(guard, `${kind}() guards only events, not reactions or request rules.`);
          return kind === "elapsed"
            ? push({ source: "time", code: 0, value: milliseconds(argOf(guard, 0)) })
            : push({ source: "due", code: due!, value: 0 });
        }
        if (kind === "ObservedValue.atLeast") {
          const slot = captureSlot(ownerOf(guard), captures);
          if (!slot.descriptor.observe) fail(guard, "Only recorded reads support atLeast.");
          return push({ source: "capture", code: slot.descriptor.code, ...operand(argOf(guard, 0), captures) });
        }
        if (kind === "present" || kind === "absent") {
          if (!captures?.neighbor || callOf(argOf(guard, 0)?.value) !== captures.call) {
            fail(guard, `${kind}() tests the neighbor binding registered on this event.`);
          }
          const owner = captures.slots.get("id")!.descriptor.code;
          if (kind === "absent") return push({ source: "absent", code: owner, value: 0 });
          captures.neighbor.present = true;
          return push({ source: "capture", code: owner, value: 1 });
        }
        if (kind === "Stale.heardWithin") {
          const slot = captureSlot(ownerOf(guard), captures);
          const time = heardSlot(captures!, slot, guard);
          return push({ source: "heard", code: time.descriptor.code, value: milliseconds(argOf(guard, 0)) });
        }
        if (kind === "LvarThreshold.atLeast") {
          if (context === "reaction") fail(guard, "A reaction's guard cannot test an LVar: a timeline event's replay records no read.");
          if (context === "transaction") fail(guard, "A transaction's rules read only their own class's fields, its physical state and the transaction's data.");
          if (context === "event") partialOnly.push({ node: nodeOf(guard), what: "an LVar threshold guard", local: true });
          const { code, slot } = lvarThreshold(guard, captures, context);
          return push({ source: "lvar", code, ...operand(argOf(guard, 0), captures), ...(slot ? { slot } : {}) });
        }
        // A container's element or size, tested as a number or device field is, or whether it holds a value.
        const has = kind === "ContainerField.has" && ownContainer(guard);
        const read = has ? { container: has.code, device: has.container.device, position: undefined } : containerElement(ownerOf(guard));
        if (read) {
          return push({ source: "container", code: read.container!, index: read.position, test: containerTests[kind],
            ...read.device ? deviceId(argOf(guard, 0), captures) : operand(argOf(guard, 0), captures) });
        }
        if (kind.startsWith("DeviceField.")) {
          const code = deviceCode(guard.owner);
          if (code === undefined) {
            refuseForeign(guard, ownerOf(guard), "read");
            fail(guard, "Test a device field of this device class.");
          }
          if (kind === "DeviceField.present") return push({ source: "differs", code, value: 0 });
          if (kind === "DeviceField.absent") return push({ source: "equal", code, value: 0 });
          return push({ source: kind === "DeviceField.is" ? "equal" : "differs", code, ...deviceId(argOf(guard, 0), captures) });
        }
        const guardOwner = ownerOf(guard);
        const polled = physicalSlot(guardOwner, captures);
        // Equality of a number field of this class, as a device field's (tet/docs/state-layout.md).
        if (kind === "ReadableU32Field.is" || kind === "ReadableU32Field.isNot") {
          const code = polled ? undefined : scalarCode(guardOwner.value);
          if (code === undefined) fail(guard, `${kind.slice("ReadableU32Field.".length)} tests a number field of this device class.`);
          return push({ source: kind === "ReadableU32Field.is" ? "equal" : "differs", code, ...operand(argOf(guard, 0), captures) });
        }
        if (polled) {
          // A physical value is fixed in the event's record, so an upper bound holds as firmly as a lower one.
          return push({ source: kind === "ReadableU32Field.atMost" ? "captureAtMost" : "capture", code: polled.descriptor.code,
            ...operand(argOf(guard, 0), captures) });
        }
        const guardField = scalarCode(guardOwner.value);
        if (guardField === undefined) {
          refuseForeign(guard, guardOwner, "read");
          if (targetCode(guardOwner.value) !== undefined)
            fail(guard, "Tentative event dependencies currently require scalar fields.");
          fail(guard, "Test a numeric scalar field on this device class.");
        }
        return push({ source: kind === "ReadableU32Field.atMost" ? "atMost" : "field", code: guardField,
          ...operand(argOf(guard, 0), captures) });
      });
    }

    // `{ name: operand }` naming every capture of a request or timeline event, in capture-name order.
    function argumentsOf(input: Expr | undefined, names: readonly Capture[], captures: Binding | undefined, label: string): Operand[] {
      const values = entriesOf(input);
      if (!values) fail(input, `Give the ${label} as a static object.`);
      for (const key of values.keys()) {
        if (!names.some(item => item.name === key)) fail(values.get(key), `The ${label} has no "${key}".`);
      }
      return names.flatMap(item => {
        const value = values.get(item.name);
        if (!value) fail(input, `The ${label} needs "${item.name}".`);
        if (!item.list) return [operand(value, captures)];
        // A list: an array of operands of its length, or a captured list of the same length.
        const elements = itemsOf(value)?.map(element => operand(element, captures))
          ?? (() => {
            const slot = captureSlot(value, captures);
            if (!slot.list) fail(value, `"${item.name}" is a list: give an array or a captured list.`);
            return Array.from({ length: slot.descriptor.count }, (_, element) => ({ value: 0, capture: slot.descriptor.code, element }));
          })();
        if (elements.length !== item.count) fail(value, `"${item.name}" holds ${item.count} values; this gives ${elements.length}.`);
        return elements;
      });
    }

    // One action of a device event, a reaction or a root rule.
    function readAction(call: Call, captures: Binding | undefined, context: Context): Action {
      const kind = call.kind;
      const contribution = (target: Target["kind"], read: () => Omit<Action, "code" | "kind">): Action => {
        const code = contributionCode(call, target);
        if (!onRoot(context)) partialOnly.push({ node: nodeOf(call), what: "a contribution inside a guarded or reacting action", local: true });
        return { code, kind: "contribute", ...read() };
      };
      switch (kind) {
        case "DeviceClass.schedule": case "DeviceClass.cancel": {
          // A reaction schedules from the game time its device records in the L record.
          if (context === "rule") fail(call, "Request rules do not schedule events.");
          if (context === "transaction") fail(call, "A transaction's rules do not schedule or cancel events.");
          if (call.owner !== definition) fail(call, "Schedule events of this device class.");
          const target = nameOf(argOf(call, 0), "scheduled event name");
          const code = dueFields.get(target);
          if (code === undefined) {
            fail(argOf(call, 0), `Event "${target}" is not a scheduled event of this class; guard it with due().`);
          }
          scheduled.add(target);
          if (kind === "DeviceClass.cancel") return { code, kind: "set", value: 0 };
          // A delay is a literal or a setup value of this class (an info field), whose declared minimum bounds it.
          const field = scalarCode(argOf(call, 1)?.value);
          const info = field === undefined ? undefined : game.fields[field - 1];
          if (info && info.section !== "info") fail(argOf(call, 1), "A schedule delay is a literal or an info field of this class.");
          const delay = info ? info.min ?? 0 : milliseconds(argOf(call, 1));
          if (delay < minScheduleDelay) {
            fail(argOf(call, 1), `A schedule delay must be at least ${minScheduleDelay} ms${info ? ": declare the info field's min so" : ""}.`);
          }
          return info ? { code, kind: "schedule", value: 0, valueField: field } : { code, kind: "schedule", value: delay };
        }
        case "FlagField.raise": return contribution("flag", () => ({ value: 1 }));
        case "GCounterField.add": return contribution("counter", () => operand(argOf(call, 0), captures));
        case "MaxField.max": return contribution("max", () => operand(argOf(call, 0), captures));
        case "KeyedCounterField.add": {
          const code = contributionCode(call, "keyed");
          const slot = keyedSlot(argOf(call, 0), game.targets[code - 1], captures, context);
          return { code, kind: "contribute", ...operand(argOf(call, 1), captures), slot };
        }
        case "Request.send": {
          if (onRoot(context)) fail(call, "Events and reactions of non-root classes send requests; the root class does not.");
          if (context === "transaction") fail(call, "A transaction's rules send no requests: a settling step cannot wait for room in the outbox.");
          partialOnly.push({ node: nodeOf(call), what: "sending a request" });
          const request = declared(requests, ownerOf(call), "request");
          return { code: request.code, kind: "send", value: 0, args: argumentsOf(argOf(call, 0), request.captures, captures, "request data") };
        }
        case "Transaction.start": {
          if (context !== "event") {
            fail(call, "Only events of a transaction's initiator class start it: not reactions, the root's rules or a transaction's rules.");
          }
          const tx = transactions.find(item => item.call === callOf(call.owner));
          if (!tx) fail(call, "Use a transaction declared with transaction(name, options).");
          if (tx.initiator !== definition) {
            fail(call, `Transaction "${tx.name}" is started by class "${className(tx.initiator)}", its initiator.`);
          }
          if (call.args.length < 1 || call.args.length > 2) fail(call, "start takes a neighbor binding and optional data.");
          if (!captures?.neighbor || callOf(argOf(call, 0)?.value) !== captures.call) {
            fail(argOf(call, 0), "start takes the neighbor binding registered on this event.");
          }
          const owner = captures.slots.get("id")!.descriptor;
          const responder = games.find(item => item.definition === tx.responder)!.game;
          if (owner.observe!.code !== responder.classInfo!.code - 1) {
            fail(argOf(call, 0), `Transaction "${tx.name}" is between ${className(tx.initiator)} and ${responder.classInfo!.name}: bind a ${responder.classInfo!.name}.`);
          }
          const args = tx.data.length || argOf(call, 1) ? argumentsOf(argOf(call, 1), tx.data, captures, "transaction data") : [];
          return { code: tx.code, kind: "start", value: 0, capture: owner.code, args };
        }
        case "TimelineEvent.push": {
          if (!onRoot(context)) fail(call, "Only the root class's events and request rules push timeline events.");
          const note = declared(timelineEvents, ownerOf(call), "timeline event").timelineEvent;
          return { code: note.code, kind: "push", value: 0, args: argumentsOf(argOf(call, 0), note.data, captures, "timeline event data") };
        }
      }
      if (kind.startsWith("ListField.") || kind === "ArrayField.set") {
        const { code, container } = ownContainer(call);
        const element = (input: Expr | undefined) => {
          if (!input) fail(call, "Give the element.");
          return container.device ? deviceId(input, captures) : operand(input, captures);
        };
        if (kind.endsWith(".append")) return { code, kind: "append", ...element(argOf(call, 0)) };
        if (kind.endsWith(".pop") || kind.endsWith(".clear")) return { code, kind: kind.endsWith(".pop") ? "pop" : "clear", value: 0 };
        const index = u32(argOf(call, 0), "element index", 0, container.capacity - 1);
        return { code, kind: "put", index, ...element(argOf(call, 1)) };
      }
      if (kind === "DeviceField.set" || kind === "DeviceField.clear") {
        const code = deviceCode(call.owner);
        if (code === undefined || game.fields[code - 1].section !== "state") {
          refuseForeign(call, ownerOf(call), "write");
          fail(call, "Update a device field in this device class's state.");
        }
        return kind === "DeviceField.clear" ? { code, kind: "set", value: 0 } : { code, kind: "set", ...deviceId(argOf(call, 0), captures) };
      }
      const code = updateCode(call);
      const value = argOf(call, 0);
      if (!value) fail(call, "A field update requires an operand.");
      switch (kind) {
        case "U32Field.set": return { code, kind: "set", ...operand(value, captures) };
        case "U32Field.add": return { code, kind: "add", ...operand(value, captures) };
        case "U32Field.subtract": return { code, kind: "subtract", ...operand(value, captures) };
        case "U32Field.subtractClamped": return { code, kind: "subtractClamped", ...operand(value, captures) };
        case "U32Field.addClamped": return { code, kind: "addClamped", ...operand(value, captures) };
        default: fail(call, "Use a u32 field set, add, subtract, subtractClamped or addClamped action, schedule, or cancel.");
      }
    }

    const isBinding = (input: Expr | undefined) => {
      const kind = callIn(input?.value)?.kind;
      return kind === "random.capture" || kind === "event.capture" || kind === "neighbor";
    };
    // registerEvent(name, [captures], [guard], action, [merge]): the merge, when present, makes the package full.
    // onEnter and onLeave(name, binding, [guard], action): a neighbor causes them.
    // tick(name, period, [captures], guard, action, [options]): the runtime makes it every period.
    function shape(event: Call): {
      captures?: Expr; dependency?: Expr; action: Expr; merge?: Expr;
      encounter?: "enter" | "leave"; tick?: { period: Expr; options?: Expr };
    } {
      const args = argsOf(event).slice(1);
      const kind = event.kind;
      if (kind === "DeviceClass.tick") {
        const [period, ...rest] = args;
        const bound = rest.length > 0 && isBinding(rest[0]);
        const [captures, dependency, action, options] = bound ? rest : [undefined, ...rest];
        if (!period || rest.length < (bound ? 3 : 2) || rest.length > (bound ? 4 : 3)) {
          fail(event, "tick requires a name, a period, optional captures, a guard, an action and optional options.");
        }
        return { captures, dependency, action: action!, tick: { period, options } };
      }
      if (kind === "DeviceClass.onEnter" || kind === "DeviceClass.onLeave") {
        const encounter = kind === "DeviceClass.onEnter" ? "enter" : "leave";
        const method = encounter === "enter" ? "onEnter" : "onLeave";
        if (args.length < 2 || args.length > 3) fail(event, `${method} requires a name, a neighbor binding, an optional guard and an action.`);
        if (!callIn(args[0].value, "neighbor")) {
          fail(args[0], `Give ${method} a neighbor binding: neighbor(cls, options).`);
        }
        return args.length === 2 ? { captures: args[0], action: args[1], encounter }
          : { captures: args[0], dependency: args[1], action: args[2], encounter };
      }
      switch (args.length) {
        case 1: return { action: args[0] };
        case 2: return isBinding(args[0]) ? { captures: args[0], action: args[1] } : { dependency: args[0], action: args[1] };
        case 3: return isBinding(args[0])
          ? { captures: args[0], dependency: args[1], action: args[2] }
          : { dependency: args[0], action: args[1], merge: args[2] };
        case 4: return { captures: args[0], dependency: args[1], action: args[2], merge: args[3] };
        default: fail(event, "Unsupported event registration.");
      }
    }

    // A stable event: one Flag raise or GCounter add of a literal, unguarded; it lowers to a contribution.
    function stableContribution(action: Expr): { code: number; value: number } | undefined {
      const calls = flatten(action, call => call, maxElements);
      if (calls.length !== 1) return;
      const [call] = calls;
      const kind = call.kind;
      if (kind === "FlagField.raise") return { code: contributionCode(call, "flag"), value: 1 };
      if (kind === "GCounterField.add" && literalOf(argOf(call, 0)) !== undefined) {
        return { code: contributionCode(call, "counter"), value: u32(argOf(call, 0), "counter contribution", 1) };
      }
    }

    /**
     * A tick's period (at least `minTickPeriod`) and merge bound: `maxMerge` from its period through the longer of the
     * period and `defaultMaxMerge`, which is the default. A tick is the class's own: no guest or root class has one.
     */
    function tickTiming(name: string, event: Call, input: { period: Expr; options?: Expr }) {
      if (game.guest) fail(event, "A guest class has no ticks: it runs only during a visit, on its host.");
      if (definition === rootDefinition) fail(event, "Ticks on the root class are not built.");
      const period = milliseconds(input.period);
      if (period < minTickPeriod) fail(input.period, `A tick's period must be at least ${minTickPeriod} ms.`);
      const longest = Math.max(period, defaultMaxMerge);
      const bound = input.options && properties(input.options, ["maxMerge"], "tick options").get("maxMerge");
      const maxMerge = bound ? milliseconds(bound) : longest;
      if (maxMerge < period || maxMerge > longest) {
        fail(bound, `A tick's maxMerge must be from its period (${period} ms) through ${longest} ms.`);
      }
      return { period, maxMerge };
    }

    const names = [...events.keys()].sort();
    const shapes = new Map(names.map(name => [name, shape(events.get(name)!)]));
    const dependencies = new Map(names.flatMap(name => {
      const { dependency } = shapes.get(name)!;
      return dependency ? [[name, { dependency, guards: readGuards(dependency) }] as const] : [];
    }));

    // A scheduled event keeps its pending due game time in a scalar state field of its own, after the declared
    // fields, so replay, checkpoints and recovery carry it like any state. 0 means nothing is pending.
    const dueFields = new Map<string, number>();
    let nextFieldCode = Math.max(0, ...[...game.fields, ...game.targets].map(item => item.fieldCode ?? 0));
    for (const name of names) {
      const uses = dependencies.get(name)?.guards.filter(guard => guard.kind === "due") ?? [];
      if (uses.length > 1) fail(uses[1], "An event uses due() at most once.");
      if (!uses.length) continue;
      // Field names a designer declares cannot contain "__", so this name never collides with a declared one.
      game.fields.push({
        name: `${name}__due`, scope: "local", section: "state", initializer: { kind: "literal", value: 0 },
        ownerClass: game.classInfo!.code, fieldCode: ++nextFieldCode, codecKind: "number", min: 0, max: maxU32, value: 0,
      });
      if (game.fields.length > maxEntries) {
        fail(uses[0], `At most ${maxEntries} scalar fields are supported per class, due times of scheduled events included.`);
      }
      dueFields.set(name, game.fields.length);
    }
    const scheduled = new Set<string>();

    // The root class's own events (organizer inputs) run on the root, where its state has one writer.
    const eventContext: Context = definition === rootDefinition ? "root" : "event";
    for (const name of names) {
      const event = events.get(name)!;
      const { captures: capturesNode, dependency, action, merge, encounter, tick: tickNode } = shapes.get(name)!;
      // The card decides what a visit does, in its onEnter; it has no onLeave.
      if (encounter === "leave" && game.guest) {
        fail(event, "A guest class has no onLeave: its onEnter decides the visit, and starts a transaction to change its host.");
      }
      // An onLeave sees only the neighbor's id, so it cannot trade with it.
      if (encounter === "leave") {
        const start = flatten(action, call => call, maxElements).find(call => call.kind === "Transaction.start");
        if (start) fail(start, "onLeave sees only the neighbor's id: start a transaction with it in onEnter.", leaveReadCode);
      }
      const tick = tickNode && tickTiming(name, event, tickNode);
      if (!capturesNode && !dependency && !merge) {
        const stable = stableContribution(action);
        if (stable) {
          game.operations.push({ name, predicate: 0, apply: [], reconcile: [], contribution: stable, sourceNode: nodeOf(event) });
          continue;
        }
      }
      if (eventContext === "root") {
        // Root state is not a history in either kind of game: nothing is merged later.
        if (merge) fail(merge, "The root class's events take no merge: its state has one writer, the root.");
      } else if (merge && game.guest) {
        fail(merge, "A guest's event takes no merge action: a visit is final on the card, and nothing replays it.");
      } else if (merge) {
        fullOnly.push({ node: nodeOf(merge), what: `the merge action of event "${name}"`, why: "a game with a partial root refuses an input at once, so nothing is merged later" });
      } else unmerged.push({ node: nodeOf(event), name, game, tick: !!tickNode, encounter: !!encounter });
      // Without captures an event still gets a binding of its own, which holds the physical values it reads.
      const captures: Binding = capturesNode ? binding(capturesNode, encounter) : { call: event, slots: new Map() };
      const { guards } = dependencies.get(name) ?? { guards: [] };
      const due = dueFields.get(name);
      if (encounter && due !== undefined) fail(dependency, `Event "${name}" is made when a neighbor enters or leaves; it cannot be scheduled.`);
      if (tick && due !== undefined) fail(dependency, `Tick "${name}" fires every period; it cannot also be scheduled with due().`);
      // The device adapter supplies every recorded value but the reads.
      const adapterWords = [...captures?.slots.values() ?? []]
        .some(slot => slot.descriptor.payloadWord && !slot.descriptor.observe);
      if (due !== undefined && adapterWords) {
        fail(dependency, `Scheduled event "${name}" cannot record inputs: its device submits it without a device adapter.`);
      }
      if (tick && adapterWords) {
        fail(capturesNode, `Tick "${name}" cannot record inputs: the runtime makes it without a device adapter.`);
      }
      const predicateCodes = predicates(guards, captures, eventContext, `${name}Dependency`, due);
      // A scheduled event consumes its pending time before its own actions, which may schedule it again.
      // The merge leaves it: a replay that fails the guard must not drop a time scheduled since.
      const authored = flatten(action, call => readAction(call, captures, eventContext), maxElements);
      if (authored.filter(item => item.kind === "push").length > 1) {
        fail(action, `Event "${name}" pushes at most one timeline event.`);
      }
      // A transaction's start is native: its legs are reserved after the action, so it is no update of the action.
      const starts = authored.filter(item => item.kind === "start");
      if (starts.length > 1) fail(action, `Event "${name}" starts at most one transaction.`);
      const updates = authored.filter(item => item.kind !== "start");
      const apply: Action[] = [...due !== undefined ? [{ code: due, kind: "set" as const, value: 0 }] : [], ...updates];
      // A bound neighbor's values and owner are 0 or minimums when none is bound: an action using them must not run then.
      if (captures?.neighbor && !encounter && !captures.neighbor.present) {
        const bound = new Set([...captures.slots.values()].map(slot => slot.descriptor)
          .filter(item => item.observe?.kind === "neighbor" || item.observe?.kind === "neighborValue").map(item => item.code));
        const uses = (item: Operand | undefined) => item?.capture !== undefined && bound.has(item.capture);
        if (authored.some(item => uses(item) || uses(item.slot) || item.args?.some(uses))) {
          fail(action, `Event "${name}" acts on its bound neighbor: its guard must test present(n).`);
        }
      }
      // Without a merge (a game with a partial root) nothing is merged later; under today's solo runtime a partial-root package never runs
      // its merge, so the event's own action stands in for it.
      const reconcile = merge ? flatten(merge, call => readAction(call, captures, eventContext), maxElements) : updates;
      if (merge) merges.push({ node: nodeOf(merge), name });
      // Timers, due() and schedule() read the event's recorded game time, the payload word after the inputs; a start
      // counts its give-up time from it.
      const timed = guards.some(guard => ["elapsed", "due", "Stale.heardWithin"].includes(guard.kind)) ||
        [...apply, ...reconcile].some(item => item.kind === "schedule") || starts.length > 0;
      const node = nodeOf(dependency ?? event);
      game.operations.push({
        name, predicate: predicateCodes[0] ?? 0,
        ...(predicateCodes.length > 1 ? { predicates: predicateCodes } : {}),
        sourceNode: node,
        apply,
        reconcile,
        captures: capturesNode || captures.slots.size ? [...captures.slots.values()].map(slot => slot.descriptor) : undefined,
        rejectOnSubmit: true,
        ...(timed ? { timed } : {}),
        ...(due !== undefined ? { due } : {}),
        ...(encounter ? { encounter } : {}),
        ...(tick ? { tick } : {}),
        ...(starts.length ? { start: { code: starts[0].code, owner: starts[0].capture!, args: starts[0].args ?? [] } } : {}),
      });
    }


    // The root class's request rules.
    for (const request of requests.filter(item => item.call.owner === definition)) {
      const captures: Binding = {
        call: request.binding, slots: new Map(request.captures.map(item => [item.name, { list: !!item.list, descriptor: item }])),
      };
      const [, , third, fourth] = argsOf(request.call);
      const guards = fourth ? readGuards(third) : [];
      const predicateCodes = predicates(guards, captures, "rule", `${request.name}Request`);
      const apply = flatten(fourth ?? third, call => readAction(call, captures, "rule"), maxElements);
      const pushes = apply.filter(item => item.kind === "push");
      if (pushes.length > 1) fail(fourth ?? third, `Request "${request.name}" pushes at most one timeline event per rule.`);
      (game.requests ??= []).push({
        name: request.name, code: request.code, captures: request.captures, predicates: predicateCodes, apply,
        sourceNode: nodeOf(request.call),
      });
    }

    // This device class's reactions, one per timeline event.
    for (const call of reactionCalls.filter(item => item.owner === definition)) {
      const { call: noteCall, timelineEvent } = declared(timelineEvents, argOf(call, 0), "timeline event");
      if (game.reactions?.some(item => item.timelineEvent === timelineEvent.code)) {
        fail(call, `Class "${game.classInfo!.name}" already reacts to "${timelineEvent.name}".`);
      }
      const captures: Binding = {
        call: noteCall, slots: new Map(timelineEvent.data.map(item => [item.name, { list: !!item.list, descriptor: item }])),
        matches: ref => !!ref.data && callOf(ref.binding) === noteCall,
      };
      const [, second, third] = argsOf(call);
      const guards = third ? readGuards(second) : [];
      const predicateCodes = predicates(guards, captures, "reaction", `${timelineEvent.name}Reaction`);
      const apply = flatten(third ?? second, item => readAction(item, captures, "reaction"), maxElements);
      const timed = apply.some(item => item.kind === "schedule");
      const physical = [...captures.slots.values()].map(slot => slot.descriptor).filter(item => item.observe?.kind === "physical");
      (game.reactions ??= []).push({ timelineEvent: timelineEvent.code, predicates: predicateCodes, apply, sourceNode: nodeOf(call),
        ...(timed ? { timed } : {}), ...(physical.length ? { physical } : {}) });
    }

    // This class's parts in transactions, by code: the responder's rule, the initiator's onSettled and onFailed.
    for (const tx of transactions.filter(item => item.initiator === definition || item.responder === definition)) {
      const role = tx.initiator === definition ? "initiator" : "responder";
      const other = games.find(item => item.definition === (role === "initiator" ? tx.responder : tx.initiator))!.game;
      const rule = (input: Call | undefined, label: string, physical: boolean) => {
        const captures: Binding = {
          call: tx.call, slots: new Map(tx.data.map(item => [item.name, { list: false, descriptor: { ...item } }])),
          matches: ref => !!ref.data && callOf(ref.binding) === tx.call,
        };
        const args = input ? argsOf(input) : [];
        const guardNode = args.length === 2 || (args.length === 1 && isPredicate(args[0])) ? args[0] : undefined;
        const actionNode = args.length === 2 ? args[1] : args.length === 1 && !guardNode ? args[0] : undefined;
        const predicateCodes = guardNode ? predicates(readGuards(guardNode), captures, "transaction", `${tx.name}${label}`) : [];
        const apply = actionNode ? flatten(actionNode, item => readAction(item, captures, "transaction"), maxElements) : [];
        const writes = ["add", "subtract", "subtractClamped", "addClamped", "set"];
        if (apply.some(item => writes.includes(item.kind) && game.fields[item.code - 1]?.scope === "global")) {
          fail(input, "A transaction's rules write local fields only: a global write there is refused for now.");
        }
        const polled = [...captures.slots.values()].map(slot => slot.descriptor).filter(item => item.observe?.kind === "physical");
        if (polled.length && !physical) fail(input, "onSettled and onFailed read no physical state: the outcome arrives by radio, not by an event.");
        return { predicates: predicateCodes, apply, ...(polled.length ? { physical: polled } : {}) };
      };
      const legs = tx.legs.map(leg => {
        const side = leg.from.owner === definition ? leg.from : leg.to;
        return { field: game.fields.indexOf(side.field), amount: leg.amount, gives: side === leg.from,
          ...(leg.datum ? { datum: leg.datum } : {}), ...(leg.upTo ? { upTo: true } : {}) };
      });
      const part: TransactionRole = {
        name: tx.name, code: tx.code, role, onPart: tx.onPart, giveUpAfter: tx.giveUpAfter, counterpart: other.classInfo!.code - 1,
        legs, data: tx.data, sourceNode: nodeOf(tx.call),
      };
      if (role === "responder") part.respond = rule(tx.respond, "Respond", true);
      if (role === "initiator" && tx.settled) part.settled = { apply: rule(tx.settled, "Settled", false).apply };
      if (role === "initiator" && tx.failed) part.failed = { apply: rule(tx.failed, "Failed", false).apply };
      (game.transactions ??= []).push(part);
    }

    // Events and reactions may schedule a due() event.
    for (const name of dueFields.keys()) {
      if (!scheduled.has(name)) fail(dependencies.get(name)!.dependency, `Event "${name}" uses due() but no event or reaction schedules it.`);
    }
  }

  // Merge actions and events without one, judged once the package's kind and remoteReconciliation are known.
  const merges: { node: ts.Node; name: string }[] = [];

  const unmerged: { node: ts.Node; name: string; game: GameModel; tick: boolean; encounter: boolean }[] = [];
  const globalReads: Call[] = [];
  const lowered = games.map(({ definition, game }) => {
    game.package = metadata;
    // Only the singleton's row supplies environment keys; other classes never see them.
    const reads = [...game.fields, ...game.targets]
      .filter(field => field.scope !== "environment" || game.classInfo!.singleton)
      .flatMap(field => field.initializer?.kind === "bundle" ? [field.initializer.key] : []);
    game.requiredKeys = [...new Set(reads)].sort((a, b) => a - b);
    // A guest has no radio: it never sees environment fields, so a guest class carries only its own.
    game.targets = [...game.guest ? [] : environmentTargets,
      ...game.targets.filter(target => target.scope !== "environment")];
    if (game.targets.length > maxEntries) fail(callOf(definition), `At most ${maxEntries} visible monotonic fields are supported.`);
    lowerEvents(definition, game);
    return game;
  });

  // One owner per relationship: the class whose onEnter, onLeave or tick binds another owns their
  // relationship, so the other binds it back in none of them; a class meeting its own class runs both sides.
  const owns = (item: Operation) => !item.encounter && !item.tick ? []
    : (item.captures ?? []).flatMap(slot => slot.observe?.kind === "neighbor" ? [slot.observe.code] : []);
  for (const [code, game] of lowered.entries()) {
    for (const item of game.operations) {
      const other = owns(item).find(other => other !== code && lowered[other].operations.some(back => owns(back).includes(code)));
      if (other !== undefined) fail(item.sourceNode, `Classes "${game.classInfo!.name}" and "${lowered[other].classInfo!.name}" ` +
        "both bind each other in onEnter, onLeave or a tick: one class owns their relationship, and starts a transaction when both sides change.");
    }
  }

  markAdvertised(lowered);

  // The package's root byte follows its kind: a game with a partial root is built for the partial-root runtime (ABI 2) and a game with a full root asks
  // for a full root (tet/docs/partial-root-games.md step 7).
  metadata.kind = classify();
  for (const game of lowered) game.requiredRoot = metadata.kind;
  if (metadata.kind === "full") reconciliationRules();
  // In the default mode of a full root every record travels to the root as one uplink event.
  const uploaded = metadata.kind === "full" && (reconciliation ?? "never") === "never";
  for (const problem of frameProblems(lowered, metadata.kind, uploaded)) {
    report(problem.node ?? exportNode, problem.code ?? frameSizeCode, problem.message, ts.DiagnosticCategory.Error);
  }
  // Only a full root in the default mode holds every device's state to check them against.
  const invariants = invariantBundle({
    definition, fail,
    classes: games.map(({ definition, game }) =>
      ({ definition, name: game.classInfo!.name, fields: game.fields, guest: !!game.guest })),
  }, invariantCalls, invariantsNode);
  if (invariants && uploaded) metadata.invariants = invariants;
  else if (invariants) {
    report(nodeOf(invariantsNode ?? invariantCalls[0]), invariantCode, metadata.kind === "partial"
      ? "A game with a partial root does not check its invariants: only a full root holds every device's state. They are left out of the package."
      : 'Under remoteReconciliation: "always" the root does not check invariants; they are left out of the package.',
    ts.DiagnosticCategory.Warning);
  }
  return lowered;

  /**
   * What a full root may reconcile (tet/docs/neighborhood-interactions.md#remote-reconciliation). Under `"never"` each
   * device is the only writer of its fields and the root judges nothing, so an event takes no merge action
   * (tet/docs/commitment-engine.md). Under `"always"` the root replays whole events,
   * local writes included, so every guarded event keeps its merge action, as before, but a tick or an encounter
   * (onEnter, onLeave): a refused one does nothing.
   */
  function reconciliationRules(): void {
    const error = ts.DiagnosticCategory.Error;
    const setting = reconciliation ?? "never";
    if (globalReads.length && (metadata.timelineEvents?.length ?? 0) > 0) {
      report(nodeOf(globalReads[0]), reconciliationCode, "observe.global reads a singleton device's published value; this package's singleton is " +
        "its root class, whose state is the root's own play and is not published.", error);
    }
    // Without a merge action nothing runs when the root drops the event's global writes, or refuses a tick's firing or an
    // encounter.
    // A guest's event is final on the card under either setting: no root replays it (guests.md#guests-under-always).
    for (const { node, name, game, tick, encounter } of unmerged) {
      if (setting === "always" && !tick && !encounter && !game.guest) {
        report(node, 1003, `Event "${name}" without a merge action needs remoteReconciliation: "never" or a game with a partial root: ` +
          'under remoteReconciliation: "always" the root replays whole events, and a refused one needs a merge action.', error);
        continue;
      }
      const operation = game.operations.find(item => item.name === name);
      if (operation) operation.reconcile = [];
    }
    // Under "always" the root replays whole events in Bayou histories, which hold no transaction (D16).
    const transaction = lowered.flatMap(game => game.transactions ?? [])[0];
    if (transaction && setting === "always") {
      report(transaction.sourceNode ?? exportNode, reconciliationCode, `Transaction "${transaction.name}" needs ` +
        'remoteReconciliation: "never": under "always" the root replays whole events in histories, which hold no transaction.', error);
    }
    if (setting === "always") return;
    // Each device is the only writer of its fields, so the root never judges an event and a merge action never runs
    // (tet/docs/commitment-engine.md). Stage 7 of its plan deletes the merge argument with "always".
    for (const { node, name } of merges) {
      report(node, reconciliationCode, `Event "${name}" takes no merge action under remoteReconciliation: "never": ` +
        "each device is the only writer of its fields, and the root never judges an event.", error);
    }
  }

  function report(node: ts.Node, code: number, messageText: string, category: ts.DiagnosticCategory): void {
    diagnostics.push({ file: node.getSourceFile(), start: node.getStart(), length: node.getWidth(), code, source: "GAME", category, messageText });
  }

  // Partial or full: declared, or derived from the first construct a game with a partial root cannot have (in source order).
  function classify(): "partial" | "full" {
    const order = (a: Construct, b: Construct) => {
      const fa = a.node.getSourceFile().fileName;
      const fb = b.node.getSourceFile().fileName;
      return fa !== fb ? (fa < fb ? -1 : 1) : a.node.getStart() - b.node.getStart();
    };
    fullOnly.sort(order);
    partialOnly.sort(order);
    const error = ts.DiagnosticCategory.Error;
    if (declaredRoot === "partial") {
      for (const item of fullOnly) {
        report(item.node, scopeRuleCode, `A game with a partial root cannot have ${item.what}: ${item.why}.`, error);
      }
      return "partial";
    }
    // The default mode plays every device in LocalPlay, which runs the `local` constructs under a full root too.
    const refused = (item: Construct) => !item.local || reconciliation === "always";
    const where = (item: Construct) => item.local ? 'a game with a partial root or remoteReconciliation: "never"' : "a game with a partial root";
    if (declaredRoot === "full") {
      for (const item of partialOnly.filter(refused)) {
        report(item.node, 1003, `${capitalized(item.what)} needs ${where(item)}; this package declares root: "full"` +
          `${item.local ? ' and remoteReconciliation: "always"' : ""}.`, error);
      }
      return "full";
    }
    const first = fullOnly[0];
    if (!first) {
      report(exportNode, derivedRootCode, "This package is a game with a partial root: every construct is allowed under a partial root.",
        ts.DiagnosticCategory.Message);
      return "partial";
    }
    report(first.node, derivedRootCode, `This package is a game with a full root: it has ${first.what}, which a game with a partial root cannot ` +
      `have (${first.why}).`, ts.DiagnosticCategory.Message);
    for (const item of partialOnly.filter(refused)) {
      report(item.node, 1003, `${capitalized(item.what)} needs ${where(item)}, but ${first.what} makes this package full-root.`, error);
    }
    return "full";
  }
}

type FieldRef = Extract<Ref, { kind: "field" }>;

/** The kinds of the calls that make an action. */
const actionKinds = new Set(["U32Field.set", "U32Field.add", "U32Field.subtract", "U32Field.subtractClamped", "U32Field.addClamped",
  "FlagField.raise", "GCounterField.add", "MaxField.max", "KeyedCounterField.add", "DeviceField.set", "DeviceField.clear",
  "ArrayField.set", "ListField.append", "ListField.pop", "ListField.clear", "TimelineEvent.push", "Request.send",
  "DeviceClass.schedule", "DeviceClass.cancel", "Transaction.start", "sequence"]);
/** The kinds of the calls that make a predicate or an invariant. */
const predicateKinds = new Set([...guardKinds, "all", "Aggregate.atMost", "Aggregate.atLeast", "Aggregate.equals", "exactlyOne",
  "conserved", "invariant"]);

/**
 * The first action or predicate the definition made that nothing it declared reaches: not a registration, a reaction, a
 * transaction or its members, nor the exported package. Such a record is a dropped rule (a stray `p.state.b.add(1);`, the
 * left operand of an `&&` that got past the operator check), which would otherwise build without it.
 */
function unusedRecords(trace: Trace, exported: unknown): Call | undefined {
  const reached = new Set<unknown>();
  const pending: unknown[] = [exported, ...trace.statements.flatMap(call => [...call.args, call.owner])];
  while (pending.length) {
    const value = pending.pop();
    if (typeof value !== "object" || value === null || reached.has(value)) continue;
    reached.add(value);
    const call = callOf(value);
    if (call) {
      reached.add(call);
      pending.push(...call.args, call.owner);
    }
    const ref = refOf(value);
    if (ref) pending.push(...Object.values(ref));
    if (Array.isArray(value)) pending.push(...value);
    else if (!call && !ref && Object.getPrototypeOf(value) === Object.prototype) pending.push(...Object.values(value));
  }
  return trace.calls.find(call => (actionKinds.has(call.kind) || predicateKinds.has(call.kind)) && !reached.has(call));
}

/** The field a handle stands for, if it is a field's. */
function fieldOf(value: unknown): FieldRef | undefined {
  const ref = refOf(value);
  return ref?.kind === "field" ? ref : undefined;
}

function capitalized(text: string): string {
  return text.charAt(0).toUpperCase() + text.slice(1);
}

/**
 * Decides where each neighborhood field is advertised, from who reads it:
 * over the radio, in its
 * class's beacon, when a resident's event reads it bound, tests it in a binding's `where` or aggregates it. A guest
 * reads its host's fields during a visit from the host's own state, which needs no advertisement, so a field only
 * guests read, or nobody, is advertised nowhere, and so is every field of a guest, which a host reads from the card
 * (tet/docs/neighborhood-interactions.md#who-advertises-and-who-listens).
 */
export function markAdvertised(games: readonly GameModel[]): void {
  const radio = new Set<number>();
  for (const game of games.filter(item => !item.guest)) {
    for (const capture of game.operations.flatMap(operation => operation.captures ?? [])) {
      const observe = capture.observe;
      if (observe?.kind === "neighborValue" || observe?.kind === "neighborhoodMax" || observe?.kind === "neighborhoodSum") {
        radio.add(observe.code);
      }
      for (const condition of observe?.where ?? []) radio.add(condition.code);
    }
  }
  // A guest has no radio: a host reads its fields in a visit, from the card, so they are never advertised.
  for (const game of games) {
    game.fields.forEach((field, index) => {
      if (field.scope === "neighborhood") {
        field.advertised = !game.guest && radio.has((field.ownerClass ?? 0) * 0x1_0000 + (field.fieldCode ?? index + 1));
      }
    });
  }
}
