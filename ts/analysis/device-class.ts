import { dirname, resolve } from "./virtual-path.js";
import ts from "typescript";
import { callOf, refOf, stateTypes, type Call, type Ref, type Trace } from "./authoring.js";
import {
  argOf, argsOf, callIn, entriesOf, itemsOf, literalOf, locAt, ownerOf, type Definition, type Expr,
} from "./definition.js";
import {
  InvalidDefinition, applications, callbackPartNames, containerActions, ruleArms, type CallbackEffect, type CallbackPart, type Action, type AdapterDeclaration, type Application, type Callback, type Capture, type Container, type DeviceTypeBudget, type EnvironmentInitializer, type FieldScope,
  type Initializer, type GameModel, type NeighborCondition, type NeighborhoodDeclaration, type ObservationKind, type Operand,
  type Operation, type PackageMetadata, type PhysicalField, type Predicate, type TransactionRole,
  type RemoteReconciliation, type RuleArm, type RootTimelineEvent, type SetupKey, type SetupSource, type SharedValue, sharedKinds, sharedOperations, type Target,
} from "./game-model.js";
import { deviceLimits } from "./device-limits.js";
import { interfaceNames } from "./device-types.js";
import { unreachableArmCode, unreachableArms } from "./unreachable-arms.js";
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
/** A shared value is an i32, and one event changes shared values at most this often (`shared::Write::max_parts`). */
const maxShared = 0x7fff_ffff;
const maxSharedParts = 4;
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
/** The most values of one side that a transaction holds back changes of. */
export const maxTransactionChanges = 8;
export const maxTransactionData = 4;
/** `giveUpAfter`: its default, and its bounds. */
export const defaultGiveUpAfter = 20_000;
const minGiveUpAfter = 1000;
const maxGiveUpAfter = 3_600_000;
/** Framework calls that are predicates, where an event takes its guard. */
const guardKinds = ["elapsed", "ReadableU32Field.atLeast", "ReadableU32Field.atMost", "ReadableU32Field.is",
  "ReadableU32Field.isNot", "ObservedValue.atLeast",
  "ContainerField.has", "ElementValue.is", "ElementValue.isNot", "ElementValue.inBits", "ElementValue.notInBits",
  "DeviceField.is", "DeviceField.isNot", "DeviceField.present", "DeviceField.absent",
  "LvarThreshold.atLeast", "SharedValue.atLeast", "SharedValue.atMost", "present", "absent", "Stale.heardWithin"];
/** A container test by the predicate it calls (docs/state.md). */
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
 * while local effects are final (docs/state.md).
 */
export const reconciliationCode = 1016;
/** Error: an environment value under a full root in the default mode, where a shared value is meant (docs/state.md). */
export const sharedCode = 1021;
/** Error: an onLeave event reads a field of the neighbor that left; it sees only its id (docs/cards.md). */
export const leaveReadCode = 1018;
/**
 * A JS callback (docs/screens.md): an error where one cannot be bundled or uses what a callback may not,
 * and a warning on each handler that runs one, which the checker does not verify.
 */
export const callbackCode = 1019;
/** Information: the hosts the build found for a guest class (docs/architecture.md). */
export const guestHostsCode = 1022;
/** Warning: two fields read one setup key with different ranges (docs/state.md). */
export const setupKeyCode = 1023;
/** What the build says of a function given where a JS callback goes. */
export const wrapCallback = "Give a JS callback, which runs on the devices, in run(): run(({ local }) => { … }).";
const reconciliations: readonly RemoteReconciliation[] = ["never", "always"];

/** A construct the derivation weighs, with what to call it in a diagnostic. */
/**
 * `local`: a construct `LocalPlay` runs, so a game with a full root has it too in the default mode, where its devices
 * play in `LocalPlay` (docs/full-root.md); only `"always"` refuses it.
 */
type Construct = { node: ts.Node; what: string; why?: string; local?: boolean };
/** Where a diagnostic points: a value of the definition, a call, or a source node. */
type Where = Expr | Call | ts.Node | undefined;

/**
 * The device classes a definition built (docs/compiler.md), as game models; undefined when
 * no root file default-exports a package or device classes.
 */
export function readDeviceClasses(
  definition: Definition, diagnostics: ts.Diagnostic[], readOptions: DeviceClassOptions = {},
): GameModel[] | undefined {
  const definition_ = definition;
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
  // the first decide the package's kind; see docs/rules.md.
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
  const declaredInterfaces: Record<string, string[]> = {};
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
    ["definePackage", 1], ["defineGameParams", 1], ["setup.fromIdentifier", 2], ["setup.random.u32", 2],
    ["elapsed", 1],
    ["DeviceClass.timer", 1], ["Timer.start", 1], ["Timer.cancel", 0], ["DeviceClass.provisions", 1], ["physical.number", 1], ["physical.Flag", 0],
    ["random.u32", 2], ["random.list", 2], ["random.capture", 1], ["CapturedList.at", 1],
    ["event.u32", 2], ["event.list", 2], ["runtime.number", 2], ["runtime.Flag", 1], ["DeviceClass.input", 2], ["DeviceClass.request", 2],
    ["ReadableU32Field.atLeast", 1], ["U32Field.add", 1], ["U32Field.subtract", 1], ["U32Field.set", 1],
    ["U32Field.subtractClamped", 1], ["U32Field.addClamped", 1], ["FlagField.raise", 0], ["GCounterField.add", 1],
    ["ReadableU32Field.atMost", 1], ["ReadableU32Field.is", 1], ["ReadableU32Field.isNot", 1], ["ObservedValue.atLeast", 1],
    ["LvarThreshold.atLeast", 1], ["SharedValue.atLeast", 1], ["SharedValue.atMost", 1], ["SharedValue.add", 1],
    ["SharedValue.subtract", 1], ["SharedValue.max", 1], ["SharedValue.min", 1], ["SharedValue.set", 1],
    ["observe.global", 1], ["Reach.max", 1], ["Reach.sum", 1], ["Reach.count", 0],
    ["MaxField.max", 1], ["KeyedCounterField.add", 2], ["KeyedCounterField.at", 1],
    ["TimelineEvent.send", 1], ["Request.send", 1], ["absent", 1], ["Stale.heardWithin", 1],
    ["guards", 0], ["match", 1], ["Arms.when", 2], ["Arms.else", 1],
    ["transaction", 1], ["Transaction.move", 3], ["Transaction.error", 1],
    ["event.device", 0], ["state.device", 0],
    ["DeviceField.set", 1], ["DeviceField.clear", 0], ["DeviceField.is", 1], ["DeviceField.isNot", 1],
    ["DeviceField.present", 0], ["DeviceField.absent", 0], ["ElementValue.is", 1], ["ElementValue.isNot", 1],
    ["ElementValue.inBits", 1], ["ElementValue.notInBits", 1],
  ]);
  /**
   * An arm of an event's action: its index path through `guards`, `match` and sequences (`_` for the implicit empty arm
   * of a step that may hold no arm), the conditions on that path (a predicate, or a `match` arm's value, which its
   * subject must equal), the actions on it, in order, and the arms the author wrote that it takes (`choices`).
   */
  type Condition = { node: Expr; subject?: Expr; value?: Expr };
  /** An arm the author wrote: its `when` or `else`, its place in the chain, and what starts the chain. */
  type Choice = { call: Call; index: number; kind: string };
  type Arm = { path: (number | "_")[]; conditions: Condition[]; actions: Expr[]; choices: Choice[] };
  /**
   * An event whose action branches with `guards` or `match`, or an `onEnter` or `onLeave` (one per binding): each arm
   * an event of its own, by its internal key (unique, which orders the codes) and its human-facing name (`label`).
   */
  type Branched = {
    owner: object; call: Call; encounter?: "enter" | "leave"; event: string;
    arms: { key: string; label: string; arm: Arm }[];
  };
  const branchedEvents: Branched[] = [];
  /** Each arm's event, by its class and its key, which is unique within its class only. */
  const armEvents = new Map<object, Map<string, { branched: Branched; index: number }>>();
  const armOf = (owner: object, key: string) => armEvents.get(owner)?.get(key);
  /** Longest condition text in an arm's name. */
  const labelLength = 48;
  const eventsByClass = new Map(constructors.map(definition => [definition, new Map<string, Call>()]));
  // Root-class declarations and reactions, in call order; codes are given by name once all are known.
  const timelineEventCalls: Call[] = [];
  const requestCalls: Call[] = [];
  const reactionCalls: Call[] = [];
  /** Each request's rule, `root.on(request, action)`. */
  const requestRules = new Map<Call, Call>();
  /** The `precondition` of each `on` and `every`, the guard of its event. */
  const preconditions = new Map<Call, Call>();
  /** The `postcondition` of each. */
  const postconditions = new Map<Call, Call>();
  // `host.provisions(guest)` calls; card-layout.ts checks them once every class is known.
  const provisionCalls: Call[] = [];
  // `cls.invariant(name, check)` calls; invariants.ts reads them with the package's `invariants`.
  const invariantCalls: Call[] = [];

  function register(call: Call): void {
    const events = eventsByClass.get(call.owner as object);
    if (!events) fail(call, "Register events on an exported device class.");
    if (call.kind === "DeviceClass.onEnter" || call.kind === "DeviceClass.onLeave") {
      registerEncounter(call, call.kind === "DeviceClass.onEnter" ? "enter" : "leave", events);
      return;
    }
    if (call.kind === "DeviceClass.every") {
      if (call.args.length < 2 || call.args.length > 3) fail(call, "every takes a period, an action and optional options: cls.every(seconds(1), action).");
      // A tick has no name; its key, which no name can be, only orders the codes.
      const ticks = [...events.values()].filter(item => item.kind === "DeviceClass.every").length;
      events.set(`every~${String(ticks + 1).padStart(3, "0")}`, call);
    } else {
      const input = callIn(call.args[0], "DeviceClass.input") ?? callIn(call.args[0], "DeviceClass.timer");
      if (input && input.owner !== call.owner) fail(argOf(call, 0), "A rule is on its own class's inputs and timers.");
      if (!input && typeof literalOf(argOf(call, 0)) !== "string") {
        fail(argOf(call, 0), "on takes an event's name, cls.input(...) or cls.timer(...), a timeline event, or on the root class a request.");
      }
      const name = input?.kind === "DeviceClass.timer" ? timerName(input) : nameOf(input ? argOf(input, 0) : argOf(call, 0), "event name");
      if (events.has(name)) fail(call, `Duplicate event "${name}".`);
      events.set(name, call);
    }
    if (events.size > maxEntries) fail(call, `At most ${maxEntries} events are supported.`);
  }

  /** What an encounter's callback returned, its action, located at the callback's body. */
  const returnedOf = (call: Call): Expr => typeof call.args[1] !== "function" ? argOf(call, 1)!
    : { value: call.returned, at: { call, path: [{ arg: 1 }, { body: true }] } };

  /** The function of `run(fn)`, a JS callback (docs/screens.md); an unwrapped function is refused. */
  function callbackOf(input: Expr): Expr | undefined {
    const call = callIn(input.value, "run");
    if (typeof input.value === "function" || (call && (call.args.length !== 1 || typeof call.args[0] !== "function"))) {
      fail(input, wrapCallback, callbackCode);
    }
    return call && argOf(call, 0);
  }

  /**
   * A class's `enter` or `leave` for one neighbor binding, `cls.onEnter(other, (self, other) => action)`:
   * one per binding. The build called its callback once, with
   * recording handles (authoring.ts `encounter`):
   * `self` is this class, the second parameter the encounter's binding, the neighbor (for a
   * guest, its host); what it returned is the action. Each arm of the action's `guards`
   * and `match` is an event, `enter_<class>` and its arm's index path (`enter_<class>:1.0`), tried in order; the runtime
   * makes the first whose guard holds, at most one per change.
   */
  function registerEncounter(call: Call, encounter: "enter" | "leave", events: Map<string, Call>): void {
    const method = encounter === "enter" ? "onEnter" : "onLeave";
    if (call.args.length !== 2) {
      fail(call, `${method} takes the class it meets and what it does: cls.${method}(other, action), or (self, other) => action.`);
    }
    const target = encounterTarget(argOf(call, 0)!, method);
    const owner = call.owner as object;
    const className = literalOf(nameNodeOf(target.cls));
    const shown = typeof className === "string" ? className : "neighbor";
    const prefix = identifier(call, `${encounter}_${shown}`, "event name");
    // Keys only order the codes; a later binding of the same class takes a separator no name has (`enter_charger~2`).
    const same = branchedEvents.filter(item => item.owner === owner && item.event === prefix).length;
    const base = same ? `${prefix}~${same + 1}` : prefix;
    const head = `${encounter}(${shown}${target.range ? `.${target.range}` : ""}`;
    branch({ owner, call, encounter, event: prefix, arms: [] }, base, arms(returnedOf(call)),
      text => `${head}${text === undefined ? "" : `, ${text}`})`, events);
    if (events.size > maxEntries) fail(call, `At most ${maxEntries} events are supported, each arm of an encounter one.`);
  }

  /**
   * Records `branched`'s arms as events of `events`: one arm alone keeps `base` as its key, else each arm's key is
   * `base:path`. Its name is `label` of the start of its conditions' source (`labelLength` characters), "else" for an
   * arm without, or of nothing for a lone arm.
   * Names need not be unique: codes follow the keys.
   */
  const shorten = (text: string) => {
    const flat = text.replace(/\s+/g, " ");
    return flat.length > labelLength ? `${flat.slice(0, labelLength)}…` : flat;
  };

  function branch(branched: Branched, base: string, found: Arm[], label: (text?: string) => string,
    events: Map<string, Call>): void {
    const flat = (item: Expr) => nodeOf(item).getText().replace(/\s+/g, " ");
    for (const arm of found) {
      const text = arm.conditions.map(item => item.subject ? `${flat(item.subject)} is ${flat(item.value!)}` : flat(item.node))
        .join(", ");
      const key = found.length === 1 ? base : `${base}:${arm.path.join(".")}`;
      branched.arms.push({ key, arm, label: label(found.length === 1 ? undefined
        : !text ? "else" : shorten(text)) });
    }
    branchedEvents.push(branched);
    for (const [index, { key }] of branched.arms.entries()) {
      if (events.has(key)) fail(branched.call, `Duplicate event "${key}".`);
      events.set(key, branched.call);
      if (!armEvents.has(branched.owner)) armEvents.set(branched.owner, new Map());
      armEvents.get(branched.owner)!.set(key, { branched, index });
    }
  }

  /** `cls`, `cls.near` (any range) or `cls.near.where(test)`: the class an encounter meets, how far, and its where. */
  function encounterTarget(input: Expr, method: string): { cls: object; range?: string; where?: Expr } {
    let node = input;
    let where: Expr | undefined;
    const narrowed = callIn(node.value, "Reach.where");
    if (narrowed) {
      if (narrowed.args.length !== 1) fail(narrowed, "where takes one test, or an all of them.");
      where = argOf(narrowed, 0);
      node = ownerOf(narrowed);
    }
    const reach = callIn(node.value, "Reach");
    const range = reach ? reach.args[0] as string : undefined;
    if (reach) node = ownerOf(reach);
    if (!isClass(node.value)) {
      fail(input, `Give ${method} the device class it meets: cls, cls.near (or touch, far) or cls.near.where(test).`);
    }
    return { cls: node.value as object, range, where };
  }

  /**
   * The arms of an action, in the order the runtime tries them: a sequence (an array or `sequence`) of steps is every
   * combination of its steps' arms; a step that may hold no arm (a `guards` or `match` without an `else`) gets an
   * implicit empty arm when it has sibling steps, so that it then does nothing and its siblings still run. A `guards`
   * or `match` arm is its index and its action's arms, so an arm whose action holds no arm does not hold either, and
   * the next is tried; anything else is one arm of itself.
   */
  function arms(input: Expr, active = new Set<unknown>(), step = false): Arm[] {
    const value = input.value;
    if (step) refuseStep(input);
    if (active.has(value)) fail(input, "An action cannot contain itself.");
    const inner = new Set(active);
    if (typeof value === "object" && value !== null) inner.add(value);
    const call = callIn(value);
    const kind = call?.kind;
    let result: Arm[];
    if (Array.isArray(value) || kind === "sequence") {
      const steps = itemsOf(input) ?? argsOf(call!);
      result = [{ path: [], conditions: [], actions: [], choices: [] }];
      for (const child of steps) {
        const step = arms(child, inner, true);
        // Beside other steps, one that may hold no arm does nothing then.
        if (steps.length > 1 && step.every(arm => arm.conditions.length)) {
          step.push({ path: ["_"], conditions: [], actions: [], choices: [] });
        }
        result = result.flatMap(before => step.map(after => ({ path: [...before.path, ...after.path],
          conditions: [...before.conditions, ...after.conditions], actions: [...before.actions, ...after.actions],
          choices: [...before.choices, ...after.choices] })));
        if (result.length > maxEntries) fail(input, `An action has at most ${maxEntries} arms.`);
      }
    } else if (call && (kind === "guards" || kind === "match" || kind?.startsWith("Arms."))) {
      const chain: Call[] = [];
      let start = call;
      while (start.kind.startsWith("Arms.")) {
        chain.unshift(start);
        start = callOf(start.owner)!;
      }
      if (!chain.length) {
        fail(call, `${kind} takes at least one arm: ${kind}(${kind === "match" ? "x" : ""}).when(${kind === "match" ? "value" : "condition"}, action).`);
      }
      const subject = argOf(start, 0);
      result = chain.flatMap((item, index) => {
        if (index && chain[index - 1].kind === "Arms.else") fail(argOf(item, 0), `else is the last arm of ${start.kind}: nothing follows it.`);
        const last = item.kind === "Arms.else";
        const test = argOf(item, 0)!;
        const condition: Condition[] = last ? [] : [subject ? { node: test, subject, value: test } : { node: test }];
        const choice: Choice = { call: item, index, kind: start.kind };
        return arms(argOf(item, last ? 0 : 1)!, inner, step).map(arm => ({ path: [index, ...arm.path],
          conditions: [...condition, ...arm.conditions], actions: arm.actions, choices: [choice, ...arm.choices] }));
      });
    } else if (call) {
      callbackOf(input);
      result = [{ path: [], conditions: [], actions: [input], choices: [] }];
    } else {
      callbackOf(input);
      fail(input, "An action must be a static field action, an array or sequence of actions, guards or match, or a JS callback, run(...)."
        + (value === undefined ? " This is undefined: an encounter's function returns its action." : ""));
    }
    if (result.length > maxEntries) fail(input, `An action has at most ${maxEntries} arms.`);
    return result;
  }

  /** Refuses a JS callback as a step of a sequence. */
  function refuseStep(input: Expr): void {
    if (!callIn(input.value, "run") && typeof input.value !== "function") return;
    fail(input, "A JS callback is no action: it cannot be in a sequence. Do the other steps in the callback.", callbackCode);
  }

  // `const won = root.timelineEvent(...)` and `const claim = root.request(...)`.
  function declareRootMember(call: Call, kind: string): void {
    if (!eventsByClass.has(call.owner as object)) fail(call, "Declare it on an exported device class.");
    if (kind === "DeviceClass.timelineEvent") {
      if (call.args.length < 2 || call.args.length > 3) fail(call, "timelineEvent requires a name, data and optional options.");
      timelineEventCalls.push(call);
      return;
    }
    // Partial-root only: a request takes effect almost at once, as a push, which a Bayou game cannot do in commit order.
    partialOnly.push({ node: nodeOf(call), what: "a request type" });
    requestCalls.push(call);
  }

  const timerName = (timer: Call): string => nameOf(argOf(timer, 0), "timer name");

  /** `cls.on(what, action)`: an event by its name or its input, a reaction to a timeline event, or a request's rule. */
  function registerRule(call: Call): void {
    if (call.args.length !== 2) fail(call, "on takes what happens and what to do: cls.on(event, action).");
    const what = callOf(call.args[0]);
    if (what?.kind === "DeviceClass.timelineEvent") return void reactionCalls.push(call);
    if (what?.kind !== "DeviceClass.request") return register(call);
    if (what.owner !== call.owner) fail(call, "A request's rule is the root class's that declares it: root.on(request, action).");
    if (requestRules.has(what)) fail(call, `Request "${literalOf(argOf(what, 0))}" has two rules: give it one.`);
    requestRules.set(what, call);
  }

  /** `.precondition(test, merge?, application?)` and `.postcondition(...)` of `on` and `every`. */
  function registerCondition(call: Call): void {
    const [method, conditions, other] = call.kind === "Rule.postcondition" ? ["postcondition", postconditions, preconditions] as const
      : ["precondition", preconditions, postconditions] as const;
    if (call.args.length < 1 || call.args.length > 3) fail(call, `${method} takes a condition, and optionally a merge and an application.`);
    const rule = callOf(call.owner)!;
    const what = callOf(rule.args[0])?.kind;
    if (method === "postcondition" && (what === "DeviceClass.request" || what === "DeviceClass.timelineEvent")) {
      fail(call, "A postcondition is not built for reactions and request rules: only events and ticks have one.");
    }
    if (call.args.length > 1 && (rule.kind === "DeviceClass.every" || what === "DeviceClass.request" || what === "DeviceClass.timelineEvent")) {
      fail(argOf(call, 1), "A merge is not built for ticks, reactions and request rules: only an event has one.");
    }
    const application = argOf(call, 2);
    if (application && !applications.includes(literalOf(application) as Application)) {
      fail(application, `The application of a merge is ${applications.map(item => `"${item}"`).join(", ")}.`);
    }
    if (application && argOf(call, 1)!.value === undefined) fail(application, "An application says who applies the merge: there is none.");
    if (application && reconciliation === "always") {
      fail(application, 'Under remoteReconciliation: "always" the root applies every merge itself: leave its application out.');
    }
    if (conditions.has(rule)) fail(call, `A rule has one ${method}: put its conditions in all(...).`);
    if (call.args.length > 1 && (other.get(rule)?.args.length ?? 0) > 1) {
      fail(argOf(call, 1), "A rule has one merge, of its precondition or its postcondition.");
    }
    conditions.set(rule, call);
  }

  // Each class the definition makes, also one its package does not list, has a name of its own.
  const named = new Map<unknown, Call>();
  for (const cls of definition.trace.classes) {
    const call = callOf(cls)!;
    const name = literalOf(nameNodeOf(cls));
    const other = typeof name === "string" ? named.get(name) : undefined;
    if (other) {
      const at = (item: Call) => {
        const node = nodeOf(item);
        const file = node.getSourceFile();
        return `${file.fileName.split("/").pop()}:${file.getLineAndCharacterOfPosition(node.getStart()).line + 1}`;
      };
      fail(call, `Two device classes are named "${name}", at ${at(other)} and ${at(call)}: a class's name is unique in its game.`);
    }
    named.set(name, call);
  }

  // What the definition called, in call order: every device class must be the package's, and every call have its arity.
  for (const call of definition.trace.calls) {
    const kind = call.kind;
    if (kind === "DeviceClass") {
      if (!eventsByClass.has(definition.trace.classes.find(item => callOf(item) === call)!)) fail(call, "List each device class in the game package's classes.");
      if (call.args.length !== 1) fail(call, "deviceClass takes one object: its name, its options and its fields.");
      continue;
    }
    const arity = arities.get(kind);
    if (arity !== undefined && call.args.length !== arity) fail(call, `${kind} requires ${arity} arguments.`);
  }
  const stray = unusedRecords(definition.trace, exported.exports.default);
  if (stray) {
    fail(stray, `This ${stray.kind === "run" ? "JS callback" : actionKinds.has(stray.kind) ? "action" : /^(Reach|observe)\./.test(stray.kind) ? "read of other devices" : "predicate"} is not part of any event, reaction, transaction ` +
      "or invariant: the definition made it, and nothing it declares uses it.");
  }
  for (const call of definition.trace.statements) {
    const kind = call.kind;
    if (kind === "DeviceClass.on") registerRule(call);
    if (kind === "DeviceClass.every" || kind === "DeviceClass.onEnter" || kind === "DeviceClass.onLeave") register(call);
    if (kind === "Rule.precondition" || kind === "Rule.postcondition") registerCondition(call);
    if (kind === "DeviceClass.timelineEvent" || kind === "DeviceClass.request") declareRootMember(call, kind);
    if (kind === "DeviceClass.provisions") provisionCalls.push(call);
    if (kind === "DeviceClass.invariant") invariantCalls.push(call);
  }

  for (const call of definition.trace.statements) {
    const name = () => literalOf(argOf(call, 0));
    const what = call.kind === "DeviceClass.input" ? "input" : call.kind === "DeviceClass.timer" ? "timer" : undefined;
    if (what && !definition.trace.statements.some(item => item.kind === "DeviceClass.on" && callOf(item.args[0]) === call)) {
      fail(call, `Nothing uses the ${what} "${name()}": say what it does, with cls.on(${what}, action).`);
    }
    if (call.kind === "DeviceClass.request" && !requestRules.has(call)) {
      fail(call, `Request "${name()}" has no rule: say what the root does for it, with root.on(request, action).`);
    }
  }

  function frameworkCall(input: Expr | undefined, kind: string, message: string): Call {
    const call = callIn(input?.value, kind);
    if (!call) fail(input, message);
    return call;
  }

  // `export const game = defineGameParams({...})`: its fields join every class's params
  // (docs/storage.md).
  const gameDefinitions = definition.trace.calls.filter(call => call.kind === "defineGameParams");
  if (gameDefinitions.length > 1) fail(gameDefinitions[1], "A package declares its game-wide values once.");
  const gameDefinition = gameDefinitions[0];

  /** The values of `defineGameParams`, by name. */
  function gameParams(): Map<string, Expr> {
    if (!gameDefinition) return new Map();
    const codecs = entriesOf(argOf(gameDefinition, 0));
    if (!codecs) fail(argOf(gameDefinition, 0) ?? gameDefinition, "Declare the game's params as a static object.");
    return codecs;
  }

  /** Where `cls` gives its name. */
  function nameNodeOf(cls: object): Expr | undefined {
    return entriesOf(argOf(callOf(cls)!, 0))?.get("name");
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
    source: SetupSource;
  };
  // While a class's game-wide fields (`defineGameParams`) are read: their setup keys come from the setup's game-wide values.
  let gameField = false;
  const bundle = new Map<string, { descriptor: Extract<Initializer, { kind: "bundle" }>; uses: BundleUse[] }>();
  /** KeyedCounter targets and their declarations; their slots come from the key's range once keys are resolved. */
  const keyedNodes = new Map<Target, Call>();
  /** The package's shared values, in slot order. */
  const sharedValues: SharedValue[] = [];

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

  /** `setup.number(range?, { values } | setup.fromIdentifier(...))` or `setup.Flag({ values }?)`. */
  function setupNumber(call: Call): { range?: { min: number; max: number }; labels?: Expr; identifier?: Expr } {
    const given = argsOf(call);
    const bounds = call.kind === "setup.number" ? entriesOf(given[0]) : undefined;
    const limits = bounds && (bounds.has("min") || bounds.has("max")) ? properties(given.shift(), ["min", "max"], "setup number bounds") : undefined;
    if (given.length > 1) fail(call, `${call.kind} takes ${call.kind === "setup.number" ? "a range and " : ""}labels: { values: { red: 0 } }.`);
    const min = limits && u32(limits.get("min"), "setup number minimum");
    const range = limits && { min: min!, max: u32(limits.get("max"), "setup number maximum", min) };
    return callIn(given[0]?.value, "setup.fromIdentifier") ? { range, identifier: given[0] } : { range, labels: given[0] };
  }

  /**
   * A param (docs/rules.md): `setup.number`, `setup.Flag` or `setup.random.u32`, fixed when the run
   * starts, or `runtime.number` or `runtime.Flag`, which the organizer may change during it.
   */
  function param(input: Expr, name: string): Pick<GameModel["fields"][number], "codecKind" | "min" | "max" | "value" | "initializer" | "runtime"> {
    const call = callIn(input.value);
    if (call?.kind === "runtime.Flag") {
      const value = literalOf(argOf(call, 0));
      if (typeof value !== "boolean") fail(call, "runtime.Flag starts at a literal true or false.");
      return { codecKind: "flag", min: 0, max: 1, value: Number(value), initializer: { kind: "literal", value: Number(value) }, runtime: true };
    }
    if (call?.kind === "runtime.number") {
      const limits = properties(argOf(call, 0), ["min", "max"], "runtime number bounds");
      const min = u32(limits.get("min"), "runtime number minimum");
      const max = u32(limits.get("max"), "runtime number maximum", min);
      const value = u32(argOf(call, 1), "runtime number's value at the start", min, max);
      return { codecKind: "number", min, max, value, initializer: { kind: "literal", value }, runtime: true };
    }
    if (!call || !["setup.number", "setup.Flag", "setup.random.u32"].includes(call.kind)) {
      fail(input, "A param is setup.number(range) or setup.Flag(), fixed when the run starts, setup.random.u32(min, max), drawn then, " +
        "runtime.number(range, value), which the organizer may change, or literal.number(n), fixed at build.");
    }
    const flag = call.kind === "setup.Flag";
    const random = call.kind === "setup.random.u32" && u32(argOf(call, 0), "setup random minimum");
    const { min, max } = flag ? { min: 0, max: 1 }
      : random !== false ? { min: random, max: u32(argOf(call, 1), "setup random maximum", random) }
      : setupNumber(call).range ?? { min: 0, max: maxU32 };
    return { codecKind: flag ? "flag" : "number", min, max, value: min, initializer: initializer(input, flag ? "flag" : "number", min, max, name) };
  }

  function initializer(
    input: Expr | undefined, kind: "number" | "flag" | "counter", min: number, max: number, name: string,
  ): Initializer {
    const call = callIn(input?.value);
    const read = (node: Call, key: string, labels: Expr | undefined, source: SetupSource, low: number, high: number): Initializer => {
      const keyKind = kind === "flag" ? "flag" : "number";
      const use = { node, kind: keyKind, min: low, max: high, labels: bundleLabels(labels, keyKind, low, high), source } as const;
      const existing = bundle.get(key);
      if (existing) {
        existing.uses.push(use);
        return existing.descriptor;
      }
      const descriptor: Extract<Initializer, { kind: "bundle" }> = { kind: "bundle", key: 0, name: key };
      bundle.set(key, { descriptor, uses: [use] });
      return descriptor;
    };
    switch (call?.kind) {
      case "setup.number":
      case "setup.Flag": {
        if ((call.kind === "setup.Flag") !== (kind === "flag")) fail(call, "A Flag starts from setup.Flag, a number from setup.number.");
        const { range, labels, identifier: named } = setupNumber(call);
        if (named) return initializer(named, kind, range?.min ?? min, range?.max ?? max, name);
        if (range && (range.min < min || range.max > max)) {
          fail(call, `A field's setup value lies within its own range, ${min} through ${max}.`);
        }
        return read(call, name, labels, gameField ? "game" : "row", range?.min ?? min, range?.max ?? max);
      }
      case "setup.fromIdentifier": {
        if (kind !== "number" || gameField) {
          fail(call, "setup.fromIdentifier initializes a number of a device class's own fields.");
        }
        const given = literalOf(argOf(call, 0));
        if (typeof given !== "string") fail(call, "Use a nonempty literal setup key.");
        shortString(argOf(call, 0), given, "setup key");
        return read(call, given, argOf(call, 1), "identifier", min, max);
      }
      case "setup.random.u32": {
        if (kind === "flag") fail(call, "A flag initializer must be a boolean or setup.Flag().");
        if (gameField) fail(call, "A game-wide value is literal.number, setup.number or setup.Flag, the same on every device.");
        const low = u32(argOf(call, 0), "setup random minimum", min, max);
        const high = u32(argOf(call, 1), "setup random maximum", low, max);
        return { kind: "random", min: low, max: high };
      }
    }
    if (kind === "flag") {
      const value = input ? literalOf(input) : false;
      if (typeof value !== "boolean") fail(input, "A flag initializer must be a literal boolean or setup.Flag().");
      return { kind: "literal", value: Number(value) };
    }
    return { kind: "literal", value: input ? u32(input, "initial field value", min, max) : 0 };
  }

  if (constructors.length > maxEntries) fail(exportNode, `At most ${maxEntries} device classes are supported.`);
  const classes = constructors.map(definition => {
    const call = callOf(definition)!;
    const schema = properties(argOf(call, 0), ["name", "guest", "singleton", "params", "physical", "state"], "a device class");
    const name = nameOf(schema.get("name") ?? argOf(call, 0), "device-class name");
    const flag = (key: "guest" | "singleton") => {
      const node = schema.get(key);
      const value = node ? literalOf(node) : false;
      if (typeof value !== "boolean") fail(node, `A device class's ${key} is true or false.`);
      return value;
    };
    const singleton = flag("singleton");
    const guest = flag("guest") ? { node: schema.get("guest")!, hosts: [] as string[] } : undefined;
    if (guest && singleton) fail(guest.node, "A guest class runs on no resident of its own; it cannot be the singleton.");
    return { definition, call, name, singleton, schema, guest };
  }).sort((a, b) => a.name < b.name ? -1 : 1);
  const names = new Set(classes.map(item => item.name));
  let singletonClass: object | undefined;

  // A guest's hosts are the residents with an onEnter between them, whichever class declares it.
  for (const call of definition.trace.statements.filter(item => item.kind === "DeviceClass.onEnter")) {
    const met = encounterTarget(argOf(call, 0)!, "onEnter").cls;
    const [one, other] = [call.owner, met].map(cls => classes.find(item => item.definition === cls));
    for (const [guest, host] of [[one, other], [other, one]]) {
      if (!guest?.guest || !host) continue;
      if (host.guest) fail(argOf(call, 0), `"${host.name}" is itself a guest class; a guest's host must be a resident.`);
      if (!guest.guest.hosts.includes(host.name)) guest.guest.hosts.push(host.name);
    }
  }
  for (const { name, guest } of classes) {
    if (!guest) continue;
    if (!guest.hosts.length) {
      fail(guest.node, `Guest class "${name}" has no host: a guest's hosts are the classes with an onEnter between them, either way.`);
    }
    guest.hosts.sort();
    report(nodeOf(guest.node), guestHostsCode, `Guest class "${name}" is hosted by ${guest.hosts.map(host => `"${host}"`).join(", ")}.`,
      ts.DiagnosticCategory.Message);
  }
  for (const { definition, call, singleton } of classes) {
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
  const runtimeCall = definition.trace.calls.find(call => call.kind.startsWith("runtime."));
  if (runtimeCall && !singletonClass) {
    fail(runtimeCall, "A game with runtime params has a singleton class, which the root plays: the organizer changes them there.");
  }
  const rootDefinition = timelineEventCalls.length || requestCalls.length || runtimeCall ? singletonClass : undefined;
  type RuntimeParam = { call: Call; min: number; max: number; value: number; fields: { game: GameModel; code: number }[] };
  /** The runtime params by the name the organizer knows them by: `x` of the game, or `class.x` of one class. */
  const runtimeParams = new Map<string, RuntimeParam>();
  for (const call of reactionCalls) {
    if (call.owner === rootDefinition) fail(call, "Reactions belong to non-root classes; the root class acts in its request rules.");
  }

  const games = classes.map(({ definition, name, singleton, schema, guest }, index) => {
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
    const physicalNode = schema.get("physical");
    if (physicalNode) game.physical = physicalFields(physicalNode, definition, name, !!guest);
    let fieldCode = 0;
    const gameCodecs = gameParams();
    const groups = stateGroups(schema.get("state"));
    for (const section of ["params", "state"] as const) {
      const input = schema.get(section);
      if (section === "params" && !input && !gameCodecs.size) continue;
      const own = section === "state" ? new Map([...groups].map(([name, item]) => [name, item.codec]))
        : input ? entriesOf(input) : new Map<string, Expr>();
      if (!own) fail(input, `Declare a device class's ${section} as a static object of codecs.`);
      const codecs = new Map(own);
      for (const [name, codec] of section === "params" ? gameCodecs : []) {
        if (codecs.has(name)) fail(own.get(name), `Param "${name}" is also a game-wide value of defineGameParams.`);
        codecs.set(name, codec);
      }
      for (const name of [...codecs.keys()].sort()) {
        const input = codecs.get(name)!;
        gameField = section === "params" && gameCodecs.get(name) === input;
        identifier(input, name, section === "params" ? "param name" : "state field name");
        if (section === "params") {
          const runtimeParam = callIn(input.value)?.kind.startsWith("runtime.");
          if (runtimeParam && guest) {
            // A guest hears no timeline: a game-wide one is the other classes' only.
            if (gameField) continue;
            fail(input, "A guest class has no runtime params: a card hears no change.");
          }
          if (typeof input.value === "number") (game.literals ??= []).push({ name, value: u32(input, "literal param") });
          else game.fields.push({ ...param(input, name), name, scope: "local", section, ownerClass: classInfo.code, fieldCode: ++fieldCode });
          if (game.fields.length > maxEntries) fail(input, `At most ${maxEntries} scalar fields are supported per class.`);
          if (runtimeParam) {
            const label = gameField ? name : `${classInfo.name}.${name}`;
            const { min, max, value } = game.fields[game.fields.length - 1];
            if (!runtimeParams.has(label)) runtimeParams.set(label, { call: callIn(input.value)!, min: min!, max: max!, value, fields: [] });
            runtimeParams.get(label)!.fields.push({ game, code: game.fields.length });
          }
          continue;
        }
        const codec = callIn(input.value);
        const factory = codec?.kind.replace(/^state\./, "");
        if (!codec || !factory || !stateTypes.includes(factory)) fail(input, `Declare each field with a type: ${stateTypes.join(", ")}.`);
        const { scope } = groups.get(name)!;
        const lvar = scope === "environment" && (factory === "Max" || factory === "KeyedCounter");
        if (factory === "ring" || factory === "stack" || factory === "array") {
          if (scope !== "local") fail(codec, `A ${factory} is only in the group local.`);
          (game.containers ??= []).push(container(codec, name, factory));
          continue;
        }
        const shared = scope === "global" && sharedKinds.find(kind => kind === factory && kind !== "Flag");
        if (shared) {
          sharedValues.push(sharedValue(codec, name, shared, singleton && section === "state" && !gameField));
          continue;
        }
        if (!["number", "Flag", "GCounter", "device"].includes(factory) && !lvar) {
          fail(codec, `The group ${scope} has no ${factory}: it holds number, Flag, GCounter and device.`);
        }
        if (factory === "device") {
          // A device id (docs/state.md): none at first, six bytes in the state.
          if (scope === "environment") fail(codec, "Declare device id fields in a device class's state.");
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
        if (scope === "environment" && (!singleton || codecKind === "number")) {
          fail(codec, "The group environment holds Flags, GCounters, Maxes and KeyedCounters, in the singleton class.");
        }
        if (scope === "global") {
          fullOnly.push({ node: nodeOf(codec), what: `global field "${name}"`, why: "games with a partial root have no global scope" });
        }
        if (scope === "neighborhood" && definition === rootDefinition) {
          fullOnly.push({ node: nodeOf(codec), what: `neighborhood field "${name}" of the root class`,
            why: "the root never moves, so no device would read it" });
        }
        if (codecKind === "max" || codecKind === "keyed") {
          partialOnly.push({ node: nodeOf(codec), what: `${factory} "${name}" in the group environment` });
        }
        if (codecKind === "keyed") {
          if (codec.args.length < 1 || codec.args.length > 2) fail(codec, "KeyedCounter requires a setup key and optional labels.");
          const key = literalOf(argOf(codec, 0));
          if (typeof key !== "string") fail(argOf(codec, 0), "Use a nonempty literal setup key.");
          shortString(argOf(codec, 0), key, "setup bundle key");
          // The counter reads only the key's range, not a value of the root's row; it still shares the key's labels.
          const use = { node: codec, kind: "number" as const, min: 0, max: maxU32,
            labels: bundleLabels(argOf(codec, 1), "number", 0, maxU32), source: "row" as const };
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
        // A field that only names a setup number takes its range.
        const start = codecKind === "number" && codec.args.length === 1 && callIn(initial?.value, "setup.number");
        if (start) ({ min, max } = setupNumber(start).range ?? { min, max });
        const init = codecKind === "max" && !initial
          ? { kind: "literal" as const, value: min } : initializer(initial, codecKind === "max" ? "number" : codecKind, min, max, name);
        const metadata = { name, scope, section, initializer: init, ownerClass: classInfo.code, fieldCode: ++fieldCode };
        if (codecKind === "number") {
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
    gameField = false;
    return { definition, game };
  });

  /** A class's state by name, each in its group: `state: { local: { ... }, global: { ... } }`. */
  function stateGroups(input: Expr | undefined): Map<string, { scope: FieldScope; codec: Expr }> {
    const out = new Map<string, { scope: FieldScope; codec: Expr }>();
    const groups = input ? properties(input, ["local", "neighborhood", "global", "environment"], "state") : new Map<string, Expr>();
    for (const [scope, group] of groups) {
      const codecs = entriesOf(group);
      if (!codecs) fail(group, `Declare the group ${scope} as a static object of types.`);
      for (const [name, codec] of codecs) {
        const other = out.get(name);
        if (other) fail(codec, `"${name}" is in two groups, ${other.scope} and ${scope}: a name is in one.`);
        out.set(name, { scope: scope as FieldScope, codec });
      }
    }
    return out;
  }

  /**
   * `Sum(initial?)`, or `Bounded|Max|Min|Latest({ min, max }, initial?)` in the group global: a shared value
   * (docs/state.md), `declarable` in the singleton class's state. A Min starts at `max`, the others at `min`.
   */
  function sharedValue(codec: Call, name: string, kind: SharedValue["kind"], declarable: boolean): SharedValue {
    if (!declarable) fail(codec, "Declare shared values in the singleton class's state.");
    fullOnly.push({ node: nodeOf(codec), what: `shared value "${name}"`, why: kind === "Max" || kind === "Sum"
      ? `there, declare it as ${kind === "Max" ? "Max" : "GCounter"} in the group environment`
      : kind === "Min" ? "no LVar that keeps a minimum is built" : "any device may lower it or overwrite it, so its changes need an order" });
    const range = kind === "Sum" ? undefined : properties(argOf(codec, 0), ["min", "max"], `${kind} bounds`);
    const min = range ? u32(range.get("min"), `${kind} minimum`, 0, maxShared) : 0;
    const max = range ? u32(range.get("max"), `${kind} maximum`, min, maxShared) : maxShared;
    const initial = argOf(codec, range ? 1 : 0);
    if (codec.args.length > (range ? 2 : 1)) fail(codec, `${kind} takes ${range ? "a range and " : ""}an optional initial value.`);
    const value = initial ? u32(initial, `${kind} initial value`, min, max) : kind === "Min" ? max : min;
    return { name, kind, min, max, value };
  }

  /**
   * `ring|stack(capacity, element)` or `array(size, element, fill?)` (docs/state.md):
   * an element is `device()`, 48 bits, or `{ min, max, bits }` of at most 32 bits, by default the fewest whose
   * all-ones pattern, the empty slot, lies above `max` (at most 32). A range that reaches the all-ones pattern is refused.
   */
  function container(codec: Call, name: string, kind: Container["kind"]): Container {
    const [capacityNode, elementNode, fillNode] = argsOf(codec);
    if (codec.args.length < 2 || codec.args.length > (kind === "array" ? 3 : 2)) {
      fail(codec, `${kind} takes a capacity and an element${kind === "array" ? ", then an optional fill value" : ""}.`);
    }
    const capacity = u32(capacityNode, `${kind} capacity`, 1, 255);
    const device = !!callIn(elementNode.value, "state.device");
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
   * A class's physical state, in name order (docs/rules.md): what its poll
   * function reports and its events may read, each value with a range like an event input's.
   */
  function physicalFields(input: Expr, definition: object, name: string, guest: boolean): PhysicalField[] {
    const codecs = entriesOf(input);
    if (!codecs) fail(input, "Declare a device class's physical state as a static object of codecs.");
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
    keys, environment, shared: sharedValues, adapters: adapterDeclarations(), neighborhood: neighborhoodDeclaration(), deviceTypes: budgets(), hostInterfaces: declaredInterfaces,
    ...(allowPause !== undefined ? { allowPause } : {}), ...(pausedEvents ? { pausedEvents } : {}),
    ...(reconciliation ? { remoteReconciliation: reconciliation } : {}),
    ...(expectedHours !== undefined ? { expectedHours } : {}),
  };

  // Timing per interaction and distance thresholds per device type; see docs/rules.md.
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

  // RAM budgets of the neighbor and transaction tables per device type, and the interfaces it hosts.
  function budgets(): DeviceTypeBudget[] {
    const byType = entriesOf(deviceTypesNode);
    if (deviceTypesNode && !byType) fail(deviceTypesNode, "Declare deviceTypes as a static object of device types.");
    return [...byType ?? []].flatMap(([deviceType, node]) => {
      shortString(node, deviceType, "device type");
      const entries = properties(node, ["neighborhoodBytes", "transactionBytes", "hosts"], "device type");
      const hosts = entries.get("hosts");
      if (hosts) {
        declaredInterfaces[deviceType] = (itemsOf(hosts) ?? []).map(item => {
          const value = literalOf(item);
          if (!interfaceNames.includes(value as string)) fail(item, `A device type hosts ${interfaceNames.map(name => `"${name}"`).join(" or ")}.`);
          return value as string;
        });
        if (!declaredInterfaces[deviceType].length) fail(hosts, "List the interfaces the device type hosts, such as [\"nfc\"].");
      }
      if (!entries.has("neighborhoodBytes") && !entries.has("transactionBytes")) return [];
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
      const source = uses[0].source;
      const elsewhere = uses.find(use => use.source !== source);
      if (elsewhere) {
        fail(elsewhere.node,
          `Setup key "${name}" is read from more than one of a row, the game-wide values and an identifier.`);
      }
      if (source === "identifier" && uses.some(use => !use.labels)) {
        fail(uses.find(use => !use.labels)!.node, `Setup key "${name}" is read from an identifier, so it needs labels.`);
      }
      const min = Math.max(...uses.map(use => use.min));
      const max = Math.min(...uses.map(use => use.max));
      // A key is read by name alone, so two fields may share one unawares, in classes that have nothing else to do with each other.
      const stated = uses.filter(use => use.min > 0 || use.max < maxU32);
      const other = stated.find(use => use.min !== stated[0].min || use.max !== stated[0].max);
      const shown = (use: BundleUse) => {
        const { file, line } = placeOf(nodeOf(use.node));
        return `${use.min} to ${use.max} (${file}:${line})`;
      };
      if (min > max) {
        const low = uses.find(use => use.min === min)!;
        const high = uses.find(use => use.max === max)!;
        fail(uses[uses.length - 1].node, `Setup key "${name}" has no value allowed by every field using it: ${shown(high)}, ` +
          `${shown(low)}. Fields of one name read one key; rename one if they are apart.`);
      }
      if (other) {
        report(nodeOf(other.node), setupKeyCode, `Setup key "${name}" is read with two ranges, ${shown(stated[0])} and ` +
          `${shown(other)}: a setup's value must be in both, ${min} to ${max}. Rename one if they are apart.`, ts.DiagnosticCategory.Warning);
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
      if (source !== "row") descriptor.source = source;
      return { key, name, kind, min, max, labels, ...source === "row" ? {} : { source } };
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
  // The organizer's change of a runtime param is one too, by a name no author may give.
  const paramEvents = [...runtimeParams].map(([label, { call, min, max }]) => ({ call, timelineEvent: {
    name: `param ${label}`, code: 0, data: [{ name: "value", code: 1, min, max, count: 1, payloadWord: 1 }], once: false, param: true,
    sourceNode: nodeOf(call) } as RootTimelineEvent }));
  const timelineEvents = [...paramEvents, ...timelineEventCalls.map(call => {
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
  })].sort((a, b) => a.timelineEvent.name < b.timelineEvent.name ? -1 : 1);
  timelineEvents.forEach((item, index) => {
    if (index && timelineEvents[index - 1].timelineEvent.name === item.timelineEvent.name) {
      fail(item.call, `Duplicate timeline event "${item.timelineEvent.name}".`);
    }
    item.timelineEvent.code = index + 1;
  });
  metadata.timelineEvents = timelineEvents.map(item => item.timelineEvent);

  const requests = requestCalls.map(call => {
    const name = nameOf(argOf(call, 0), "request name");
    const captures = dataCaptures(argOf(call, 1), "request data");
    return { call, rule: requestRules.get(call)!, name, code: 0, captures };
  }).sort((a, b) => a.name < b.name ? -1 : 1);
  requests.forEach((item, index) => {
    if (index && requests[index - 1].name === item.name) fail(item.call, `Duplicate request "${item.name}".`);
    item.code = index + 1;
  });

  /**
   * A transaction that rules of class `initiator` start with a neighbor of class `responder` (`startTransaction`), coded
   * in the order the rules are read. `words` are what its offer carries, by what reads them (`wordOf`).
   */
  type DeclaredTransaction = {
    call: Call; name: string; code: number; initiator: object; responder: object; onPart: "loss" | "doubling"; giveUpAfter: number;
    data: Capture[]; words: Map<string, Capture>;
    legs: Record<"initiator" | "responder", TransactionRole["legs"]>;
    /** The request's action, and the rest of the chain. */
    settled?: Expr; response?: Call; error?: Call; isNeighbor(ref: Ref): boolean;
  };
  const transactions: DeclaredTransaction[] = [];
  const isTransaction = (call: Call | undefined) => call?.kind === "transaction" || !!call?.kind.startsWith("Transaction.");
  /** The calls of a transaction's chain, in order, after `transaction(options)` itself, the first. */
  function transactionChain(last: Call): Call[] {
    const chain = [last];
    while (chain[0].kind !== "transaction") chain.unshift(callOf(chain[0].owner)!);
    return chain;
  }
  /** A half's arguments, `request` or `response`: an action, or a condition and an action. */
  function halfOf(call: Call): { condition?: Expr; action: Expr } {
    const name = call.kind.slice("Transaction.".length);
    if (call.args.length < 1 || call.args.length > 2) fail(call, `${name} takes an action, or a condition and an action: ${name}(condition, action).`);
    // A lone callback could be either; taken for the action, a condition would hold always.
    if (call.args.length === 1 && callIn(call.args[0], "run")) {
      fail(argOf(call, 0), `${name} with a JS callback takes a condition and an action: ${name}(condition, action), or ${name}(run(() => true), action).`, callbackCode);
    }
    return call.args.length === 2 ? { condition: argOf(call, 0), action: argOf(call, 1)! } : { action: argOf(call, 0)! };
  }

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

  /** Lowers a class's rules; the function it returns lowers its parts in transactions, once every class's rules are read. */
  function lowerEvents(definition: object, game: GameModel): () => void {
    const events = eventsByClass.get(definition)!;
    /** The field a handle stands for: a game-wide value (`game.params.x`) is every class's own param. */
    const fieldOf = (value: unknown): FieldRef | undefined => {
      const ref = fieldRefOf(value);
      return ref && callOf(ref.cls)?.kind === "defineGameParams" ? { ...ref, cls: definition } : ref;
    };
    const fieldCodes = new Map(game.fields.map(({ name, section }, index) => [`${section}.${name}`, index + 1]));
    const targetCodes = new Map(game.targets
      .map(({ name, scope }, index) => [`${scope === "environment" ? "environment" : "state"}.${name}`, index + 1]));

    // The scope rule: a class reads another class's fields only through its neighbors, observe or an LVar threshold, and writes them
    // only by contributing to an LVar or sending a request. This holds in games with a partial or a full root alike.
    function refuseForeign(node: Where, input: Expr, access: "read" | "write"): void {
      const ref = fieldOf(input.value);
      if (!ref || ref.cls === definition || !isClass(ref.cls)) return;
      fail(node, access === "read"
        ? `A class reads another class's fields only through its neighbors, observe or an LVar threshold; "${ref.name}" is not this class's.`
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

    /** A container of this class's state (docs/state.md), 1-based. */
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

    /** A shared value of the package, 1-based. */
    function sharedCode(value: unknown): number | undefined {
      const ref = fieldOf(value);
      const index = ref?.section === "state" && ref.cls === root?.definition ? sharedValues.findIndex(item => item.name === ref.name) : -1;
      return index < 0 ? undefined : index + 1;
    }

    /** The shared value a guard or action uses, and whether its rule may. */
    function usesShared(call: Call, context: Context): number {
      if (context === "transaction") {
        fail(call, "A transaction's halves change their own two devices: change a shared value beside it, as [transaction(...), boss.state.hp.add(1)], " +
          "and test one in its rule's precondition.");
      }
      if (!["event", "root"].includes(context) || game.guest) {
        fail(call, "Only events read and change shared values yet: not reactions, request rules or guests.");
      }
      return sharedCode(call.owner)!;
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

    /** `unnamed`: a read the author gave no name, an aggregate in the rule itself, which no JS callback sees. */
    type CaptureSlot = { descriptor: Capture; list: boolean; unnamed?: boolean };
    /**
     * `matches`: whether a capture is the binding's (timeline event and transaction data are `note.data.x`, not a
     * capture binding's).
     * `resolve`: a neighbor binding's slot for `n.id` or `n.state.f`, made the first time the event reads it.
     * `present`: the event runs only with a neighbor bound.
     */
    type Binding = {
      call: Call; slots: Map<string, CaptureSlot>; matches?: (ref: Extract<Ref, { kind: "capture" }>) => boolean;
      resolve?: (ref: Ref, at: Expr) => CaptureSlot | undefined;
      neighbor?: { present: boolean };
      /** A neighbor binding: whether `value` stands for the bound neighbor (`neighborBinding`). */
      subject?: (value: unknown) => boolean;
      /** Records every value a JS callback may read of the binding's neighbor. */
      readAll?: (at: Expr) => void;
      /** Whether the device makes the event, and so records what its neighbors advertise (`aggregateSlot`). */
      made?: boolean;
      /** In a transaction's rules: whether `ref` is the other side's device id. */
      counterpart?: (ref: Ref) => boolean;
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
      if (!kind?.startsWith("neighborhood") && kind !== "global") {
        fail(node, "Only neighborhood and global reads (cls.near.max, a bound neighbor's state, observe.global) are heard at a time.");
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

    const aggregates: Record<string, ObservationKind> = {
      "Reach.max": "neighborhoodMax", "Reach.sum": "neighborhoodSum", "Reach.count": "neighborhoodCount",
    };

    /** Refuses to read `met`'s devices if they are guests, as only a host holds them (docs/cards.md). */
    function hosted(met: GameModel, call: Call): void {
      if (!met.guest || met.guest.hosts.includes(game.classInfo!.code - 1)) return;
      fail(call, `Only its hosts read guest class "${met.classInfo!.name}": "${game.classInfo!.name}" has no onEnter with it.`);
    }

    /** What `cls.near.max(field)`, `sum(field)` or `count()` records: over the class's devices that far, and passing its `where`. */
    function aggregate(call: Call): Pick<Capture, "min" | "max"> & { observe: NonNullable<Capture["observe"]> } {
      const kind = aggregates[call.kind];
      const method = call.kind.slice("Reach.".length);
      if (game.guest) fail(call, "A guest class has no radio and hears no residents: it cannot read them.");
      const { cls, range: rangeName, where: whereNode } = encounterTarget(ownerOf(call), method);
      const met = games.find(item => item.definition === cls)?.game;
      if (!met) fail(call, "Read a device class of this package.");
      if (definition === rootDefinition || cls === rootDefinition) {
        fail(call, "The root class takes no part in neighborhood interactions: the root never moves.", scopeRuleCode);
      }
      hosted(met, call);
      const observe = { range: ranges.indexOf(rangeName as typeof ranges[number]),
        ...(whereNode ? { where: conditions(whereNode, met, cls) } : {}) };
      // A device hears far fewer neighbors than two bytes count.
      if (kind === "neighborhoodCount") return { min: 0, max: 0xffff, observe: { kind, code: met.classInfo!.code - 1, ...observe } };

      const ref = fieldOf(argOf(call, 0)?.value);
      const field = ref?.cls === cls && ref.section === "state"
        ? [...met.fields, ...met.targets].find(item => item.name === ref.name && item.section === "state" && item.ownerClass === met.classInfo!.code)
        : undefined;
      if (!field || field.scope !== "neighborhood") {
        fail(argOf(call, 0), `${method} reads a neighborhood field of class "${met.classInfo!.name}", which its devices advertise.`);
      }
      const target = "kind" in field ? field : undefined;
      const scalar = target ? undefined : field as GameModel["fields"][number];
      if (scalar?.codecKind === "device") {
        fail(argOf(call, 0), `${method} reads numbers; "${field.name}" is a device id field, which a neighbor binding reads.`);
      }
      // A full root keeps a monotonic field in its stable ledger, which a device does not advertise.
      if (target) partialOnly.push({ node: nodeOf(call), what: `${method} of monotonic field "${field.name}"` });
      // A sum may exceed the field's range; the device saturates it at u32.
      const bounds = kind === "neighborhoodSum" ? { min: 0, max: maxU32 }
        : { min: scalar?.min ?? 0, max: (target ? target.kind === "flag" : scalar!.codecKind === "flag") ? 1 : scalar?.max ?? maxU32 };
      return { ...bounds, observe: { kind, code: field.ownerClass! * 0x1_0000 + field.fieldCode!, ...observe } };
    }

    /** An aggregate where a rule uses it, recorded with its event; one it uses twice, once. Undefined for anything else. */
    function aggregateSlot(input: Expr, captures: Binding | undefined): CaptureSlot | undefined {
      const call = callIn(input.value);
      if (!call || !(aggregates[call.kind] || observations[call.kind])) return;
      if (!captures?.made) {
        fail(input, "Only a device's events and ticks read other devices: a reaction, and a request's or transaction's rule, records none.");
      }
      // Once per rule: the input's own, if it names the same read.
      const once = (name: string, read: Pick<Capture, "min" | "max" | "observe">) =>
        [...captures.slots.values()].find(slot => JSON.stringify(slot.descriptor.observe) === JSON.stringify(read.observe)) ??
          Object.assign(extra(captures, name, read), { unnamed: true });

      if (observations[call.kind]) {
        const { min, max, observe } = observation(call, "", 0);
        const slot = observe!.slot ? `, ${JSON.stringify(observe!.slot)}` : "";
        return once(`${call.kind}(${fieldOf(argOf(call, 0)?.value)!.name}${slot})`, { min, max, observe });
      }
      const read = aggregate(call);
      const { range, where } = read.observe;
      const cls = games.find(item => item.definition === encounterTarget(ownerOf(call), "").cls)!.game.classInfo!.name;
      const field = fieldOf(argOf(call, 0)?.value)?.name ?? "";
      const name = `${ranges[range!]}.${call.kind.slice("Reach.".length)}(${cls}${field && `.${field}`})`;
      return once(where ? `${name} where ${JSON.stringify(where)}` : name, read);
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
        if (!call) fail(expression, "A neighbor's where is an atLeast, atMost or is test, or an all of them.");
        tests.push(call);
      };
      visit(input);
      return tests.map(test => {
        const kind = test.kind;
        if (kind !== "ReadableU32Field.atLeast" && kind !== "ReadableU32Field.atMost" && kind !== "ReadableU32Field.is") {
          fail(test, "A neighbor's where tests its neighborhood fields with atLeast, atMost or is of a literal.");
        }
        const ref = fieldOf(test.owner);
        const field = ref && ref.cls === boundDefinition && ref.section === "state"
          ? bound.fields.find(item => item.name === ref.name && item.section === "state") : undefined;
        if (!field || field.scope !== "neighborhood") {
          fail(test, `A neighbor's where tests neighborhood fields of class "${bound.classInfo!.name}", which it advertises.`);
        }
        const value = u32(argOf(test, 0), "where operand");
        const code = field.ownerClass! * 0x1_0000 + field.fieldCode!;
        return { code, min: kind === "ReadableU32Field.atMost" ? 0 : value, max: kind === "ReadableU32Field.atLeast" ? maxU32 : value };
      });
    }

    /**
     * A neighbor binding: the `cls.near` or `cls.near.where(test)` an event uses (`call`), or the one an `onEnter` or
     * `onLeave` meets,
     * whose callback's second parameter is the binding; there the fields and id of the class itself, unless it
     * meets its own, are the neighbor's too. Naming the same reach again names the same neighbor. Its owner word first; each value it reads, and its heard time, as the event
     * reads them. In an onEnter or onLeave event it is always bound, so its owner is at least 1.
     */
    function neighborBinding(call: Call, encounter?: "enter" | "leave", use?: unknown): Binding {
      if (definition === rootDefinition) {
        fail(call, "The root class takes no part in neighborhood interactions: the root never moves.", scopeRuleCode);
      }
      const met = encounterTarget(encounter ? argOf(call, 0)! : { value: use, at: { call, path: [] } }, encounter === "leave" ? "onLeave" : "onEnter");
      const boundDefinition = met.cls;
      // The callback's second parameter, the binding, is the neighbor, and so is the class met by its own name; but of a
      // class meeting its own, `self` and the class are this device.
      const byClass = !!encounter && boundDefinition !== definition;
      const same = reachKey(encounter ? call.args[0] : use);
      const isSubject = (value: unknown) => callOf(value) === call || (byClass && value === boundDefinition) ||
        (!!reachOf(value) && reachKey(value) === same);
      const bound = games.find(item => item.definition === boundDefinition)?.game;
      if (!bound) fail(call, "Bind a device class of this package.");
      // A visit binds a guest's event to its host (docs/cards.md).
      if (game.guest && !game.guest.hosts.includes(bound.classInfo!.code - 1)) {
        fail(call, "A guest class has no radio and hears no residents: it binds only its host.");
      }
      hosted(bound, call);
      if (boundDefinition === rootDefinition) {
        fail(call, "The root class takes no part in neighborhood interactions: the root never moves.", scopeRuleCode);
      }
      const range = met.range === undefined ? ranges.length - 1 : ranges.indexOf(met.range as typeof ranges[number]);
      const whereNode = met.where;
      if (game.guest && whereNode) {
        fail(whereNode, "A guest's binding has no where: a visit binds its host whatever it advertises.");
      }
      const where = whereNode ? conditions(whereNode, bound, boundDefinition) : [];
      // Its 6-byte device id.
      const owner: CaptureSlot = { list: false, descriptor: {
        name: "id", code: 1, min: 0, max: maxId, count: 1, payloadWord: 1, id: true,
        observe: { kind: "neighbor", code: bound.classInfo!.code - 1, range, where },
      } };
      // An encounter's neighbor is always bound: no `present` guard is needed for it.
      const captures: Binding = { call, slots: new Map([["id", owner]]), neighbor: { present: !!encounter },
        subject: isSubject };
      captures.resolve = (ref, at) => {
        if (ref.kind === "capture" && isSubject(ref.binding) && ref.name === "id") return owner;
        if (ref.kind === "classId" && byClass && ref.cls === boundDefinition) return owner;
        const value = ref.kind === "neighborValue" && isSubject(ref.binding) ||
          ref.kind === "field" && byClass && ref.cls === boundDefinition && ref.section === "state";
        return value ? read((ref as { name: string }).name, at) : undefined;
      };
      captures.readAll = at => {
        if (encounter === "leave") return;
        for (const field of bound.fields) if (field.section === "state" && field.scope === "neighborhood") read(field.name, at);
      };
      const read = (name: string, at: Expr): CaptureSlot => {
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
      "observe.global": { kind: "global", scope: "global" },
    };

    function observation(call: Call, name: string, code: number): Capture {
      const kindName = call.kind;
      const { kind, scope } = observations[kindName];
      if (kind === "global") {
        fullOnly.push({ node: nodeOf(call), what: "observe.global", why: "a game with a partial root has no global state" });
      } else if (kind === "environment") {
        partialOnly.push({ node: nodeOf(call), what: kindName });
      }
      if (game.guest) fail(call, "A guest class has no radio and hears no residents: it cannot read them.");
      const ref = fieldOf(argOf(call, 0)?.value);
      const shown = kind === "global" ? sharedCode(ref && argOf(call, 0)!.value) : undefined;
      if (shown !== undefined) {
        const { min, max } = sharedValues[shown - 1];
        return { name, code, min, max, count: 1, observe: { kind, code: shown - 1 } };
      }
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
      if (target && kind === "global") partialOnly.push({ node: nodeOf(call), what: `${kindName} of monotonic field "${ref!.name}"` });
      if (kind === "environment") {
        if (call.args.length !== (target?.kind === "keyed" ? 2 : 1)) {
          fail(call, target?.kind === "keyed" ? "Read a KeyedCounter at a slot: observe.environment(field, slot)."
            : "observe.environment takes a slot only for a KeyedCounter.");
        }
      } else if (call.args.length !== 1) fail(call, `${kindName} takes one field.`);
      const flag = target ? target.kind === "flag" : (field as { codecKind?: string }).codecKind === "flag";
      const low = target ? target.kind === "max" ? target.min ?? 0 : 0 : (field as { min?: number }).min ?? 0;
      const high = flag ? 1 : target ? target.kind === "max" ? target.max ?? maxU32 : maxU32 : (field as { max?: number }).max ?? maxU32;
      const slot = target?.kind === "keyed" ? keyedSlot(argOf(call, 1), target, undefined, "event") : undefined;
      return {
        name, code, min: low, max: high, count: 1,
        observe: { kind, code: field.ownerClass! * 0x1_0000 + field.fieldCode!, ...(slot ? { slot } : {}) },
      };
    }

    function binding(input: Expr): Binding {
      const call = callIn(input.value);
      const kind = call?.kind;
      const values = entriesOf(argOf(call!, kind === "DeviceClass.input" ? 1 : 0));
      if (!call || !values || values.size > maxEntries) {
        fail(call ?? input, `Captures require a static object with up to ${maxEntries} distinct keys.`);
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
        if (spec && specKind && (specKind in observations || specKind in aggregates)) {
          if (kind !== "DeviceClass.input") fail(value, "random.capture takes draws alone: an event's values are its input's, cls.input(name, values).");
          const code = slots.size + 1;
          const slot = { list: false, descriptor: specKind in aggregates ? { name, code, count: 1, ...aggregate(spec) }
            : observation(spec, name, code) };
          if (++elements > maxElements) fail(value, `At most ${maxElements} capture elements are supported per event.`);
          slots.set(name, slot);
          reads.push(slot);
          continue;
        }
        if (specKind === "event.device") {
          // A 6-byte device id input, such as a card adapter's host.
          if (kind !== "DeviceClass.input") fail(value, "random.capture takes draws alone: an event's values are its input's, cls.input(name, values).");
          elements += 1;
          if (elements > maxElements) fail(value, `At most ${maxElements} capture elements are supported per event.`);
          slots.set(name, { list: false, descriptor: { name, code: slots.size + 1, min: 0, max: maxId, count: 1,
            id: true, payloadWord: inputWords + 1 } });
          inputWords += 1;
          continue;
        }
        const recorded = specKind === "event.u32" || specKind === "event.list";
        if (recorded && kind !== "DeviceClass.input") fail(value, "random.capture takes draws alone: an event's values are its input's, cls.input(name, values).");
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

    /** A number fixed in the event's record: a physical field, one of the neighbor an encounter meets, or an aggregate. */
    function fixedSlot(input: Expr, captures: Binding | undefined): CaptureSlot | undefined {
      const ref = refOf(input.value);
      return ref && captures?.resolve?.(ref, input) || physicalSlot(input, captures) || aggregateSlot(input, captures);
    }

    function captureSlot(input: Expr, captures: Binding | undefined): CaptureSlot {
      const ref = refOf(input.value);
      const bound = ref && captures?.resolve?.(ref, input) || aggregateSlot(input, captures);
      if (bound) return bound;
      const own = ownCapture(captures, ref);
      const other = ref && "binding" in ref && reachOf(ref.binding);
      if (other) {
        fail(input, captures?.made ? "This rule binds another neighbor: a rule has one."
          : "Only a device's events and ticks bind a neighbor: a reaction, and a request's or transaction's rule, has none.");
      }
      if (!own) fail(input, "The operand must be a value of this event: of the input, timeline event or request it is on.");
      const slot = captures!.slots.get(own.name);
      if (!slot) fail(input, `Unknown capture "${own.name}".`);
      return slot;
    }

    /**
     * A device id an id field takes or is compared with: a neighbor binding's `.id` (in a transaction's rules, the other
     * side's), a bound neighbor's device field, an `event.device()` input, `self.id`, or a device field of this class.
     * Undefined for anything else.
     */
    function idOperand(input: Expr | undefined, captures: Binding | undefined): Operand | undefined {
      const element = containerElement(input);
      if (element) return element.device ? { value: 0, container: element.container, position: element.position } : undefined;
      const ref = refOf(input?.value);
      if (!input || !ref) return;
      // `self.id`, or this class's own `cls.id`: this device's.
      if (ref.kind === "self" || (ref.kind === "classId" && ref.cls === definition)) return { value: 0, self: true };
      if (captures?.counterpart?.(ref)) return { value: 0, counterpart: true };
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
        fail(input, "A device id comes from a neighbor binding's id, a bound neighbor's device field, " +
          "an event.device() input, self.id or a device field.");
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
      const bound = input && fixedSlot(input, captures);
      if (bound) return { value: 0, capture: bound.descriptor.code, element: 0 };
      if (input && ref) {
        const code = scalarCode(input.value);
        if (code !== undefined) return { value: 0, valueField: code };
        if (ref.kind === "field") {
          refuseForeign(input, input, "read");
          if (game.guest && callIn(input.value)?.kind.startsWith("runtime.")) {
            fail(input, "A guest class has no runtime params: a card hears no change.");
          }
          fail(input, "Use a numeric scalar field from this device class as the operand.");
        }
        const slot = captureSlot(input, captures);
        if (slot.list) fail(input, "Select a captured list element with a literal .at(index) call.");
        return { value: 0, capture: slot.descriptor.code, element: 0 };
      }
      fail(input, "An update amount must be a literal u32, a numeric device field, or a registered capture.");
    }

    // A KeyedCounter slot: a literal of the key's range or a param of the key's name; in root rules also
    // request data within the key's range.
    function keyedSlot(input: Expr | undefined, target: Target, captures: Binding | undefined, context: Context): Operand {
      const range = `${target.min} through ${target.max}`;
      const usage = `A slot of KeyedCounter "${target.name}" is a literal from ${range} or a setup param named ` +
        `"${target.key}"${onRoot(context) ? ", or request data or event input within that range" : ""}.`;
      if (!input) fail(input, usage);
      if (literalOf(input) !== undefined) return { value: u32(input, `slot of "${target.name}"`, target.min, target.max) };
      const code = scalarCode(input.value);
      if (code !== undefined) {
        const field = game.fields[code - 1];
        const init = field.initializer;
        if (field.section !== "params" || init?.kind !== "bundle" || init.name !== target.key) fail(input, usage);
        return { value: 0, valueField: code };
      }
      if (!onRoot(context)) fail(input, usage);
      const slot = captureSlot(input, captures);
      if (slot.descriptor.min < target.min! || slot.descriptor.max > target.max!) fail(input, usage);
      return { value: 0, capture: slot.descriptor.code, element: 0 };
    }

    // JS callbacks (docs/screens.md). A guard callback stands among the guards as a call of kind "callback",
    // which only `predicates` reads.
    const callbackGuards = new Map<Call, Expr>();
    function callbackGuard(expression: Expr): Call {
      const call = { kind: "callback", args: [expression.value], owner: undefined, site: new Error() } as unknown as Call;
      callbackGuards.set(call, expression);
      return call;
    }
    /**
     * The parts of its argument a JS callback names (docs/screens.md): they are
     * all it gets, so they are read from its signature, never from its body.
     */
    function callbackParts(node: ts.SignatureDeclaration, expression: Expr): CallbackPart[] {
      const parameters = node.parameters.filter(item => !(ts.isIdentifier(item.name) && item.name.text === "this"));
      const [parameter] = parameters;
      if (!parameter) return [];
      const names = ts.isObjectBindingPattern(parameter.name) && parameters.length === 1 ? parameter.name.elements.map(item => {
        const name = item.propertyName ?? item.name;
        return !item.dotDotDotToken && ts.isIdentifier(name) ? name.text : undefined;
      }) : [undefined];
      const unknown = names.find(name => !callbackPartNames.some(part => part === name));
      if (names.length && names.some(name => !callbackPartNames.some(part => part === name))) {
        fail(expression, `A JS callback names the parts it takes, as ({ local, inputs }) => …: ${
          unknown ? `"${unknown}" is none` : parameters.length > 1 ? "it has another parameter" : "its parameter must list them in braces"}. They are ${callbackPartNames.join(", ")}.`, callbackCode);
      }
      return callbackPartNames.filter(part => names.includes(part));
    }
    /** Records one use of a JS callback, with the captures of its parts; its 1-based code in `game.callbacks`. */
    function useCallback(expression: Expr, captures: Binding | undefined, role: Callback["role"], context: Context,
      allowed: { physical?: boolean } = {}): number {
      const node = callbackNode(expression);
      const parts = callbackParts(node, expression);
      const api = parts.includes("api");
      const effects = api && role === "action" ? apiEffects(context) : [];
      // What a part may hold is recorded with the event: the build does not read which of it the callback uses.
      if (parts.includes("neighbor")) {
        if (!captures?.neighbor) fail(expression, "This handler binds no neighbor: its callback has no `neighbor`.", callbackCode);
        captures.readAll?.(expression);
      }
      if (parts.includes("physical")) {
        if (!captures || !(allowed.physical ?? (context === "event" || context === "reaction"))) {
          fail(expression, "This handler reads no physical state: its callback has no `physical`.", callbackCode);
        }
        for (const [index, field] of (game.physical ?? []).entries()) {
          extra(captures, `physical.${field.name}`, { min: field.min, max: field.max, observe: { kind: "physical", code: index } });
        }
      }
      const used = [...captures?.slots ?? []].filter(([name, slot]) => !slot.unnamed && !name.includes("__")).flatMap(([slotName, slot]) => {
        const part = slotName.startsWith("physical.") ? "physical" : captures!.neighbor ? "neighbor" : "inputs";
        const name = part === "physical" ? slotName : `${part}.${slotName}`;
        return parts.includes(part)
          ? [{ name, code: slot.descriptor.code, count: slot.descriptor.count, ...slot.list ? { list: true } : {} }] : [];
      });
      let enclosing: Record<string, unknown> | undefined;
      try {
        enclosing = definition_.closure(expression.value)?.read();
      } catch (error) {
        fail(expression, `This JS callback's enclosing values cannot be read: ${(error as Error).message}.`, callbackCode);
      }
      (game.callbacks ??= []).push({ node, role, parts, topLevel: definition_.topLevel, captures: used, ...enclosing && Object.keys(enclosing).length ? { enclosing } : {},
        ...api ? { api, effects } : {}, ...onRoot(context) ? { root: true } : {} });
      return game.callbacks.length;
    }
    function callbackAction(expression: Expr, captures: Binding | undefined, context: Context,
      allowed?: { physical?: boolean }): Action {
      return { code: useCallback(expression, captures, "action", context, allowed), kind: "callback", value: 0 };
    }
    /**
     * What the `api` a callback gets may do where it runs (docs/screens.md): all the DSL could do
     * there. A callback that does not name it gets none, so its event records no game time for it.
     */
    function apiEffects(context: Context): CallbackEffect[] {
      const effects: CallbackEffect[] = [];
      if (onRoot(context)) {
        effects.push(...timelineEvents.filter(item => !item.timelineEvent.param).map(({ timelineEvent: { name, code, data } }) => ({ kind: "push" as const, name, code, data })));
      } else if (context !== "transaction") {
        // Only a package with a partial root declares requests.
        effects.push(...requests.map(({ name, code, captures: data }) => ({ kind: "send" as const, name, code, data })));
      }
      if (context !== "rule" && context !== "transaction") {
        for (const [name, code] of dueFields) {
          scheduled.add(name);
          effects.push({ kind: "schedule", name, code });
        }
      }
      // An operation of a shared value's kind, by its name: api.add.hp(5).
      if (["event", "root"].includes(context) && !game.guest) {
        effects.push(...sharedValues.flatMap(({ name, kind }, index) => sharedOperations[kind].map(operation =>
          ({ kind: operation, name, code: index + 1 }))));
      }
      return effects;
    }
    /** Whether a callback among actions or guards takes an `api`, which gives it the event's game time. */
    function usesApi(actions: readonly Action[], predicateCodes: readonly number[]): boolean {
      return [...actions.filter(item => item.kind === "callback").map(item => item.code),
        ...predicateCodes.map(code => game.predicates[code - 1]).filter(item => item.source === "callback").map(item => item.code)]
        .some(code => game.callbacks![code - 1].api);
    }
    /** The callback's function in the source. */
    function callbackNode(expression: Expr): ts.SignatureDeclaration {
      const node = definition_.closure(expression.value)?.node as ts.FunctionLikeDeclaration | undefined;
      if (!node) {
        fail(expression, "The build cannot find this JS callback's function: write it as an arrow function or a `function`, " +
          "not a method, in the game's own sources.", callbackCode);
      }
      if (node.asteriskToken || node.modifiers?.some(item => item.kind === ts.SyntaxKind.AsyncKeyword)) {
        fail(expression, "A JS callback runs at once: it is neither async nor a generator.", callbackCode);
      }
      return node;
    }

    /** An action's steps in order: `read` reads each DSL action, `callback` the JS callback given instead. */
    function flatten<T>(input: Expr, read: (call: Call, expression: Expr) => T, limit: number, callback: (expression: Expr) => T): T[] {
      const active = new Set<unknown>();
      const memo = new Map<unknown, T[]>();

      function visit(expression: Expr, root = false): T[] {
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
        } else {
          if (!root) refuseStep(expression);
          const given = callbackOf(expression);
          if (given) result.push(callback(given));
          else if (call) result.push(read(call, expression));
          else fail(expression, "An action must be a static field action, action array or sequence, or a JS callback, run(...).");
        }
        if (object) {
          active.delete(value);
          memo.set(value, result);
        }
        return result;
      }

      return visit(input, true);
    }

    /** The value a guard's `cls.near` was given as: its call does not hold it. */
    const reaches = new Map<Call, unknown>();

    /**
     * The `random.capture` a rule draws from (`draws`), and the neighbor it binds: the one `cls.near` (or `cls.near.where(test)`) its conditions and actions use, and whether
     * any of them reads it (`absent(cls.near)` does not). An aggregate (`cls.near.max(field)`) reads every device in reach
     * and binds none; a JS callback's `neighbor` is the one its rule's conditions name.
     */
    function neighborOf(rule: readonly unknown[]): { reach?: unknown; draws?: unknown; read: boolean } {
      const seen = new Set<unknown>();
      let reach: unknown;
      let draws: unknown;
      let read = false;
      const visit = (value: unknown, reads: boolean): void => {
        if (typeof value !== "object" || value === null || (seen.has(value) && !reachOf(value))) return;
        seen.add(value);
        if (reachOf(value)) {
          if (reach && reachKey(reach) !== reachKey(value)) {
            fail(callOf(value), "A rule binds one neighbor: this one is another class, range or where than its first.");
          }
          reach ??= value;
          read ||= reads;
          return;
        }
        const call = callOf(value);
        if (call) {
          if (call.kind === "random.capture") {
            if (draws && draws !== value) fail(call, "A rule draws from one random.capture.");
            draws = value;
            return;
          }
          if (call.kind in aggregates || call.kind === "run") return;
          // A response is the other side's rule.
          if (call.kind === "Transaction.response") return visit(call.owner, reads);
          for (const arg of call.args) visit(arg, reads && call.kind !== "absent");
          visit(call.owner, reads);
          return;
        }
        const ref = refOf(value);
        if (ref) return "binding" in ref ? visit(ref.binding, true) : undefined;
        if (Array.isArray(value)) for (const item of value) visit(item, reads);
        else if (Object.getPrototypeOf(value) === Object.prototype) for (const item of Object.values(value)) visit(item, reads);
      };
      for (const item of rule) visit(item, true);
      return { reach, draws, read };
    }

    /** A guard: a predicate call, or a `match` arm's test that its subject equals its value. */
    type Guard = Call | { node: Expr; subject: Expr; value: Expr };
    const guardKind = (guard: Guard) => "subject" in guard ? "match" : guard.kind;

    /** The conditions of the requests of the transactions that `action` starts. */
    function requestGuards(action: Expr): Call[] {
      return flatten(action, call => call, maxElements, () => undefined).flatMap(call => {
        const request = call && isTransaction(call) ? transactionChain(call).find(item => item.kind === "Transaction.request") : undefined;
        const condition = request && halfOf(request).condition;
        return condition ? readGuards(condition) : [];
      });
    }

    function readGuards(dependency: Expr): Call[] {
      const guards: Call[] = [];
      const activeGuards = new Set<unknown>();
      const visit = (expression: Expr): void => {
        const value = expression.value;
        // `c ? a : b` written as the guard reads as a condition the device tests; it runs to one of them at definition time,
        // so refuse it here. Through a const it is a choice the definition makes (docs/compiler.md).
        // `&&`, `||` and `??` between framework values are refused anywhere, by type (definition.ts).
        if (ts.isConditionalExpression(nodeOf(expression))) fail(expression, "Device classes support only static expressions.");
        if (activeGuards.has(value)) fail(expression, "A predicate conjunction cannot contain itself.");
        if (typeof value === "object" && value !== null) activeGuards.add(value);
        const call = callIn(value);
        const given = callbackOf(expression);
        if (given) {
          guards.push(callbackGuard(given));
          if (guards.length > maxEntries) fail(expression, `At most ${maxEntries} predicates are supported per event.`);
        } else if (reachOf(value)) {
          reaches.set(call!, value);
          guards.push(call!);
        } else if (call?.kind === "all") {
          if (!call.args.length) fail(call, "A predicate conjunction requires at least one dependency.");
          for (const child of argsOf(call)) visit(child);
        } else {
          if (!call || !guardKinds.includes(call.kind)) {
            fail(call ?? expression, "An event dependency must be a field atLeast or atMost predicate, a recorded read or LVar " +
              "threshold, heardWithin, a neighbor (cls.near), absent, elapsed, a JS callback in run(), or an all conjunction.");
          }
          guards.push(call);
          if (guards.length > maxEntries) fail(expression, `At most ${maxEntries} predicates are supported per event.`);
        }
        activeGuards.delete(value);
      };
      visit(dependency);
      return guards;
    }

    /** The predicates of an arm's conditions: a predicate, or a `match` arm's test. */
    const armGuards = (arm: { conditions: readonly Condition[] }) => arm.conditions.flatMap((item): Guard[] => item.subject
      ? [{ node: item.node, subject: item.subject, value: item.value! }] : readGuards(item.node));

    /**
     * A rule that is no event, its action lowered: one that branches with `guards` or `match` to its arms, of which the
     * runtime runs the first whose guard holds.
     * `read` checks each arm's actions, one rule's as a whole.
     */
    function ruleOf(action: Expr | undefined, guards: readonly Guard[], captures: Binding, context: Context, prefix: string,
      read: (actions: Action[]) => Action[] = actions => actions, allowed?: { physical?: boolean }): RuleArm & { arms?: RuleArm[] } {
      const own = predicates(guards, captures, context, prefix, undefined, allowed);
      const found = action ? arms(action) : [];
      const lower = (items: readonly Expr[]) => {
        const lowered = items.flatMap(item => flatten(item, call => readAction(call, captures, context), maxElements,
          callback => callbackAction(callback, captures, context, allowed)));
        if (lowered.length > maxElements) fail(action, `This action supports at most ${maxElements} updates.`);
        return read(lowered);
      };
      if (!found.some(arm => arm.choices.length)) return { predicates: own, apply: lower(found.flatMap(arm => arm.actions)) };
      return { predicates: own, apply: [], arms: found.map((arm, index) =>
        ({ predicates: predicates(armGuards(arm), captures, context, `${prefix}Arm${index + 1}`, undefined, allowed), apply: lower(arm.actions) })) };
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
      guards: readonly Guard[], captures: Binding | undefined, context: Context, prefix: string, due?: number,
      allowed?: { physical?: boolean }, conditions?: ReadonlySet<Guard>,
    ): number[] {
      return guards.flatMap((item, index) => {
        const name = `${prefix}${guards.length > 1 ? index + 1 : ""}`;
        const push = (predicate: Omit<Predicate, "name">) => {
          game.predicates.push({ name, ...predicate });
          return game.predicates.length;
        };
        // A `match` arm: its subject, a number or device field or a container element of this class, is its value.
        if ("subject" in item) {
          const { node, subject, value } = item;
          const element = containerElement(subject);
          if (element) {
            return push({ source: "container", code: element.container!, index: element.position, test: "is",
              ...element.device ? deviceId(value, captures) : operand(value, captures) });
          }
          const device = deviceCode(subject.value);
          if (device !== undefined) return push({ source: "equal", code: device, ...deviceId(value, captures) });
          const code = scalarCode(subject.value);
          if (code !== undefined) return push({ source: "equal", code, ...operand(value, captures) });
          const fixed = fixedSlot(subject, captures);
          if (!fixed || fixed.descriptor.id) {
            refuseForeign(node, subject, "read");
            fail(node, "match compares a number or device field of this class, an element of its container, or a physical, " +
              "bound neighbor's or aggregate number, with each value.");
          }
          const test = { code: fixed.descriptor.code, ...operand(value, captures) };
          return [push({ source: "capture", ...test }), push({ source: "captureAtMost", ...test })];
        }
        const guard = item;
        const callback = callbackGuards.get(guard);
        if (callback) return push({ source: "callback", code: useCallback(callback, captures, "predicate", context, allowed), value: 0 });
        const kind = guard.kind;
        // A physical value, one of the neighbor an encounter meets, or an aggregate is fixed in the record, so an upper bound holds
        // as firmly as a lower one and both together are equality.
        const fixed = kind.startsWith("ReadableU32Field.") ? fixedSlot(ownerOf(guard), captures) : undefined;
        if (fixed && kind !== "ReadableU32Field.isNot") {
          const test = { code: fixed.descriptor.code, ...operand(argOf(guard, 0), captures) };
          return [...kind === "ReadableU32Field.atMost" ? [] : [push({ source: "capture", ...test })],
            ...kind === "ReadableU32Field.atLeast" ? [] : [push({ source: "captureAtMost", ...test })]];
        }
        if (kind === "due") return push({ source: "due", code: due!, value: 0 });
        if (kind === "elapsed") {
          if (context !== "event" && context !== "root" && context !== "reaction") {
            fail(guard, "elapsed() guards only events and reactions: the record of a request or a transaction holds no game time.");
          }
          return push({ source: "time", code: 0, value: milliseconds(argOf(guard, 0)) });
        }
        if (kind === "ObservedValue.atLeast") {
          const slot = captureSlot(ownerOf(guard), captures);
          if (!slot.descriptor.observe) fail(guard, "Only recorded reads support atLeast.");
          return push({ source: "capture", code: slot.descriptor.code, ...operand(argOf(guard, 0), captures) });
        }
        if (kind === "present" || kind === "absent" || reachKinds.has(kind)) {
          if (!captures?.neighbor || !captures.subject!(kind === "absent" || kind === "present" ? guard.args[0] : reaches.get(guard))) {
            fail(guard, captures?.neighbor ? "This rule binds another neighbor: a rule has one."
              : "Only a device's events and ticks bind a neighbor: a reaction, and a request's or transaction's rule, has none.");
          }
          // Naming the neighbor bound already says it is there.
          if (reachKinds.has(kind)) return [];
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
        if (kind.startsWith("SharedValue.")) {
          return push({ source: "shared", code: usesShared(guard, context), test: kind === "SharedValue.atMost" ? "atMost" : "atLeast",
            ...operand(argOf(guard, 0), captures), ...conditions?.has(guard) ? { condition: true } : {} });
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
        // Equality of a number field of this class, as a device field's (docs/storage.md).
        if (kind === "ReadableU32Field.is" || kind === "ReadableU32Field.isNot") {
          const code = scalarCode(guardOwner.value);
          if (code === undefined) fail(guard, `${kind.slice("ReadableU32Field.".length)} tests a number field of this device class.`);
          return push({ source: kind === "ReadableU32Field.is" ? "equal" : "differs", code, ...operand(argOf(guard, 0), captures) });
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

    /** The event being lowered, whose transactions are named after it. */
    let lowering = "";

    /**
     * An inline transaction (docs/rules.md), started by the rule it is an action of
     * with the neighbor that rule binds. The request runs on a copy of the state and what it changes is held back until
     * the responder agrees. What the other rules read of this one (the neighbor's values; in the response, this
     * class's fields too) travels as data words.
     */
    function startTransaction(last: Call, captures: Binding | undefined, context: Context): Action {
      if (context !== "event") fail(last, "Only a device's events start a transaction: not reactions, the root's rules or a transaction's rules.");
      if (!captures?.neighbor) fail(last, "A transaction is with the neighbor its rule names: give it as a condition, .precondition(charger.near).");
      const chain = transactionChain(last);
      const call = chain[0];
      for (const item of chain) {
        const arity = arities.get(item.kind);
        if (arity !== undefined && item.args.length !== arity) fail(item, `${item.kind} requires ${arity} arguments.`);
        if (["Transaction.request", "Transaction.response", "Transaction.error"].includes(item.kind) &&
            chain.some(other => other !== item && other.kind === item.kind)) {
          fail(item, `A transaction has one ${item.kind.slice("Transaction.".length)}.`);
        }
      }
      const owner = captures.slots.get("id")!.descriptor;
      const other = games[owner.observe!.code];
      const responder = other.definition;
      if (other.game.guest && captures.call.kind !== "DeviceClass.onEnter") {
        fail(last, "A guest changes only in its visit: start the transaction in onEnter, or in a rule of the guest class.");
      }
      if (responder === definition) fail(last, "A transaction is between two different classes: one could not tell its sides apart.");
      const options = properties(argOf(call, 0), ["onPart", "giveUpAfter"], "transaction options");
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

      const isNeighbor = (ref: Ref) => ref.kind === "capture" && ref.name === "id" && captures.subject!(ref.binding) ||
        ref.kind === "classId" && ref.cls === responder;
      const data: Capture[] = [];
      const words = new Map<string, Capture>();
      const args: Operand[] = [];
      /** The data word `key`, given by `value`; `upTo` one that says the most that moves, then what did. */
      const word = (key: string, value: Expr, upTo = false, given = operand(value, captures)): number => {
        const known = words.get(key);
        if (known) return known.code;
        const source = given.capture !== undefined ? [...captures.slots.values()].find(slot => slot.descriptor.code === given.capture)!.descriptor
          : given.valueField !== undefined ? game.fields[given.valueField - 1] : given.container === undefined ? { min: given.value, max: given.value } : undefined;
        if (!source) fail(value, "A transaction carries numbers: literals, fields, inputs and a bound neighbor's values.");
        if (data.length === maxTransactionData) fail(value, `A transaction carries at most ${maxTransactionData} values to its other rules.`);
        const word: Capture = { name: `${key}__word`, code: data.length + 1, min: upTo ? 0 : source.min ?? 0,
          max: source.max ?? maxU32, count: 1, payloadWord: data.length + 1 };
        data.push(word);
        words.set(key, word);
        args.push(given);
        return word.code;
      };
      /** The rule's values that another rule of the transaction reads, as data words. */
      const carry = (value: unknown, at: Call, response: boolean, seen = new Set<unknown>()): void => {
        if (typeof value !== "object" || value === null || seen.has(value)) return;
        seen.add(value);
        const ref = refOf(value);
        if (ref) {
          const key = wordOf(ref, response, captures.subject!, responder);
          if (key) word(key, { value, at: { call: at, path: [] } });
          return;
        }
        const inner = callOf(value);
        if (isTransaction(inner)) fail(inner, "A transaction starts no other.");
        if (inner) for (const item of [...inner.args, inner.owner]) carry(item, inner, response, seen);
        else if (Array.isArray(value)) for (const item of value) carry(item, at, response, seen);
      };

      const legs: DeclaredTransaction["legs"] = { initiator: [], responder: [] };
      const add = (at: Where, role: "initiator" | "responder", field: number, gives: boolean, amount: { amount: number; datum?: number; upTo?: boolean }) => {
        const owned = role === "initiator" ? game : other.game;
        if (legs[role].some(leg => leg.field === field)) {
          fail(at, `A transaction changes a field once: "${owned.fields[field].name}" is in two of its changes.`);
        }
        legs[role].push({ field, gives, ...amount });
        if (legs[role].length > maxTransactionLegs) fail(at, `A transaction moves at most ${maxTransactionLegs} fields a side.`);
      };
      /** An amount: a literal up to `room`, or a value the offer carries. */
      const amountOf = (input: Expr, room: number): { amount: number; datum?: number } => {
        if (literalOf(input) !== undefined) return { amount: u32(input, "amount", 1, room) };
        const ref = refOf(input.value);
        // `fieldOf`: a game-wide param is this class's too.
        const key = ref && (wordOf(ref.kind === "field" ? fieldOf(input.value)! : ref, true, captures.subject!, responder) ??
          wordOf(ref, false, captures.subject!, responder));
        if (!key) fail(input, "An amount is a literal, this class's number field or param, or a bound neighbor's value.");
        return { amount: 0, datum: word(key, input) };
      };
      const spread = (field: GameModel["fields"][number]) => field.max! - field.min!;
      for (const item of chain) {
        if (item.kind !== "Transaction.move" && item.kind !== "Transaction.moveUpTo") continue;
        const side = (input: Expr | undefined) => {
          const ref = fieldOf(input?.value);
          if (ref?.section !== "state" || (ref.cls !== definition && ref.cls !== responder)) {
            fail(input, `A transaction moves between state fields of ${game.classInfo!.name} and ${other.game.classInfo!.name}.`);
          }
          const role = ref.cls === definition ? "initiator" as const : "responder" as const;
          const { fields } = role === "initiator" ? game : other.game;
          const index = fields.findIndex(found => found.name === ref.name && found.section === "state");
          if (index < 0 || fields[index].scope !== "local" || fields[index].codecKind !== "number") {
            fail(input, `A transaction moves an amount: "${ref.name}" must be a number field of the group local.`);
          }
          return { role, index, field: fields[index] };
        };
        const upTo = item.kind === "Transaction.moveUpTo";
        if (upTo && (item.args.length < 2 || item.args.length > 3)) fail(item, "moveUpTo takes two fields and, optionally, the most that moves.");
        const from = side(argOf(item, 0)), to = side(argOf(item, 1));
        if (from.role === to.role) fail(item, "move is from one side's field to the other side's.");
        const room = Math.min(spread(from.field), spread(to.field));
        if (room < 1) fail(item, "The fields have no room to move a unit.");
        // As much as fits: only a visit holds both sides' states to tell how much that is (docs/cards.md).
        if (upTo && !game.guest && !other.game.guest) fail(item, "moveUpTo moves as much as fits, which only a visit can tell: one side must be a guest class.");
        // Each has a word of its own, which then says what moved.
        const amount = upTo ? { amount: 0, upTo, datum: word(`upTo:${data.length}`, argOf(item, 2) ?? { value: room, at: { call: item, path: [] } }, true) }
          : amountOf(argOf(item, 2)!, room);
        add(item, from.role, from.index, true, amount);
        add(item, to.role, to.index, false, amount);
      }

      const member = (name: string) => chain.find(item => item.kind === `Transaction.${name}`);
      const request = member("request"), response = member("response"), error = member("error");
      let settled: Expr | undefined;
      if (request) {
        const { action } = halfOf(request);
        const steps = flatten(action, (step, expression) => {
          if (step.kind === "guards" || step.kind === "match" || step.kind.startsWith("Arms.")) {
            fail(expression, "A request does not branch: choose between transactions, guards().when(condition, transaction(...)).");
          }
          return step;
        }, maxElements, () => undefined);
        if (steps.length) {
          holdsBack(action.value, request);
          settled = action;
        }
        carry(action.value, request, false);
      }
      if (response) {
        const { condition, action } = halfOf(response);
        for (const item of [condition, action]) carry(item?.value, response, true);
        // What a move takes from the responder waits for a confirmation, and with it all its half does.
        if (legs.responder.some(leg => leg.gives)) holdsBack(action.value, response);
      }
      if (error) carry(error.args[0], error, false);
      if (!settled && !response && !legs.initiator.length) fail(call, "This transaction does nothing: give it a request, a response or a move.");

      const name = `${game.classInfo!.name}.${lowering}`;
      const shape = JSON.stringify(data);
      let tx = transactions.find(item => item.call === last && item.initiator === definition && item.responder === responder && JSON.stringify(item.data) === shape);
      if (!tx) {
        const count = transactions.filter(item => item.name === name || item.name.startsWith(`${name} `)).length;
        tx = { call: last, name: count ? `${name} ${count + 1}` : name, code: transactions.length + 1, initiator: definition, responder, onPart, giveUpAfter,
          data, words, legs, settled, response, error, isNeighbor };
        transactions.push(tx);
      }
      return { code: tx.code, kind: "start", value: 0, capture: owner.code, args };
    }

    /**
     * Refuses a change that a half holding its changes back cannot hold (docs/architecture.md):
     * only a number's or a counter's is a difference. A JS callback's is found when it runs.
     */
    function holdsBack(value: unknown, half: Call, seen = new Set<unknown>()): void {
      if (typeof value !== "object" || value === null || seen.has(value)) return;
      seen.add(value);
      if (Array.isArray(value)) return value.forEach(item => holdsBack(item, half, seen));
      const call = callOf(value);
      if (!call) return;
      if (/^(FlagField\.raise|MaxField\.max|DeviceField\.(set|clear)|ArrayField\.set|ListField\.(append|pop|clear)|Timer\.(start|cancel))$/.test(call.kind)) {
        fail(call, `A ${half.kind.slice("Transaction.".length)}'s changes are held back until the other side answers, as amounts: numbers and ` +
          "counters. Change this in the event itself, beside the transaction.");
      }
      for (const item of call.args) holdsBack(item, half, seen);
      holdsBack(call.owner, half, seen);
    }

    /**
     * What a transaction's rule reads of the rule that started it, as the key of a data word: the bound neighbor's
     * advertised value; in the `response`, the initiator's field. Nothing for anything else.
     */
    function wordOf(ref: Ref, response: boolean, bound: (binding: object) => boolean, responder: object): string | undefined {
      if (ref.kind === "neighborValue" && bound(ref.binding)) return `theirs:${ref.name}`;
      const field = ref.kind === "field" ? ref : undefined;
      if (field?.section === "physical") return undefined;
      if (field && response && field.cls === definition) return `own:${field.section}.${field.name}`;
      if (field && !response && field.cls === responder) return `theirs:${field.name}`;
    }

    // One action of a device event, a reaction or a root rule.
    function readAction(call: Call, captures: Binding | undefined, context: Context): Action {
      if (isTransaction(call)) return startTransaction(call, captures, context);

      const kind = call.kind;
      const contribution = (target: Target["kind"], read: () => Omit<Action, "code" | "kind">): Action => {
        const code = contributionCode(call, target);
        if (!onRoot(context)) partialOnly.push({ node: nodeOf(call), what: "a contribution inside a guarded or reacting action", local: true });
        return { code, kind: "contribute", ...read() };
      };
      switch (kind) {
        case "Timer.start": case "Timer.cancel": {
          // A reaction schedules from the game time its device records in the L record.
          if (kind === "Timer.start" && (context === "rule" || context === "transaction")) {
            fail(call, `${context === "rule" ? "Request" : "A transaction's"} rules start no timer: their record holds no ` +
              "game time to count from; they may cancel one.");
          }
          const timer = callOf(call.owner)!;
          if (timer.owner !== definition) fail(call, "A rule starts and cancels its own class's timers.");
          const target = timerName(timer);
          const code = dueFields.get(target);
          if (code === undefined) fail(call, `Timer "${target}" has no rule: say what it does, with cls.on(timer, action).`);
          if (kind === "Timer.cancel") return { code, kind: "set", value: 0 };
          scheduled.add(target);
          // A delay is a literal or a setup param of this class, whose declared minimum bounds it.
          const field = scalarCode(argOf(call, 0)?.value);
          const param = field === undefined ? undefined : game.fields[field - 1];
          if (param && param.section !== "params") fail(argOf(call, 0), "A timer's delay is a literal or a param of this class.");
          const delay = param ? param.min ?? 0 : milliseconds(argOf(call, 0));
          if (delay < minScheduleDelay) {
            fail(argOf(call, 0), `A timer's delay must be at least ${minScheduleDelay} ms${param ? ": declare the param's min so" : ""}.`);
          }
          return param ? { code, kind: "schedule", value: 0, valueField: field } : { code, kind: "schedule", value: delay };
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
        case "TimelineEvent.send": {
          if (!onRoot(context)) fail(call, "Only the root class's events and request rules send timeline events.");
          const note = declared(timelineEvents, ownerOf(call), "timeline event").timelineEvent;
          return { code: note.code, kind: "push", value: 0, args: argumentsOf(argOf(call, 0), note.data, captures, "timeline event data") };
        }
      }
      if (kind.startsWith("SharedValue.")) {
        return { code: usesShared(call, context), kind: "share", ...(kind === "SharedValue.subtract" ? { subtract: true } : {}),
          ...operand(argOf(call, 0), captures) };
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
        default: fail(call, "Use a u32 field set, add, subtract, subtractClamped or addClamped action, or a timer's start or cancel.");
      }
    }

    /** What the precondition of rule `call` tests. */
    function guardOf(call: Call): Guard[] {
      const condition = preconditions.get(call);
      return condition ? readGuards(argOf(condition, 0)!) : [];
    }

    // on(event, action): an input of the device adapter. onEnter and onLeave(other, action): a neighbor causes them.
    // every(period, action, options?): the runtime makes it every period.
    // on and every: .precondition(guard, merge?); the merge, when present, makes the package full.
    function shape(event: Call, name: string): {
      captures?: Expr; dependency?: Expr; post?: Expr; action: Expr; merge?: Expr; applier?: Expr;
      encounter?: "enter" | "leave"; tick?: { period: Expr; options?: Expr };
      /** A branched event's arm: its conditions, its actions and its place among the event's arms. */
      arm?: { conditions: readonly Condition[]; actions: readonly Expr[]; index: number; node?: Expr };
    } {
      const kind = event.kind;
      // Each arm of a branched action is an event of its own.
      const found = armOf(definition, name);
      const taken = found?.branched.arms[found.index].arm;
      const last = taken?.choices.at(-1);
      const arm = found && taken && { ...taken, index: found.index, node: last && argOf(last.call, 0) };
      if (kind === "DeviceClass.onEnter" || kind === "DeviceClass.onLeave") {
        // The call itself stands for its binding (`neighborBinding`); its action is what its callback returned.
        return { action: returnedOf(event), encounter: kind === "DeviceClass.onEnter" ? "enter" : "leave", arm };
      }
      const condition = preconditions.get(event), after = postconditions.get(event);
      const merging = after && argOf(after, 1) ? after : condition;
      const conditions = { dependency: condition && argOf(condition, 0), post: after && argOf(after, 0),
        merge: merging && argOf(merging, 1), applier: merging && argOf(merging, 2) };
      if (kind === "DeviceClass.every") {
        return { ...conditions, action: argOf(event, 1)!, tick: { period: argOf(event, 0)!, options: argOf(event, 2) }, arm };
      }
      const captures = callIn(event.args[0], "DeviceClass.input") ? argOf(event, 0) : undefined;
      return { ...conditions, captures, action: argOf(event, 1)!, arm };
    }

    // An event or tick whose action branches with guards or match is an event per arm, as an encounter is;
    // its dependency guards every arm.
    for (const [name, event] of [...events]) {
      const kind = event.kind;
      if (kind !== "DeviceClass.on" && kind !== "DeviceClass.every") continue;
      const { action, tick } = shape(event, name);
      const found = arms(action);
      if (!found.some(arm => arm.choices.length)) continue;
      events.delete(name);
      branch({ owner: definition, call: event, event: name, arms: [] }, name, found, text => tick ? tickLabel(tick.period, text ?? nodeOf(action).getText())
        : text === undefined ? name : `${name}(${text})`, events);
      if (events.size > maxEntries) fail(event, `At most ${maxEntries} events are supported, each arm of a guards or match one.`);
    }

    /** A tick's name, as the build's output shows it: `every(1 s, <the start of its source>)`. */
    function tickLabel(period: Expr, text: string): string {
      const ms = literalOf(period);
      const shown = typeof ms === "number" ? ms % 1000 ? `${ms} ms` : `${ms / 1000} s` : nodeOf(period).getText();
      return `every(${shown}, ${shorten(text)})`;
    }

    // A stable event: one Flag raise or GCounter add of a literal, unguarded; it lowers to a contribution.
    function stableContribution(action: Expr): { code: number; value: number } | undefined {
      const calls = flatten(action, call => call, maxElements, () => undefined);
      if (calls.length !== 1 || !calls[0]) return;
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
    const shapes = new Map(names.map(name => [name, shape(events.get(name)!, name)]));
    /** `conditions`: those of the guards that are the rule's precondition. */
    type Dependency = { dependency: Where; guards: Guard[]; conditions: ReadonlySet<Guard> };
    /** The neighbor each event binds, its `cls.near`. */
    const bound = new Map<string, unknown>();
    /** The `random.capture` each event draws from. */
    const drawn = new Map<string, Expr>();
    const dependencies = new Map(names.flatMap((name): [string, Dependency][] => {
      const { dependency, action, merge, arm, encounter } = shapes.get(name)!;
      const node: Where = dependency ?? events.get(name)!;
      // The neighbor a rule uses must be there: that is its first condition, unless it says absent(cls.near).
      const found: ReturnType<typeof neighborOf> = encounter ? { read: false } : neighborOf([dependency?.value, merge?.value,
        ...arm ? [...arm.conditions.flatMap(item => [item.node.value, item.subject?.value]), ...arm.actions.map(item => item.value)] : [action.value]]);
      // An arm holds when its event's dependency, its own conditions and its transaction's request's do.
      const conditions = new Set<Guard>(dependency ? readGuards(dependency) : []);
      const written = [...conditions, ...arm ? armGuards(arm) : [],
        ...(arm ? arm.actions : [action]).flatMap(requestGuards)];
      const absent = written.some(guard => guardKind(guard) === "absent");
      const timer = callIn(events.get(name)!.args[0], "DeviceClass.timer");
      // A timer's event is due first of all.
      const guards = [...timer ? [{ ...timer, kind: "due", args: [] } as Call] : [], ...found.reach && found.read && !absent ? [{ ...callOf(found.reach)!, kind: "present", args: [found.reach] } as Call] : [],
        ...written];
      if (guards.length > maxEntries) fail(events.get(name), `At most ${maxEntries} predicates are supported${arm ? " per arm" : " per event"}.`);
      if (found.reach) bound.set(name, found.reach);
      if (found.draws) drawn.set(name, { value: found.draws, at: { call: callOf(found.draws)!, path: [] } });
      return guards.length ? [[name, { dependency: node, guards, conditions }]] : [];
    }));
    /** The event an arm's key belongs to, by its registered name: the arms of a scheduled event share its due time. */
    const eventOf = (key: string) => armOf(definition, key)?.branched.event ?? key;
    /** An event's human-facing name: an arm's from its conditions (`branch`), else its key, the name it was given. */
    const labelOf = (key: string) => {
      const found = armOf(definition, key);
      if (found) return found.branched.arms[found.index].label;
      // A tick is told from others by what it tests, or does.
      const { tick, dependency, action } = shapes.get(key)!;
      return tick ? tickLabel(tick.period, nodeOf(dependency ?? action).getText()) : key;
    };

    // A scheduled event keeps its pending due game time in a scalar state field of its own, after the declared
    // fields, so replay, checkpoints and recovery carry it like any state. 0 means nothing is pending.
    const dueFields = new Map<string, number>();
    let nextFieldCode = Math.max(0, ...[...game.fields, ...game.targets].map(item => item.fieldCode ?? 0));
    for (const name of names) {
      const uses = (dependencies.get(name)?.guards ?? []).filter((guard): guard is Call => guardKind(guard) === "due");
      if (!uses.length || dueFields.has(eventOf(name))) continue;
      // Field names a designer declares cannot contain "__", so this name never collides with a declared one.
      game.fields.push({
        name: `${eventOf(name)}__due`, scope: "local", section: "state", initializer: { kind: "literal", value: 0 },
        ownerClass: game.classInfo!.code, fieldCode: ++nextFieldCode, codecKind: "number", min: 0, max: maxU32, value: 0,
      });
      if (game.fields.length > maxEntries) {
        fail(uses[0], `At most ${maxEntries} scalar fields are supported per class, due times of scheduled events included.`);
      }
      dueFields.set(eventOf(name), game.fields.length);
    }
    const scheduled = new Set<string>();

    // The root class's own events (organizer inputs) run on the root, where its state has one writer.
    const eventContext: Context = definition === rootDefinition ? "root" : "event";
    for (const name of names) {
      lowering = eventOf(name);
      const event = events.get(name)!;
      const { captures: inputNode, post, action, merge, applier, encounter, tick: tickNode, arm } = shapes.get(name)!;
      const drawNode = drawn.get(name);
      if (inputNode && drawNode) fail(drawNode, "An event with an input draws from it: put the random.u32 among the input's values.");
      const capturesNode = inputNode ?? drawNode;
      // An arm acts with the actions on its path, in order.
      const actions = <T>(read: (call: Call) => T, callback: (expression: Expr) => T) => {
        const items = (arm ? arm.actions : [action]).flatMap(item => flatten(item, read, maxElements, callback));
        if (items.length > maxElements) fail(action, `This action supports at most ${maxElements} updates.`);
        return items;
      };
      const dependency = dependencies.get(name)?.dependency;
      // The card decides what a visit does, in its onEnter; it has no onLeave.
      if (encounter === "leave" && game.guest) {
        fail(event, "A guest class has no onLeave: its onEnter decides the visit, and starts a transaction to change its host.");
      }
      // An onLeave sees only the neighbor's id, so it cannot trade with it.
      if (encounter === "leave") {
        const start = actions(call => call, () => undefined).find(isTransaction);
        if (start) fail(start, "onLeave sees only the neighbor's id: start a transaction with it in onEnter.", leaveReadCode);
      }
      const tick = tickNode && tickTiming(name, event, tickNode);
      if (!capturesNode && !encounter && !dependency && !merge && !post && !arm && !tickNode) {
        const stable = stableContribution(action);
        if (stable) {
          game.operations.push({ name, predicate: 0, apply: [], reconcile: [], contribution: stable, sourceNode: nodeOf(event) });
          continue;
        }
      }
      const judged = merge && (reconciliation ?? "never") === "never" ? merge : undefined;
      if (judged) {
        if (game.guest) fail(judged, "A guest's event takes no merge action: a visit is final on the card, and nothing replays it.");
        fullOnly.push({ node: nodeOf(judged), what: `the merge action of event "${name}"`, why: "a game with a partial root refuses an input at once, so nothing is merged later" });
        unmerged.push({ node: nodeOf(event), name, game, tick: false, encounter: false });
      } else if (eventContext === "root") {
        // Root state is not a history in either kind of game: nothing is merged later.
        if (merge) fail(merge, "The root class's events take no merge: its state has one writer, the root.");
      } else if (merge && game.guest) {
        fail(merge, "A guest's event takes no merge action: a visit is final on the card, and nothing replays it.");
      } else if (merge) {
        fullOnly.push({ node: nodeOf(merge), what: `the merge action of event "${name}"`, why: "a game with a partial root refuses an input at once, so nothing is merged later" });
      } else unmerged.push({ node: nodeOf(event), name, game, tick: !!tickNode, encounter: !!encounter });
      // Without captures an event still gets a binding of its own, which holds the physical values it reads.
      const reach = bound.get(name);
      if (reach && capturesNode) {
        fail(callOf(reach), "An event with an input or random draws binds no neighbor: read its neighbors with max, sum or count, or bind one in an event without.");
      }
      const captures: Binding = encounter ? neighborBinding(event, encounter)
        : reach ? neighborBinding(callOf(reach)!, undefined, reach)
        : capturesNode ? binding(capturesNode) : { call: event, slots: new Map() };
      captures.made = true;
      const { guards, conditions } = dependencies.get(name) ?? { guards: [], conditions: undefined };
      const due = dueFields.get(eventOf(name));
      const predicateCodes = predicates(guards, captures, eventContext, `${name}Dependency`, due, undefined, conditions);
      const postGuards = post ? readGuards(post) : [];
      const postCodes = predicates(postGuards, captures, eventContext, `${name}Postcondition`, undefined, undefined, new Set(postGuards));
      if (post && postCodes.some(code => game.predicates[code - 1].source !== "shared")) {
        fail(post, `The postcondition of event "${labelOf(name)}" tests more than shared values, which is not supported yet.`);
      }
      if (post && postCodes.some(code => ownState(game.predicates[code - 1]))) {
        fail(post, `A bound in the postcondition of event "${labelOf(name)}" is the ${game.classInfo!.name}'s own state, which the event may ` +
          "change: use a number, a param or an input of the event.");
      }
      // A scheduled event consumes its pending time before its own actions, which may schedule it again.
      // The merge leaves it: a replay that fails the guard must not drop a time scheduled since.
      const authored = actions(call => readAction(call, captures, eventContext),
        item => callbackAction(item, captures, eventContext));
      if (authored.filter(item => item.kind === "push").length > 1) {
        fail(action, `Event "${name}" sends at most one timeline event.`);
      }
      // A transaction's start is native: its legs are reserved after the action, so it is no update of the action.
      const starts = authored.filter(item => item.kind === "start");
      if (starts.length > 1) fail(action, `Event "${name}" starts at most one transaction.`);
      if (authored.filter(item => item.kind === "share").length > maxSharedParts) {
        fail(action, `Event "${name}" changes shared values at most ${maxSharedParts} times.`);
      }
      const updates = authored.filter(item => item.kind !== "start");
      const apply: Action[] = [...due !== undefined ? [{ code: due, kind: "set" as const, value: 0 }] : [], ...updates];
      // A bound neighbor's values and owner are 0 or minimums when none is bound: an action using them must not run then.
      if (captures?.neighbor && !encounter && !captures.neighbor.present) {
        const bound = new Set([...captures.slots.values()].map(slot => slot.descriptor)
          .filter(item => item.observe?.kind === "neighbor" || item.observe?.kind === "neighborValue").map(item => item.code));
        const uses = (item: Operand | undefined) => item?.capture !== undefined && bound.has(item.capture);
        const acts = (item: Action) => item.kind === "callback" && game.callbacks![item.code - 1].parts.includes("neighbor");
        if (authored.some(item => acts(item) || uses(item) || uses(item.slot) || item.args?.some(uses))) {
          fail(action, `Event "${name}" acts on its bound neighbor, which must be there, so not with absent().`);
        }
      }
      // Without a merge the root replays, the event's own action stands in for it.
      const judgement = judged && declaredRoot !== "partial" ? judgedMerge(judged) : undefined;
      const merged = merge && !judged ? ruleOf(merge, [], captures, eventContext, `${name}Merge`) : undefined;
      const reconcile = merged ? merged.apply : updates;
      const mergeArms = merged?.arms ?? [];
      // elapsed(), a timer and its start read the event's recorded game time, the payload word after the inputs; a start
      // counts its give-up time from it.
      const timed = guards.some(guard => ["elapsed", "due", "Stale.heardWithin"].includes(guardKind(guard))) ||
        [...apply, ...reconcile, ...mergeArms.flatMap(item => item.apply)].some(item => item.kind === "schedule") ||
        mergeArms.some(item => item.predicates.some(code => ["time", "heard"].includes(game.predicates[code - 1].source))) ||
        starts.length > 0 || usesApi([...apply, ...reconcile, ...mergeArms.flatMap(item => item.apply)],
          [...predicateCodes, ...mergeArms.flatMap(item => item.predicates)]);
      /** Whether an amount is the device's own state. */
      function ownState(item: Action | Predicate) {
        return (item as Operand).container || item.valueField && game.fields[item.valueField - 1].section !== "params";
      }
      /**
       * The merge of an event of a game under `"never"`, which the root may run later in the event's place: only changes
       * of shared values by amounts that do not depend on anything else by then, of an event that does the same
       * (docs/state.md).
       */
      function judgedMerge(merge: Expr): NonNullable<Operation["merge"]> {
        const label = `event "${labelOf(name)}"`;
        const application = literalOf(applier) as Application | undefined;
        const tested = predicateCodes.some(code => game.predicates[code - 1].source === "shared" && game.predicates[code - 1].condition);
        if (tested && postCodes.length) {
          fail(merge, `The merge of ${label} would not say which condition failed: with a merge, test shared values in the precondition or the postcondition.`);
        }
        if (!tested && (postconditions.get(event)?.args.length ?? 0) < 2) {
          fail(merge, `The merge of ${label} would never run: only tests of shared values are checked again later, and its precondition has none.`);
        }
        // What an action that is no change of a shared value is, in plain words.
        const other = (items: readonly Action[]) => {
          const item = items.find(item => item.kind !== "share");
          return item && (item.kind === "callback" ? "runs a JS callback" : item.kind === "start" ? "starts a transaction"
            : item.kind === "send" ? "sends a request" : item.kind === "push" ? "sends a timeline event"
            : item.kind === "contribute" ? "changes an environment value"
            : item.kind === "schedule" ? "starts or cancels a timer" : `changes the ${game.classInfo!.name}'s own state`);
        };
        const acts = other(authored);
        if (acts) {
          fail(merge, `The action of ${label} also ${acts}, which a merge cannot take back yet: an event with a merge changes only shared values.`);
        }
        if (arms(merge).some(arm => arm.choices.length)) fail(merge, `The merge of ${label} branches, which is not supported yet.`);
        const { apply } = ruleOf(merge, [], captures, eventContext, `${name}Merge`);
        const does = other(apply);
        if (does) fail(merge, `The merge of ${label} ${does}, which is not supported yet: a merge changes only shared values.`);
        if (apply.length > maxSharedParts) fail(merge, `The merge of ${label} changes shared values at most ${maxSharedParts} times.`);
        if (apply.some(ownState)) {
          fail(merge, `An amount in the merge of ${label} is the ${game.classInfo!.name}'s own state, which may be different by then: ` +
            "use a number, a param or an input of the event.");
        }
        const drawn = new Set([...captures?.slots.values() ?? []].map(slot => slot.descriptor)
          .filter(item => !item.observe && item.payloadWord === undefined).map(item => item.code));
        if (apply.some(item => drawn.has((item as Operand).capture ?? 0))) {
          fail(merge, `An amount in the merge of ${label} is a random draw, which is not recorded: use a number, a param or an input of the event.`);
        }
        return { apply, application: applications.indexOf(application ?? "manualHighSeverity") };
      }

      const node = nodeOf(dependency ?? event);
      game.operations.push({
        name: labelOf(name), key: name, predicate: predicateCodes[0] ?? 0,
        ...(predicateCodes.length > 1 ? { predicates: predicateCodes } : {}),
        sourceNode: node,
        ...(arm?.node ? { armNode: nodeOf(arm.node) } : {}),
        apply,
        reconcile,
        ...(mergeArms.length ? { reconcileArms: mergeArms } : {}),
        ...(judgement ? { merge: judgement } : {}),
        ...(postCodes.length ? { post: postCodes } : {}),
        captures: capturesNode || captures.slots.size ? [...captures.slots.values()].map(slot => slot.descriptor) : undefined,
        rejectOnSubmit: true,
        ...(timed ? { timed } : {}),
        ...(due !== undefined ? { due } : {}),
        ...(encounter ? { encounter } : {}),
        ...(arm ? { arm: arm.index } : {}),
        ...(arm && !encounter ? { event: eventOf(name) } : {}),
        ...(tick ? { tick } : {}),
        ...(starts.length ? { start: { code: starts[0].code, owner: starts[0].capture!, args: starts[0].args ?? [] } } : {}),
      });
    }
    // The arms of a branched event or tick, chained in their order: the runtime makes the first whose guard holds.
    for (const branched of branchedEvents.filter(item => item.owner === definition && !item.encounter)) {
      const codes = branched.arms.map(({ key }) => game.operations.findIndex(item => item.key === key) + 1);
      for (let i = 1; i < codes.length; ++i) game.operations[codes[i - 1] - 1].next = codes[i];
    }

    // The root class's request rules.
    for (const request of requests.filter(item => item.call.owner === definition)) {
      const captures: Binding = {
        call: request.call, slots: new Map(request.captures.map(item => [item.name, { list: !!item.list, descriptor: item }])),
        matches: ref => !!ref.data && callOf(ref.binding) === request.call,
      };
      const action = argOf(request.rule, 1)!;
      const rule = ruleOf(action, guardOf(request.rule), captures, "rule", `${request.name}Request`, apply => {
        const pushes = apply.filter(item => item.kind === "push");
        if (pushes.length > 1) fail(action, `Request "${request.name}" sends at most one timeline event per rule.`);
        return apply;
      });
      (game.requests ??= []).push({
        name: request.name, code: request.code, captures: request.captures, ...rule, sourceNode: nodeOf(request.call),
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
      const rule = ruleOf(argOf(call, 1)!, guardOf(call), captures, "reaction", `${timelineEvent.name}Reaction`);
      // It reads the game time its device records with the timeline event: to schedule from it, test elapsed(), or give
      // it to a callback's api.
      const timed = ruleArms(rule).some(arm => arm.apply.some(item => item.kind === "schedule") ||
        arm.predicates.some(code => game.predicates[code - 1].source === "time") || usesApi(arm.apply, arm.predicates));
      const physical = [...captures.slots.values()].map(slot => slot.descriptor).filter(item => item.observe?.kind === "physical");
      (game.reactions ??= []).push({ timelineEvent: timelineEvent.code, ...rule, sourceNode: nodeOf(call),
        ...(timed ? { timed } : {}), ...(physical.length ? { physical } : {}) });
    }

    // Events and reactions may start a timer.
    for (const name of dueFields.keys()) {
      if (!scheduled.has(name)) {
        fail(callOf(events.get(names.find(key => eventOf(key) === name)!)!.args[0])!, `Nothing starts the timer "${name}": no event or reaction has ${name}.start(ms).`);
      }
    }

    return () => transactionParts();

    /** This class's parts in transactions, by code: the responder's rule, the initiator's on a yes and on an error. */
    function transactionParts(): void {
    for (const tx of transactions.filter(item => item.initiator === definition || item.responder === definition)) {
      const role = tx.initiator === definition ? "initiator" : "responder";
      const other = games.find(item => item.definition === (role === "initiator" ? tx.responder : tx.initiator))!.game;
      const rule = (action: Expr | undefined, label: string, condition?: Expr) => {
        const response = role === "responder";
        const slots = new Map([...tx.words].map(([key, word]) => [key, { list: false, unnamed: true, descriptor: { ...word } }]));
        const captures: Binding = {
          call: tx.call, slots: new Map([...slots.values()].map(slot => [slot.descriptor.name, slot])),
          resolve: ref => {
            const key = ref.kind === "neighborValue" ? `theirs:${ref.name}`
              : ref.kind !== "field" ? undefined : response && ref.cls === tx.initiator ? `own:${ref.section}.${ref.name}`
              : !response && ref.cls === tx.responder ? `theirs:${ref.name}` : undefined;
            return key === undefined ? undefined : slots.get(key);
          },
          counterpart: ref => response ? ref.kind === "classId" && ref.cls === tx.initiator : tx.isNeighbor(ref),
        };
        const writes = ["add", "subtract", "subtractClamped", "addClamped", "set"];
        const lowered = ruleOf(action, condition ? readGuards(condition) : [], captures, "transaction", `${tx.name}${label}`, apply => {
          // What is held back, by the half's changes and its legs.
          const held = label === "Request" || response && tx.legs.responder.some(leg => leg.gives);
          const changed = new Set([...apply.filter(item => writes.includes(item.kind)).map(item => item.code - 1),
            ...apply.filter(item => item.kind === "contribute").map(item => `lvar ${item.code} ${JSON.stringify(item.slot)}`), ...tx.legs[role].map(leg => leg.field)]);
          if (held && changed.size > maxTransactionChanges) {
            fail(action, `A transaction's half changes at most ${maxTransactionChanges} values; this one changes ${changed.size}.`);
          }
          if (apply.some(item => writes.includes(item.kind) && game.fields[item.code - 1]?.scope === "global")) {
            fail(action, "A transaction's rules write local fields only: a global write there is refused for now.");
          }
          return apply;
        }, { physical: response });
        const polled = [...captures.slots.values()].map(slot => slot.descriptor).filter(item => item.observe?.kind === "physical");
        if (polled.length && !response) fail(action, "A request's and an error's action read no physical state: the outcome arrives by radio, not by an event.");
        return { ...lowered, ...(polled.length ? { physical: polled } : {}) };
      };
      const part: TransactionRole = {
        name: tx.name, code: tx.code, role, onPart: tx.onPart, giveUpAfter: tx.giveUpAfter, counterpart: other.classInfo!.code - 1,
        legs: tx.legs[role], data: tx.data, sourceNode: nodeOf(tx.call),
      };
      if (role === "responder") {
        const { condition, action } = tx.response ? halfOf(tx.response) : { condition: undefined, action: undefined };
        part.respond = rule(action, "Response", condition);
      }
      // The initiator's actions take no guard of their own; one that branches keeps its arms'.
      const outcome = (action: Expr, label: string) => {
        const { apply, arms: found } = rule(action, label);
        return { apply, ...(found ? { arms: found } : {}) };
      };
      if (role === "initiator" && tx.settled) part.settled = outcome(tx.settled, "Request");
      if (role === "initiator" && tx.error) part.failed = outcome(argOf(tx.error, 0)!, "Error");
      (game.transactions ??= []).push(part);
    }
    }
  }

  // Merge actions and events without one, judged once the package's kind and remoteReconciliation are known.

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
    return { game, parts: lowerEvents(definition, game) };
  }).map(({ game, parts }) => {
    parts();
    return game;
  });
  for (const [label, param] of runtimeParams) changeParam(label, param);

  // One owner per relationship: the class whose onEnter, onLeave or tick binds another owns their
  // relationship, so the other binds it back in none of them; a class meeting its own class runs both sides. A host's
  // tick only reads a guest.
  const owns = (item: Operation) => !item.encounter && !item.tick ? []
    : (item.captures ?? []).flatMap(slot => slot.observe?.kind === "neighbor" && !(item.tick && lowered[slot.observe.code].guest) ? [slot.observe.code] : []);
  for (const [code, game] of lowered.entries()) {
    for (const item of game.operations) {
      const other = owns(item).find(other => other !== code && lowered[other].operations.some(back => owns(back).includes(code)));
      if (other !== undefined) fail(item.sourceNode, `Classes "${game.classInfo!.name}" and "${lowered[other].classInfo!.name}" ` +
        "both bind each other in onEnter, onLeave or a tick: one class owns their relationship, and starts a transaction when both sides change.");
    }
  }

  markAdvertised(lowered);

  // The package's root byte follows its kind: a game with a partial root is built for the partial-root runtime (ABI 2) and a game with a full root asks
  // for a full root (docs/rules.md step 7).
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
    shared: sharedValues, root: root?.game.classInfo!.name,
  }, invariantCalls, invariantsNode);
  oneEncounterPerBinding();
  // An arm the author wrote that never runs: every arm of the event that takes it never does, as the arms before them
  // hold whenever they do. It is reported at its own condition, once.
  const armBindings = branchedEvents.flatMap(branched => {
    const owner = games.find(({ definition }) => definition === branched.owner);
    return owner ? [{ branched, className: owner.game.classInfo!.name, keys: branched.arms.map(arm => arm.key) }] : [];
  });
  const found = unreachableArms(lowered, armBindings, keys);
  for (const { branched, keys: armKeys } of armBindings) {
    const never = found.filter(item => item.binding.keys === armKeys);
    const choices: Choice[] = [];
    for (const { arm } of branched.arms) {
      for (const choice of arm.choices) {
        if (!choices.some(item => item.call === choice.call)) choices.push(choice);
      }
    }
    for (const choice of choices) {
      const taking = branched.arms.flatMap((item, index) => item.arm.choices.some(other => other.call === choice.call)
        ? [index] : []);
      const dead = taking.map(index => never.find(item => item.arm === index));
      if (!dead.every(item => item)) continue;
      const covering = [...new Set(dead.flatMap(item => item!.covering))];
      report(nodeOf(argOf(choice.call, 0)), unreachableArmCode, `Arm ${choice.index + 1} of this ${choice.kind} never runs: the build found no ` +
        `state where it holds${covering.length
          ? ` and no earlier arm does (${covering.join("; ")}); only the first arm that holds runs` : ""}.`,
      ts.DiagnosticCategory.Warning);
    }
  }
  if (invariants && uploaded) metadata.invariants = invariants;
  else if (invariants) {
    report(nodeOf(invariantsNode ?? invariantCalls[0]), invariantCode, metadata.kind === "partial"
      ? "A game with a partial root does not check its invariants: only a full root holds every device's state. They are left out of the package."
      : 'Under remoteReconciliation: "always" the root does not check invariants; they are left out of the package.',
    ts.DiagnosticCategory.Warning);
  }
  return lowered;

  /**
   * What the build writes for a runtime param: the root's event for the organizer's change, which sets the root class's
   * own copy and pushes the timeline event, and each other class's reaction to it, which sets that class's.
   */
  function changeParam(label: string, { call, value, fields }: RuntimeParam): void {
    const { code, data } = timelineEvents.find(item => item.timelineEvent.name === `param ${label}`)!.timelineEvent;
    const sourceNode = nodeOf(call);
    const set = (field: number) => ({ kind: "set" as const, code: field, value: 0, capture: 1 });
    const own = fields.find(({ game }) => game === root!.game);
    root!.game.operations.push({
      name: `param ${label}`, key: `param ${label}`, predicate: 0, sourceNode, captures: data, reconcile: [], rejectOnSubmit: true,
      apply: [...own ? [set(own.code)] : [], { kind: "push", code, value: 0, args: [{ value: 0, capture: 1 }] }],
      param: { name: label, value, timelineEvent: code },
    });
    for (const { game, code: field } of fields) {
      if (game !== root!.game) (game.reactions ??= []).push({ timelineEvent: code, predicates: [], apply: [set(field)], sourceNode });
    }
  }

  /**
   * One onEnter and one onLeave per binding, as the runtime groups their arms (`Interactions::add`): the class met, its
   * range (far when none is written) and its `where` as built; a visit, on the guest's side or the host's, by the class
   * alone, as a visit tries its arms by class (docs/cards.md). A second one would merge into the first's arms at run time.
   */
  function oneEncounterPerBinding(): void {
    const seen = new Set<string>();
    for (const branched of branchedEvents.filter(item => item.encounter)) {
      const owner = games.find(({ definition }) => definition === branched.owner)?.game;
      const operation = owner?.operations.find(item => item.key === branched.arms[0].key);
      const observe = operation?.captures?.find(item => item.observe?.kind === "neighbor")?.observe;
      if (!owner || !observe) continue;
      const met = games.find(({ game }) => game.classInfo!.code - 1 === observe.code)?.game;
      const visit = !!owner.guest || !!met?.guest;
      const key = [owner.classInfo!.code, branched.encounter, observe.code,
        ...visit ? [] : [observe.range, JSON.stringify(observe.where ?? [])]].join(":");
      if (seen.has(key)) {
        const method = branched.encounter === "enter" ? "onEnter" : "onLeave";
        fail(branched.call, `A class has one ${method} per binding: an earlier ${method} binds the same class${visit
          ? " (a visit's binding is its class alone)" : ", range and where (no range is far)"}; branch inside it with guards or match.`);
      }
      seen.add(key);
    }
  }

  /**
   * What a full root may reconcile (docs/state.md). Under `"never"` each
   * device is the only writer of its fields and the root judges only tests of shared values, whose merges change only
   * those (`judgedMerge`). Under `"always"` the root replays whole events,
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
    if (sharedValues.length && setting === "always") {
      report(exportNode, reconciliationCode, 'Shared values need remoteReconciliation: "never": under "always" the root replays whole events.', error);
    }
    // Without a merge action nothing runs when the root drops the event's global writes, or refuses a tick's firing or an
    // encounter.
    // A guest's event is final on the card under either setting: no root replays it (docs/cards.md).
    for (const { node, name, game, tick, encounter } of unmerged) {
      if (setting === "always" && !tick && !encounter && !game.guest) {
        report(node, 1003, `Event "${name}" without a merge action needs remoteReconciliation: "never" or a game with a partial root: ` +
          'under remoteReconciliation: "always" the root replays whole events, and a refused one needs a merge action.', error);
        continue;
      }
      const operation = game.operations.find(item => (item.key ?? item.name) === name);
      if (operation) operation.reconcile = [];
    }
    // Under "always" the root replays whole events in Bayou histories, which hold no transaction (D16).
    const transaction = lowered.flatMap(game => game.transactions ?? [])[0];
    if (transaction && setting === "always") {
      report(transaction.sourceNode ?? exportNode, reconciliationCode, `Transaction "${transaction.name}" needs ` +
        'remoteReconciliation: "never": under "always" the root replays whole events in histories, which hold no transaction.', error);
    }
    if (setting === "always") return;
    for (const { name } of environmentTargets) {
      report(exportNode, sharedCode, `Environment value "${name}" would merge as heard, in no order: under a full root, declare a shared value ` +
        "(Sum, Max, ... in the group global) instead.", error);
    }
  }

  function placeOf(node: ts.Node): { file: string; line: number } {
    const source = node.getSourceFile();
    return { file: source.fileName.replace(/^.*\//, ""), line: source.getLineAndCharacterOfPosition(node.getStart()).line + 1 };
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

/** The calls whose value is a neighbor binding: `cls.near` and `cls.near.where(test)`. */
const reachKinds = new Set(["Reach", "Reach.where"]);
function reachOf(value: unknown): Call | undefined {
  const call = callOf(value);
  return call && reachKinds.has(call.kind) ? call : undefined;
}

/** What tells one neighbor binding from another: its class, its range and its where. A class alone is met at any range. */
const reachKey: (value: unknown) => string = (() => {
  const numbers = new WeakMap<object, number>();
  let count = 0;
  const id = (value: unknown): unknown => {
    if (typeof value !== "object" || value === null) return value;
    if (!numbers.has(value)) numbers.set(value, ++count);
    return numbers.get(value);
  };
  const test = (value: unknown): unknown => {
    const call = callOf(value);
    const ref = refOf(value);
    if (ref?.kind === "field") return [id(ref.cls), ref.section, ref.name];
    return call ? [call.kind, test(call.owner), call.args.map(test)] : id(value);
  };
  return (value: unknown): string => {
    const call = reachOf(value);
    if (!call) return JSON.stringify([id(value), "far"]);
    return call.kind === "Reach" ? JSON.stringify([id(call.owner), call.args[0]])
      : JSON.stringify([reachKey(call.owner), call.args.map(test)]);
  };
})();

type FieldRef = Extract<Ref, { kind: "field" }>;

/** The kinds of the calls that make an action. */
const actionKinds = new Set(["U32Field.set", "U32Field.add", "U32Field.subtract", "U32Field.subtractClamped", "U32Field.addClamped",
  "FlagField.raise", "GCounterField.add", "MaxField.max", "KeyedCounterField.add", "SharedValue.add",
  "SharedValue.subtract", "SharedValue.max", "SharedValue.min", "SharedValue.set", "DeviceField.set", "DeviceField.clear",
  "ArrayField.set", "ListField.append", "ListField.pop", "ListField.clear", "TimelineEvent.send", "Request.send",
  "Timer.start", "Timer.cancel", "transaction", "Transaction.request", "Transaction.move",
  "Transaction.moveUpTo", "Transaction.response", "Transaction.error", "sequence", "guards", "match", "Arms.when",
  "Arms.else", "run"]);
/** The kinds of the calls that make a predicate, an invariant or an aggregate. */
const predicateKinds = new Set([...guardKinds, "all", "Reach.max", "Reach.sum", "Reach.count", "observe.environment", "observe.global", "Aggregate.atMost", "Aggregate.atLeast", "Aggregate.equals", "exactlyOne",
  "conserved", "invariant"]);

/**
 * The first action or predicate the definition made that nothing it declared reaches: not a registration (an encounter's
 * callback's action included), a reaction, nor the exported package. Such a record is a
 * dropped rule (a stray `p.state.b.add(1);`, the left operand of an `&&` that got past the operator check), which would
 * otherwise build without it.
 */
function unusedRecords(trace: Trace, exported: unknown): Call | undefined {
  const reached = new Set<unknown>();
  // An encounter's action is what its callback returned.
  const pending: unknown[] = [exported, ...trace.statements.flatMap(call => [...call.args, call.owner, call.returned])];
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
function fieldRefOf(value: unknown): FieldRef | undefined {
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
 * (docs/rules.md).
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
