import { dirname, resolve } from "./virtual-path.js";
import ts from "typescript";
import { callOf, refOf, type Call, type Ref, type Trace } from "./authoring.js";
import {
  argOf, argsOf, callIn, entriesOf, itemsOf, literalOf, locAt, ownerOf, type Definition, type Expr,
} from "./definition.js";
import {
  InvalidDefinition, callbackPartNames, containerActions, ruleArms, type CallbackEffect, type CallbackPart, type Action, type AdapterDeclaration, type Callback, type Capture, type Container, type DeviceTypeBudget, type EnvironmentInitializer, type FieldScope,
  type Initializer, type GameModel, type NeighborCondition, type NeighborhoodDeclaration, type ObservationKind, type Operand,
  type Operation, type PackageMetadata, type PhysicalField, type Predicate, type TransactionRole,
  type RemoteReconciliation, type RuleArm, type RootTimelineEvent, type SetupKey, type SetupSource, type Target,
} from "./game-model.js";
import { deviceLimits } from "./device-limits.js";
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
/**
 * A JS callback (tet/docs/callback-handlers.md): an error where one cannot be bundled or uses what a callback may not,
 * and a warning on each handler that runs one, which the checker does not verify.
 */
export const callbackCode = 1019;
/** What the build says of a function given where a JS callback goes. */
export const wrapCallback = "Give a JS callback, which runs on the devices, in run(): run(({ local }) => { … }).";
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
    ["object", 1], ["definePackage", 1], ["defineGameInfo", 1], ["setup.fromIdentifier", 2], ["setup.random.u32", 2],
    ["elapsed", 1], ["due", 0],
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
  /**
   * An arm of an event's action: its index path through `guards`, `match` and sequences (`_` for the implicit empty arm
   * of a step that may hold no arm), the conditions on that path (a predicate, or a `match` arm's value, which its
   * subject must equal), the actions on it, in order, and the arms the author wrote that it takes (`choices`).
   */
  type Condition = { node: Expr; subject?: Expr; value?: Expr };
  type Choice = { call: Call; index: number; node: Expr };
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
    if (call.kind === "DeviceClass.onEnter" || call.kind === "DeviceClass.onLeave") {
      registerEncounter(call, call.kind === "DeviceClass.onEnter" ? "enter" : "leave", events);
      return;
    }
    const name = nameOf(argOf(call, 0), "event name");
    if (events.has(name)) fail(call, `Duplicate event "${name}".`);
    events.set(name, call);
    if (events.size > maxEntries) fail(call, `At most ${maxEntries} events are supported.`);
  }

  /** What an encounter's callback returned, its action, located at the callback's body. */
  const returnedOf = (call: Call): Expr => callIn(call.args[1], "run") ? argOf(call, 1)!
    : { value: call.returned, at: { call, path: [{ arg: 1 }, { body: true }] } };

  /** The function of `run(fn)`, a JS callback (tet/docs/callback-handlers.md); an unwrapped function is refused. */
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
      fail(call, `${method} takes the class it meets and what it does: cls.${method}(other, (self, other) => action), or run(...).`);
    }
    const target = encounterTarget(argOf(call, 0)!, method);
    const owner = call.owner as object;
    if (typeof call.args[1] !== "function" && !callIn(call.args[1], "run")) {
      fail(argOf(call, 1), `Give ${method} a function (self, other) => action that returns the action, or a JS callback, run(...).`);
    }
    const className = literalOf(argOf(callOf(target.cls)!, 0));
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
   * `base:path`. Its name is `label` of the start of its conditions' source (`labelLength` characters), "any" for an
   * arm without, or of nothing for a lone arm.
   * Names need not be unique: codes follow the keys.
   */
  function branch(branched: Branched, base: string, found: Arm[], label: (text?: string) => string,
    events: Map<string, Call>): void {
    const flat = (item: Expr) => nodeOf(item).getText().replace(/\s+/g, " ");
    for (const arm of found) {
      const text = arm.conditions.map(item => item.subject ? `${flat(item.subject)} is ${flat(item.value!)}` : flat(item.node))
        .join(", ");
      const key = found.length === 1 ? base : `${base}:${arm.path.join(".")}`;
      branched.arms.push({ key, arm, label: label(found.length === 1 ? undefined
        : !text ? "any" : text.length > labelLength ? `${text.slice(0, labelLength)}…` : text) });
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
   * combination of its steps' arms; a step that may hold no arm (a `guards` or `match` without a catch-all) gets an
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
    const pair = (argument: Expr, what: string): [Expr, Expr] => {
      const items = itemsOf(argument);
      if (!items || items.length !== 2) {
        fail(argument, `Each arm of ${what} is a pair, [${what === "guards" ? "condition" : "value"}, action].`);
      }
      return items as [Expr, Expr];
    };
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
    } else if (call && (kind === "guards" || kind === "match")) {
      const subject = kind === "match" ? argOf(call, 0) : undefined;
      const pairs = argsOf(call).slice(kind === "match" ? 1 : 0);
      if (!pairs.length) fail(call, `${kind} takes at least one arm.`);
      result = pairs.flatMap((argument, index) => {
        const [test, action] = pair(argument, kind);
        // An arm out of a spread array has no place in the call: its condition's own call, if it is one, has.
        const made = callIn(test.value);
        const spelled = made && nodeOf(test) === nodeOf(call) ? { value: test.value, at: { call: made, path: [] } } : test;
        // `any` always holds: it adds no condition.
        if (kind === "guards" && typeof test.value === "string") {
          fail(test, "guards' catch-all is any: guards([condition, action], [any, action]).");
        }
        const condition: Condition[] = refOf(test.value)?.kind === "any" ? []
          : [subject ? { node: argument, subject, value: spelled } : { node: spelled }];
        const choice: Choice = { call, index, node: test.at === spelled.at ? argument : spelled };
        return arms(action, inner, step).map(arm => ({ path: [index, ...arm.path], conditions: [...condition, ...arm.conditions],
          actions: arm.actions, choices: [choice, ...arm.choices] }));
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
    fail(stray, `This ${stray.kind === "run" ? "JS callback" : actionKinds.has(stray.kind) ? "action" : "predicate"} is not part of any event, reaction, transaction ` +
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

  // `export const game = defineGameInfo(object({...}))`: its fields join every class's info
  // (tet/docs/distribution.md#setup).
  const gameDefinitions = definition.trace.calls.filter(call => call.kind === "defineGameInfo");
  if (gameDefinitions.length > 1) fail(gameDefinitions[1], "A package declares its game-wide values once.");
  const gameDefinition = gameDefinitions[0];

  /** The fields of `defineGameInfo`, by name. */
  function gameInfo(): Map<string, Expr> {
    if (!gameDefinition) return new Map();
    const object = frameworkCall(argOf(gameDefinition, 0), "object", "Declare the game's info with a static object codec.");
    const codecs = entriesOf(argOf(object, 0));
    if (!codecs) fail(object, "The game's info requires a static object with distinct codec keys.");
    return codecs;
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
    source: SetupSource;
  };
  // While a class's game-wide fields (`defineGameInfo`) are read: their setup keys come from the setup's game-wide values.
  let gameField = false;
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
      case "setup.fromBundle":
      case "setup.fromIdentifier": {
        const named = call.kind === "setup.fromIdentifier";
        if (!named && (call.args.length < 1 || call.args.length > 2)) {
          fail(call, "setup.fromBundle requires a key and optional labels.");
        }
        if (named && (kind !== "number" || gameField)) {
          fail(call, "setup.fromIdentifier initializes a number of a device class's own fields.");
        }
        const name = literalOf(argOf(call, 0));
        if (typeof name !== "string") fail(call, "Use a nonempty literal setup bundle key.");
        shortString(argOf(call, 0), name, "setup bundle key");
        const keyKind = kind === "flag" ? "flag" : "number";
        const source: SetupSource = named ? "identifier" : gameField ? "game" : "row";
        const use = { node: call, kind: keyKind, min, max, labels: bundleLabels(argOf(call, 1), keyKind, min, max), source } as const;
        const existing = bundle.get(name);
        if (existing) {
          existing.uses.push(use);
          return existing.descriptor;
        }
        const descriptor: Extract<Initializer, { kind: "bundle" }> = { kind: "bundle", key: 0, name };
        bundle.set(name, { descriptor, uses: [use] });
        return descriptor;
      }
      case "setup.random.u32": {
        if (kind === "flag") fail(call, "A flag initializer must be a boolean or setup bundle value.");
        if (gameField) fail(call, "A game-wide value is a literal or setup.fromBundle, the same on every device.");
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
    const gameCodecs = gameInfo();
    for (const section of ["info", "state"] as const) {
      const input = schema.get(section);
      if (section === "info" && !input && !gameCodecs.size) continue;
      const object = input && frameworkCall(input, "object", `Declare device ${section} with a static object codec.`);
      const own = object ? entriesOf(argOf(object, 0)) : new Map<string, Expr>();
      if (!own) fail(object, `Device ${section} requires a static object with distinct codec keys.`);
      const codecs = new Map(own);
      for (const [name, codec] of section === "info" ? gameCodecs : []) {
        if (codecs.has(name)) fail(own.get(name), `Info field "${name}" is also a game-wide value of defineGameInfo.`);
        codecs.set(name, codec);
      }
      for (const name of [...codecs.keys()].sort()) {
        const input = codecs.get(name)!;
        gameField = section === "info" && gameCodecs.get(name) === input;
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
        if (gameField && (scope !== "local" || (factory !== "number" && factory !== "Flag"))) {
          fail(codec, "Declare a game-wide value as a local number or Flag.");
        }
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
    gameField = false;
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
        const ref = fieldRefOf(input?.value);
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
    /** The field a handle stands for: a game-wide value (`game.info.x`) is every class's own info field. */
    const fieldOf = (value: unknown): FieldRef | undefined => {
      const ref = fieldRefOf(value);
      return ref && callOf(ref.cls)?.kind === "defineGameInfo" ? { ...ref, cls: definition } : ref;
    };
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
      /** A neighbor binding: whether `value` stands for the bound neighbor (`neighborBinding`). */
      subject?: (value: unknown) => boolean;
      /** Records every value a JS callback may read of the binding's neighbor. */
      readAll?: (at: Expr) => void;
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
     * A neighbor binding, `neighbor(cls, { range, where })`, or the class an `onEnter` or `onLeave` meets
     * (`cls.near.where(test)`),
     * whose callback's second parameter is the binding; the fields and id of the class itself, unless it meets
     * its own, are the neighbor's too. Its owner word first; each value it reads, and its heard time, as the event
     * reads them. In an onEnter or onLeave event it is always bound, so its owner is at least 1.
     */
    function neighborBinding(call: Call, encounter?: "enter" | "leave"): Binding {
      if (definition === rootDefinition) {
        fail(call, "The root class takes no part in neighborhood interactions: the root never moves.", scopeRuleCode);
      }
      const rule = call.kind !== "neighbor";
      if (!rule && (call.args.length < 1 || call.args.length > 2)) {
        fail(call, "neighbor requires a device class and optional options.");
      }
      const met = rule ? encounterTarget(argOf(call, 0)!, call.kind === "DeviceClass.onEnter" ? "onEnter" : "onLeave") : undefined;
      const boundDefinition = met ? met.cls : argOf(call, 0)!.value;
      // The callback's second parameter, the binding, is the neighbor, and so is the class met by its own name; but of a
      // class meeting its own, `self` and the class are this device.
      const byClass = rule && boundDefinition !== definition;
      const isSubject = (value: unknown) => callOf(value) === call || (byClass && value === boundDefinition);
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
      const options = !met && argOf(call, 1) ? properties(argOf(call, 1), ["range", "where"], "neighbor options")
        : new Map<string, Expr>();
      const rangeNode = options.get("range");
      const rangeName = met ? met.range : rangeNode && literalOf(rangeNode);
      const range = rangeName === undefined ? ranges.length - 1 : ranges.indexOf(rangeName as typeof ranges[number]);
      if (range < 0) fail(rangeNode, 'A neighbor\'s range is "touch", "near" or "far".');
      const whereNode = met ? met.where : options.get("where");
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
        if (ref.kind === "capture" && callOf(ref.binding) === call && ref.name === "id") return owner;
        if (ref.kind === "classId" && byClass && ref.cls === boundDefinition) return owner;
        const value = ref.kind === "neighborValue" && callOf(ref.binding) === call ||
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

    /** A number fixed in the event's record: a physical field, or one of the neighbor an encounter meets. */
    function fixedSlot(input: Expr, captures: Binding | undefined): CaptureSlot | undefined {
      const ref = refOf(input.value);
      return ref && captures?.resolve?.(ref, input) || physicalSlot(input, captures);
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
      // `self.id`, or this class's own `cls.id`: this device's.
      if (ref.kind === "self" || (ref.kind === "classId" && ref.cls === definition)) return { value: 0, self: true };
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
        const bound = fixedSlot(input, captures);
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

    // JS callbacks (tet/docs/callback-handlers.md). A guard callback stands among the guards as a call of kind "callback",
    // which only `predicates` reads.
    const callbackGuards = new Map<Call, Expr>();
    function callbackGuard(expression: Expr): Call {
      const call = { kind: "callback", args: [expression.value], owner: undefined, site: new Error() } as unknown as Call;
      callbackGuards.set(call, expression);
      return call;
    }
    /**
     * The parts of its argument a JS callback names (tet/docs/callback-handlers.md#the-parts-of-a-callback): they are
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
      allowed: { starts?: boolean; physical?: boolean } = {}): number {
      const node = callbackNode(expression);
      const parts = callbackParts(node, expression);
      const api = parts.includes("api");
      const effects = api && role === "action" ? apiEffects(captures, context, !!allowed.starts) : [];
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
      const used = [...captures?.slots ?? []].filter(([name]) => !name.includes("__")).flatMap(([slotName, slot]) => {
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
      allowed?: { starts?: boolean; physical?: boolean }): Action {
      return { code: useCallback(expression, captures, "action", context, allowed), kind: "callback", value: 0 };
    }
    /**
     * What the `api` a callback gets may do where it runs (tet/docs/callback-handlers.md#the-api): all the DSL could do
     * there. A callback that does not name it gets none, so its event records no game time for it.
     */
    function apiEffects(captures: Binding | undefined, context: Context, starts: boolean): CallbackEffect[] {
      const effects: CallbackEffect[] = [];
      if (onRoot(context)) {
        effects.push(...timelineEvents.map(({ timelineEvent: { name, code, data } }) => ({ kind: "push" as const, name, code, data })));
      } else if (context !== "transaction") {
        // Only a package with a partial root declares requests.
        effects.push(...requests.map(({ name, code, captures: data }) => ({ kind: "send" as const, name, code, data })));
      }
      const owner = captures?.neighbor && captures.slots.get("id")?.descriptor;
      if (context === "event" && starts && owner) {
        effects.push(...transactions.filter(tx => tx.initiator === definition &&
          games.find(item => item.definition === tx.responder)!.game.classInfo!.code - 1 === owner.observe!.code)
          .map(({ name, code, data }) => ({ kind: "start" as const, name, code, data, owner: owner.code })));
      }
      if (context !== "rule" && context !== "transaction") {
        for (const [name, code] of dueFields) {
          scheduled.add(name);
          effects.push({ kind: "schedule", name, code }, { kind: "cancel", name, code });
        }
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
    function flatten<T>(input: Expr, read: (call: Call) => T, limit: number, callback: (expression: Expr) => T): T[] {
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
          else if (call) result.push(read(call));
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

    /** A guard: a predicate call, or a `match` arm's test that its subject equals its value. */
    type Guard = Call | { node: Expr; subject: Expr; value: Expr };
    const guardKind = (guard: Guard) => "subject" in guard ? "match" : guard.kind;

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
        const given = callbackOf(expression);
        if (given) {
          guards.push(callbackGuard(given));
          if (guards.length > maxEntries) fail(expression, `At most ${maxEntries} predicates are supported per event.`);
        } else if (call?.kind === "all") {
          if (!call.args.length) fail(call, "A predicate conjunction requires at least one dependency.");
          for (const child of argsOf(call)) visit(child);
        } else {
          if (!call || !guardKinds.includes(call.kind)) {
            fail(call ?? expression, "An event dependency must be a field atLeast or atMost predicate, a recorded read or LVar " +
              "threshold, heardWithin, present, absent, elapsed, due, a JS callback in run(), or an all conjunction.");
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
      allowed?: { physical?: boolean },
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
            fail(node, "match compares a number or device field of this class, an element of its container, or a physical or " +
              "bound neighbor's number, with each value.");
          }
          const test = { code: fixed.descriptor.code, ...operand(value, captures) };
          return [push({ source: "capture", ...test }), push({ source: "captureAtMost", ...test })];
        }
        const guard = item;
        const callback = callbackGuards.get(guard);
        if (callback) return push({ source: "callback", code: useCallback(callback, captures, "predicate", context, allowed), value: 0 });
        const kind = guard.kind;
        // A physical value, or one of the neighbor an encounter meets, is fixed in the record, so an upper bound holds
        // as firmly as a lower one and both together are equality.
        const fixed = kind.startsWith("ReadableU32Field.") ? fixedSlot(ownerOf(guard), captures) : undefined;
        if (fixed && kind !== "ReadableU32Field.isNot") {
          const test = { code: fixed.descriptor.code, ...operand(argOf(guard, 0), captures) };
          return [...kind === "ReadableU32Field.atMost" ? [] : [push({ source: "capture", ...test })],
            ...kind === "ReadableU32Field.atLeast" ? [] : [push({ source: "captureAtMost", ...test })]];
        }
        if (kind === "elapsed" || kind === "due") {
          if (context !== "event" && context !== "root" && (kind === "due" || context !== "reaction")) {
            fail(guard, kind === "due" ? "due() guards only events, not reactions or request rules: it tests the event's own schedule."
              : "elapsed() guards only events and reactions: the record of a request or a transaction holds no game time.");
          }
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
        // Equality of a number field of this class, as a device field's (tet/docs/state-layout.md).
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
          if (kind === "DeviceClass.schedule" && (context === "rule" || context === "transaction")) {
            fail(call, `${context === "rule" ? "Request" : "A transaction's"} rules do not schedule events: their record holds no ` +
              "game time to count from; they may cancel one.");
          }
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
          if (!captures?.neighbor || !captures.subject?.(argOf(call, 0)?.value)) {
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
    function shape(event: Call, name: string): {
      captures?: Expr; dependency?: Expr; action: Expr; merge?: Expr;
      encounter?: "enter" | "leave"; tick?: { period: Expr; options?: Expr };
      /** A branched event's arm: its conditions, its actions and its place among the event's arms. */
      arm?: { conditions: readonly Condition[]; actions: readonly Expr[]; index: number; node?: Expr };
    } {
      const args = argsOf(event).slice(1);
      const kind = event.kind;
      // Each arm of a branched action is an event of its own.
      const found = armOf(definition, name);
      const taken = found?.branched.arms[found.index].arm;
      const arm = found && taken && { ...taken, index: found.index, node: taken.choices.at(-1)?.node };
      if (kind === "DeviceClass.tick") {
        const [period, ...rest] = args;
        const bound = rest.length > 0 && isBinding(rest[0]);
        const [captures, dependency, action, options] = bound ? rest : [undefined, ...rest];
        if (!period || rest.length < (bound ? 3 : 2) || rest.length > (bound ? 4 : 3)) {
          fail(event, "tick requires a name, a period, optional captures, a guard, an action and optional options.");
        }
        return { captures, dependency, action: action!, tick: { period, options }, arm };
      }
      if (kind === "DeviceClass.onEnter" || kind === "DeviceClass.onLeave") {
        // The call itself stands for its binding (`neighborBinding`); its action is what its callback returned.
        return { action: returnedOf(event), encounter: kind === "DeviceClass.onEnter" ? "enter" : "leave", arm };
      }
      switch (args.length) {
        case 1: return { action: args[0], arm };
        case 2: return isBinding(args[0]) ? { captures: args[0], action: args[1], arm }
          : { dependency: args[0], action: args[1], arm };
        case 3: return isBinding(args[0])
          ? { captures: args[0], dependency: args[1], action: args[2], arm }
          : { dependency: args[0], action: args[1], merge: args[2], arm };
        case 4: return { captures: args[0], dependency: args[1], action: args[2], merge: args[3], arm };
        default: fail(event, "Unsupported event registration.");
      }
    }

    // An event or tick whose action branches with guards or match is an event per arm, as an encounter is;
    // its dependency guards every arm.
    for (const [name, event] of [...events]) {
      const kind = event.kind;
      if (kind !== "DeviceClass.registerEvent" && kind !== "DeviceClass.tick") continue;
      const { action } = shape(event, name);
      const found = arms(action);
      if (!found.some(arm => arm.choices.length)) continue;
      events.delete(name);
      branch({ owner: definition, call: event, event: name, arms: [] }, name, found, text => text === undefined ? name
        : kind === "DeviceClass.tick" ? `tick(${name}, ${text})` : `${name}(${text})`, events);
      if (events.size > maxEntries) fail(event, `At most ${maxEntries} events are supported, each arm of a guards or match one.`);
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
    type Dependency = { dependency: Where; guards: Guard[] };
    const dependencies = new Map(names.flatMap((name): [string, Dependency][] => {
      const { dependency, arm } = shapes.get(name)!;
      if (arm?.conditions.length) {
        // An arm holds when its event's dependency and its own conditions do.
        const guards = [...dependency ? readGuards(dependency) : [], ...armGuards(arm)];
        if (guards.length > maxEntries) fail(events.get(name), `At most ${maxEntries} predicates are supported per arm.`);
        return [[name, { dependency: dependency ?? events.get(name)!, guards }]];
      }
      return dependency ? [[name, { dependency, guards: readGuards(dependency) }]] : [];
    }));
    /** The event an arm's key belongs to, by its registered name: the arms of a scheduled event share its due time. */
    const eventOf = (key: string) => armOf(definition, key)?.branched.event ?? key;
    /** An event's human-facing name: an arm's from its conditions (`branch`), else its key, the name it was given. */
    const labelOf = (key: string) => {
      const found = armOf(definition, key);
      return found ? found.branched.arms[found.index].label : key;
    };

    // A scheduled event keeps its pending due game time in a scalar state field of its own, after the declared
    // fields, so replay, checkpoints and recovery carry it like any state. 0 means nothing is pending.
    const dueFields = new Map<string, number>();
    let nextFieldCode = Math.max(0, ...[...game.fields, ...game.targets].map(item => item.fieldCode ?? 0));
    for (const name of names) {
      const uses = (dependencies.get(name)?.guards ?? []).filter((guard): guard is Call => guardKind(guard) === "due");
      if (uses.length > 1) fail(uses[1], "An event uses due() at most once.");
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
      const event = events.get(name)!;
      const { captures: capturesNode, action, merge, encounter, tick: tickNode, arm } = shapes.get(name)!;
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
        const start = actions(call => call, () => undefined).find(call => call?.kind === "Transaction.start");
        if (start) fail(start, "onLeave sees only the neighbor's id: start a transaction with it in onEnter.", leaveReadCode);
      }
      const tick = tickNode && tickTiming(name, event, tickNode);
      if (!capturesNode && !encounter && !dependency && !merge && !arm) {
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
      const captures: Binding = encounter ? neighborBinding(event, encounter)
        : capturesNode ? binding(capturesNode, encounter) : { call: event, slots: new Map() };
      const { guards } = dependencies.get(name) ?? { guards: [] };
      const due = dueFields.get(eventOf(name));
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
      const authored = actions(call => readAction(call, captures, eventContext),
        item => callbackAction(item, captures, eventContext, { starts: encounter !== "leave" }));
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
        const acts = (item: Action) => item.kind === "callback" && (game.callbacks![item.code - 1].parts.includes("neighbor") ||
          game.callbacks![item.code - 1].effects?.some(effect => effect.kind === "start"));
        if (authored.some(item => acts(item) || uses(item) || uses(item.slot) || item.args?.some(uses))) {
          fail(action, authored.some(item => acts(item) && !game.callbacks![item.code - 1].parts.includes("neighbor"))
            ? `Event "${name}" has a callback whose api may start a transaction with its bound neighbor: its guard must test present(n).`
            : `Event "${name}" acts on its bound neighbor: its guard must test present(n).`);
        }
      }
      // Without a merge (a game with a partial root) nothing is merged later; under today's solo runtime a partial-root package never runs
      // its merge, so the event's own action stands in for it.
      const merged = merge && ruleOf(merge, [], captures, eventContext, `${name}Merge`);
      const reconcile = merged ? merged.apply : updates;
      const mergeArms = merged?.arms ?? [];
      if (merge) merges.push({ node: nodeOf(merge), name });
      // Timers, due() and schedule() read the event's recorded game time, the payload word after the inputs; a start
      // counts its give-up time from it.
      const timed = guards.some(guard => ["elapsed", "due", "Stale.heardWithin"].includes(guardKind(guard))) ||
        [...apply, ...reconcile, ...mergeArms.flatMap(item => item.apply)].some(item => item.kind === "schedule") ||
        mergeArms.some(item => item.predicates.some(code => ["time", "heard"].includes(game.predicates[code - 1].source))) ||
        starts.length > 0 || usesApi([...apply, ...reconcile, ...mergeArms.flatMap(item => item.apply)],
          [...predicateCodes, ...mergeArms.flatMap(item => item.predicates)]);
      const node = nodeOf(dependency ?? event);
      game.operations.push({
        name: labelOf(name), key: name, predicate: predicateCodes[0] ?? 0,
        ...(predicateCodes.length > 1 ? { predicates: predicateCodes } : {}),
        sourceNode: node,
        ...(arm?.node ? { armNode: nodeOf(arm.node) } : {}),
        apply,
        reconcile,
        ...(mergeArms.length ? { reconcileArms: mergeArms } : {}),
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
        call: request.binding, slots: new Map(request.captures.map(item => [item.name, { list: !!item.list, descriptor: item }])),
      };
      const [, , third, fourth] = argsOf(request.call);
      const guards = fourth ? readGuards(third) : [];
      const rule = ruleOf(fourth ?? third, guards, captures, "rule", `${request.name}Request`, apply => {
        const pushes = apply.filter(item => item.kind === "push");
        if (pushes.length > 1) fail(fourth ?? third, `Request "${request.name}" pushes at most one timeline event per rule.`);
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
      const [, second, third] = argsOf(call);
      const guards = third ? readGuards(second) : [];
      const rule = ruleOf(third ?? second, guards, captures, "reaction", `${timelineEvent.name}Reaction`);
      // It reads the game time its device records with the timeline event: to schedule from it, test elapsed(), or give
      // it to a callback's api.
      const timed = ruleArms(rule).some(arm => arm.apply.some(item => item.kind === "schedule") ||
        arm.predicates.some(code => game.predicates[code - 1].source === "time") || usesApi(arm.apply, arm.predicates));
      const physical = [...captures.slots.values()].map(slot => slot.descriptor).filter(item => item.observe?.kind === "physical");
      (game.reactions ??= []).push({ timelineEvent: timelineEvent.code, ...rule, sourceNode: nodeOf(call),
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
        // A lone callback could be either; taken for the action, a guard would accept everything.
        if (label === "Respond" && args.length === 1 && callIn(args[0].value, "run")) {
          fail(args[0], "respond with a JS callback takes a guard and an action: respond(guard, action), or respond(run(() => true), action).", callbackCode);
        }
        const guardNode = args.length === 2 || (args.length === 1 && isPredicate(args[0])) ? args[0] : undefined;
        const actionNode = args.length === 2 ? args[1] : args.length === 1 && !guardNode ? args[0] : undefined;
        const writes = ["add", "subtract", "subtractClamped", "addClamped", "set"];
        const lowered = ruleOf(actionNode, guardNode ? readGuards(guardNode) : [], captures, "transaction", `${tx.name}${label}`, apply => {
          if (apply.some(item => writes.includes(item.kind) && game.fields[item.code - 1]?.scope === "global")) {
            fail(input, "A transaction's rules write local fields only: a global write there is refused for now.");
          }
          return apply;
        }, { physical });
        const polled = [...captures.slots.values()].map(slot => slot.descriptor).filter(item => item.observe?.kind === "physical");
        if (polled.length && !physical) fail(input, "onSettled and onFailed read no physical state: the outcome arrives by radio, not by an event.");
        return { ...lowered, ...(polled.length ? { physical: polled } : {}) };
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
      // The initiator's actions take no guard of their own; one that branches keeps its arms'.
      const outcome = (input: Call, label: string) => {
        const { apply, arms: found } = rule(input, label, false);
        return { apply, ...(found ? { arms: found } : {}) };
      };
      if (role === "initiator" && tx.settled) part.settled = outcome(tx.settled, "Settled");
      if (role === "initiator" && tx.failed) part.failed = outcome(tx.failed, "Failed");
      (game.transactions ??= []).push(part);
    }

    // Events and reactions may schedule a due() event.
    for (const name of dueFields.keys()) {
      if (!scheduled.has(name)) {
        fail(dependencies.get(names.find(key => eventOf(key) === name)!)!.dependency,
          `Event "${name}" uses due() but no event or reaction schedules it.`);
      }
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
  oneEncounterPerBinding();
  // An arm the author wrote that never runs: every arm of the event that takes it never does, as the arms before them
  // hold whenever they do. It is reported at its own pair, once.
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
        if (!choices.some(item => item.call === choice.call && item.index === choice.index)) choices.push(choice);
      }
    }
    for (const choice of choices) {
      const taking = branched.arms.flatMap((item, index) => item.arm.choices.some(other => other.call === choice.call &&
        other.index === choice.index) ? [index] : []);
      const dead = taking.map(index => never.find(item => item.arm === index));
      if (!dead.every(item => item)) continue;
      const covering = [...new Set(dead.flatMap(item => item!.covering))];
      const what = choice.call.kind === "match" ? "match" : "guards";
      report(nodeOf(choice.node), unreachableArmCode, `Arm ${choice.index + 1} of this ${what} never runs: the build found no ` +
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
   * One onEnter and one onLeave per binding, as the runtime groups their arms (`Interactions::add`): the class met, its
   * range (far when none is written) and its `where` as built; a visit, on the guest's side or the host's, by the class
   * alone, as a visit tries its arms by class (guests.md). A second one would merge into the first's arms at run time.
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
  "DeviceClass.schedule", "DeviceClass.cancel", "Transaction.start", "sequence", "guards", "match", "run"]);
/** The kinds of the calls that make a predicate or an invariant. */
const predicateKinds = new Set([...guardKinds, "all", "Aggregate.atMost", "Aggregate.atLeast", "Aggregate.equals", "exactlyOne",
  "conserved", "invariant"]);

/**
 * The first action or predicate the definition made that nothing it declared reaches: not a registration (an encounter's
 * callback's action included), a reaction, a transaction or its members, nor the exported package. Such a record is a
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
