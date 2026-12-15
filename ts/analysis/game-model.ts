import ts from "typescript";

export type FieldScope = "local" | "neighborhood" | "global" | "environment";
export type Initializer =
  | { kind: "literal"; value: number }
  /** `key` is the stable setup key. */
  | { kind: "bundle"; key: number; name: string; source?: SetupSource }
  | { kind: "random"; min: number; max: number };
export type FieldMetadata = {
  scope?: FieldScope;
  section?: "params" | "state";
  initializer?: Initializer;
  ownerClass?: number;
  fieldCode?: number;
};
export type Field = FieldMetadata & {
  name: string;
  value: number;
  min?: number;
  max?: number;
  /** `device`: a device id (docs/state.md), compared only for equality. */
  codecKind?: "number" | "flag" | "counter" | "device";
  /** A `setup.key` param of a list of setup names: the list's name. */
  names?: string;
  /** A runtime param: a reaction the build makes sets it, and nothing else does (docs/rules.md). */
  runtime?: boolean;
  /**
   * A neighborhood field: whether a resident reads it over the radio, so its class's beacon carries it. The build
   * decides it from the reads (`markAdvertised`); a field only guests read is advertised nowhere.
   */
  advertised?: boolean;
  /** Where the class declares it; none for those the build makes, such as a timer's due time. */
  node?: ts.Node;
};
/**
 * A monotonic field. `max` (an LVar joined by maximum) has a range. A field of the entries of a `keyed` or `indexed`
 * value of the game has a slot an entry (`slots`). Both exist only as LVars, never as shared values.
 */
export type Target = FieldMetadata & {
  name: string; kind: "flag" | "counter" | "max"; min?: number; max?: number; slots?: number;
};
/** A list of names the setup gives (`setup.names`): its variable's name, which is its setup key's, and how many. */
export type NamesList = { call: object; name: string; min: number; max: number };
/**
 * A field of the entries of a `keyed` or `indexed` value of the game (`name`): room for `room` entries, of which
 * there are at least `min`; the names of a `keyed` one, `fixed` at build or the setup's `list`.
 */
export type Nested = { name: string; room: number; min: number; fixed?: string[]; list?: string };
/** The kinds of shared value (docs/state.md), in the order of the C++ `shared::Kind`. */
export const sharedKinds = ["Sum", "Max", "Min", "Flag", "Latest", "Bounded"] as const;
/** What changes one, by its kind. */
export const sharedOperations = {
  Sum: ["add"], Max: ["max"], Min: ["min"], Flag: ["raise"], Latest: ["set"], Bounded: ["add", "subtract"],
} as const satisfies Record<typeof sharedKinds[number], readonly string[]>;
/** A value many devices change, in the game's `global` state, kept within `min` and `max`. */
/**
 * What `cls.all` reads (docs/state.md): the numbers in the `global` state of each class it reads, by class, and what it
 * works out of them over the devices of a class, each tested as a slot after the shared values'.
 */
export type DeviceValues = {
  fields: { cls: number; index: number; min: number; max: number }[];
  counts: { of: "count" | "sum" | "max" | "min"; cls: number; field: number; where: { field: number; min: number; max: number }[] }[];
};

export type SharedValue = {
  name: string; kind: typeof sharedKinds[number]; min: number; max: number; value: number;
  /** A field of an entry of a `keyed` or `indexed` value: `<value>.<field>`, and the entry's index. */
  nested?: { name: string; entry: number };
};
/**
 * A container field of a class's local state (docs/state.md): `capacity` elements of `bits` bits,
 * numbers or device ids in `min`..`max`, packed from index 0; the all-ones pattern marks an empty slot. A ring drops its
 * oldest element, a stack refuses an append when full, an array is full from the start of `fill`.
 */
export type Container = {
  name: string; kind: "ring" | "stack" | "array"; capacity: number; bits: number; device: boolean; min: number; max: number;
  fill: number; node: ts.Node;
  /** A `log`'s record: its fields, each in its bits of the element from bit `shift` up (docs/state.md#log). */
  record?: RecordPart[];
};
/** A field of a `log`'s record: a number up to `max` in `bits` bits from bit `shift`; a `time` one is stamped. */
export type RecordPart = { name: string; shift: number; bits: number; max: number; time?: boolean };
/**
 * A value an action or predicate uses: a literal `value`, or a capture element, or a scalar field; or a device id that
 * is not recorded: the device's own (`self`) or, in a transaction's rules, the other side's (`counterpart`); or element
 * `position` of container `container` (1-based), -1 its last, none its size.
 */
export type Operand = {
  value: number; capture?: number; element?: number; valueField?: number; self?: boolean; counterpart?: boolean;
  container?: number; position?: number;
  /** Of a `log` element: one field of its record. */
  part?: RecordPart;
  /** An entry of a transaction's message that is a test (`event.flag`): 1 when all these predicates hold, else 0. */
  holds?: number[];
  /** A number computed from others (docs/rules.md#arithmetic): `op` of `args`, in a wide signed number. */
  arith?: { op: ArithmeticOp; args: Operand[] };
};
/** The operations of arithmetic in rules (docs/rules.md#arithmetic). */
export type ArithmeticOp = "plus" | "minus" | "times" | "div" | "mod" | "least" | "most" | "clamp";
/**
 * `field`: scalar field `code` is at least the operand. `target`: a ledger threshold (legacy).
 * `time`: the event's recorded game time is at least `value` ms; `code` is 0.
 * `due`: scalar field `code` holds a pending due time (nonzero) and the recorded game time is at least it.
 * `atMost`: scalar field `code` is at most the operand (single-writer fields only).
 * `capture`: the recorded read with capture code `code` is at least the operand.
 * `lvar`: LVar target `code` (its `slot` for an entry of a `keyed` or `indexed` value) is at least the operand; nothing recorded.
 * `absent`: the neighbor binding whose id capture has code `code` bound nobody (recorded 0); `present(n)` is a
 * `capture` predicate of at least 1 on the same capture.
 * `heard`: the event's recorded game time less the recorded heard time of capture `code` is at most `value` ms.
 * `captureAtMost`: the recorded value of capture `code` is at most the operand: a physical value, fixed in the record.
 * `equal` and `differs`: device id field `code` holds, or does not hold, the operand's id (0: none).
 * `active`: lasting timeline event type `code` is underway where the rule runs (`atLeast`, one or more) or not (`atMost`,
 * none), of those whose data hold `where` (docs/sessions.md#lasting-events); nothing recorded.
 * `shared`: the package's shared value `code` (1-based), as the device shows it, is `atLeast` or `atMost` the operand
 * (`test`); nothing recorded.
 * `container`: a test of container `code` (1-based): whether it holds the operand, or its element `index` (-1 its
 * last; none, its size) against the operand. Past its size the guard is false.
 */
export type Predicate = {
  name: string;
  source: "field" | "target" | "time" | "due" | "atMost" | "capture" | "captureAtMost" | "lvar" | "absent" | "heard"
    | "equal" | "differs" | "container" | "callback" | "shared" | "active";
  /** For `callback`, the 1-based index of the JS callback in `GameModel.callbacks` (docs/screens.md). */
  code: number; value: number;
  /** `inBits` / `notInBits`: bit `element` of the operand is 1 / 0 (0 for an element of 32 or more). */
  test?: "has" | "atLeast" | "atMost" | "is" | "isNot" | "inBits" | "notInBits";
  index?: number;
  valueField?: number;
  capture?: number;
  element?: number;
  self?: boolean;
  counterpart?: boolean;
  /** A computed number (docs/rules.md#arithmetic) to compare with. */
  arith?: Operand["arith"];
  slot?: Operand;
  /** Of a `log` element: the field of its record it tests. */
  part?: RecordPart;
  /** Of a shared value's: whether it is of the rule's conditions, not a branch's test. */
  condition?: boolean;
  /** Of `active`: the data each event tested must hold, an operand by its bytes' place in the data. */
  where?: (Operand & { offset: number; width: number })[];
};
/**
 * What a recorded read takes: an LVar's exact value, the max, sum or number of the neighbours in a range, the 6-byte id a neighbor
 * binding bound (`neighbor`), a value the bound neighbor advertised (`neighborValue`), or when another read's value was
 * heard (`heard`), or a physical value the device's poll function reported (`physical`).
 */
export type ObservationKind =
  | "environment" | "neighborhoodMax" | "neighborhoodSum" | "neighborhoodCount" | "neighbor" | "neighborValue" | "heard"
  | "physical" | "global";
/** A neighbor binding's test of an advertised value: field `code` (owner class × 65536 + field code) in `min`..`max`. */
export type NeighborCondition = { code: number; min: number; max: number };
/**
 * `payloadWord`: the recorded capture's position among the event's recorded values, from 1, each element one; recorded
 * values are packed in that order at their widths. With `observe`, the creating device writes it with the value it
 * reads of field `observe.code` (owner class × 65536 + field code), at `slot` for an entry of a `keyed` or `indexed` value; such values follow
 * the device adapter's. A binding (`neighbor`) has the class index as `code`, as a `neighborhoodCount` has; it and the
 * neighborhood aggregates have their `range` (0 touch, 1 near, 2 far) and their `where` tests. A bound value (`neighborValue`) names its binding's capture code as `of`, and a heard time (`heard`) the
 * capture it times. A physical value (`physical`) has the physical field's index as `code`.
 */
export type Capture = {
  name: string; code: number; min: number; max: number; count: number;
  payloadWord?: number;
  /** A device id (`event.device()`, a binding's `.id`, a bound neighbor's device field): six bytes, never a number. */
  id?: boolean;
  /** Declared with `event.list` (request and timeline event data, whose arguments are then arrays). */
  list?: boolean;
  /** Declared with `event.key` of a list of setup names: that list's name. */
  names?: string;
  observe?: {
    kind: ObservationKind; code: number; slot?: Operand; range?: number; where?: NeighborCondition[]; of?: number;
  };
};
/**
 * `start`: start transaction `code` with the neighbor whose owner id is capture `capture`, `args` its data in
 * capture-name order; the build moves it out of `apply` into `Operation.start` (docs/rules.md).
 * `schedule`: field `code` becomes the event's recorded game time plus the operand, in ms (`value`, or param
 * `valueField`); fails past u32.
 * `contribute`: add the operand to LVar or local monotonic target `code` (raise a Flag, join a Max), at `slot` for an
 * entry. `send`: send request `code` with `args` in capture-name order. `push`: push timeline event `code`.
 * `share`: change shared value `code` (1-based) by the operand, subtracting it if `subtract`.
 * `append`, `pop`, `clear` and `put` (element `index`): container `code` (1-based).
 * `callback`: run JS callback `code` (1-based in `GameModel.callbacks`; docs/screens.md).
 */
export type Action = {
  code: number;
  kind: "add" | "subtract" | "subtractClamped" | "addClamped" | "set" | "schedule" | "contribute" | "send" | "push" | "start"
    | "append" | "pop" | "clear" | "put" | "callback" | "share";
  index?: number;
  subtract?: boolean;
  value: number;
  capture?: number;
  element?: number;
  valueField?: number;
  self?: boolean;
  counterpart?: boolean;
  /** A computed number (docs/rules.md#arithmetic). */
  arith?: Operand["arith"];
  slot?: Operand;
  args?: Operand[];
  /** An append to a `log`: its record's fields, `args` in order, the `time` one's the event's game time. */
  record?: RecordPart[];
};
export type Contribution = { code: number; value: number };
/**
 * A JS callback a handler runs, as an action (`({ local, inputs }) => void`) or a guard (`=> boolean`), with the `parts`
 * of its one argument that it names, and the captures of them by path (docs/screens.md). `node` is the function's source.
 */
export type Callback = {
  node: ts.Node; role: "action" | "predicate"; parts: CallbackPart[]; captures: { name: string; code: number; count: number; list?: boolean }[]; 
  /** The locals of an enclosing function it names, as they were after the definition ran. */
  enclosing?: Record<string, unknown>;
  /** A top-level variable of a file, as it was after the definition ran. */
  topLevel?: (file: ts.SourceFile, name: string) => unknown;
  /** Its place among the functions `GameModel.callbackCode` registers. */
  slot?: number;
  /** Whether it takes an `api`, and whether it runs on the root, where the api may read LVars. */
  api?: boolean; root?: boolean;
  /** What its `api` may do where it runs, besides LVars. */
  effects?: CallbackEffect[];
};
/** Who applies a merge; by the code `shared::Application` has. */
export const applications = ["auto", "manualHighSeverity", "manualLowSeverity"] as const;
export type Application = typeof applications[number];
/** What a JS callback's argument may hold: the class's state by scope and its params, what the event recorded, the api. */
export const statePartNames = ["local", "neighborhood", "global", "params"] as const;
export const callbackPartNames = [...statePartNames, "inputs", "neighbor", "physical", "api"] as const;
export type CallbackPart = typeof callbackPartNames[number];
/**
 * One thing a callback's `api` may do (docs/screens.md): `send` request or `push` timeline event `code`, with
 * `data` in capture-name order; `schedule`, or cancel, the event whose due time is scalar field `code`.
 */
export type CallbackEffect =
  | { kind: "send" | "push"; name: string; code: number; data: Capture[] }
  | { kind: "schedule" | typeof sharedOperations[typeof sharedKinds[number]][number]; name: string; code: number };
/** An arm the author wrote, a `when` or an `else`: what tells it from others, and where build output says it is. */
export type ArmChoice = { id: object; last: boolean; node: ts.Node };
export type Operation = {
  name: string;
  predicate: number;
  /** Optional conjunction; predicate retains the first index for old single guards. */
  predicates?: number[];
  sourceNode?: ts.Node;
  /** An arm of a branched event's action: its own place, the innermost arm it takes, where build output says it is. */
  armNode?: ts.Node;
  /** The arms the author wrote that an arm of a branched action takes, in the order of its conditions (`unreachable-arms.ts`). */
  choices?: ArmChoice[];
  /** A tick: where its period is written. */
  periodNode?: ts.Node;
  apply: Action[];
  reconcile: Action[];
  /**
   * What the root may do later in the event's place under a full root, and by whom, an index in `applications`
   * (docs/state.md).
   */
  merge?: { apply: Action[]; application: number };
  /** The tests of its postcondition, of shared values. */
  post?: number[];
  contribution?: Contribution;
  captures?: Capture[];
  rejectOnSubmit?: boolean;
  /** The root's event that sends the timeline event of this step of the game's schedule (docs/rules.md#schedule). */
  schedule?: number;
  /** The event records its device's game time as a u32 after its recorded inputs. */
  timed?: boolean;
  /** A scheduled event: the scalar field holding its pending due game time; its apply starts by clearing it. */
  due?: number;
  /**
   * Spends the timer of a rule that its game refuses (`spendRefused` in `device-class.ts`): all it does is clear `due`.
   * With `of`, that event's condition holds and its action cannot be made (`misfit` in `spent-timers.ts`); without, no
   * arm's condition holds.
   */
  spends?: { of?: number };
  /** Made by the runtime when a neighbor enters (`onEnter`) or leaves (`onLeave`) its binding, never by the adapter. */
  encounter?: "enter" | "leave";
  /** Unique within its class, which orders the codes; `name` is human-facing and may repeat (an arm's). */
  key?: string;
  /** An arm of a branched event's action, or an encounter's: its place among the arms, which the runtime tries in order. */
  arm?: number;
  /** An arm of a branched event or tick: the event's registered name, by which its device adapter submits the first. */
  event?: string;
  /** An arm of a branched event or tick: the code of its next arm, tried when its guard does not hold. */
  next?: number;
  /** The root's event for the organizer's change of runtime param `name`, which starts at `value`; pushes `timelineEvent`. */
  param?: { name: string; value: number; timelineEvent: number };
  /** A tick: made by the runtime every `period` ms of game time; a merged run of it spans at most `maxMerge` ms. */
  tick?: { period: number; maxMerge: number };
  /**
   * Its action starts transaction `code` with the bound neighbor whose owner id is capture `owner`, with `args` as the
   * transaction's data: an outward effect, so the event never merges, and timed, as the give-up time counts from it.
   */
  start?: { code: number; owner: number; args: Operand[] };
};
/**
 * An arm of a branched action that is no event: a reaction's, a request rule's, a transaction rule's or a merge's. The
 * first whose predicates hold runs; with none the rule does not apply (a merge does nothing).
 */
export type RuleArm = { predicates: number[]; apply: Action[] };
/**
 * A class's part in one transaction (docs/rules.md): its role, the failure mode,
 * the counterpart class (package class index), whether the response writes, the transaction's data, and the rules it runs: the responder's `respond`
 * (always), the initiator's optional `settled`. A trade that fails runs nothing.
 */
export type TransactionRole = {
  name: string; code: number; role: "initiator" | "responder"; onPart: "assumeFailed" | "assumeSucceeded"; giveUpAfter: number;
  counterpart: number;
  /** Whether the responder's half writes anything: it then holds its part back until the initiator confirms. */
  writes: boolean;
  data: Capture[];
  /**
   * Its messages, the words after the data: the offer the initiator sends, the answer the responder sends with its
   * accept. `passOn`: the entry passes a field of its sender on (its code), sent with the sender's reservations applied.
   */
  offer: (Capture & { passOn?: number })[];
  answer: (Capture & { passOn?: number })[];
  respond?: { predicates: number[]; apply: Action[]; arms?: RuleArm[]; physical?: Capture[] };
  /** The responder's: what it computes for each entry of the answer, its fields, params and the offer. */
  reply?: Operand[];
  /**
   * The initiator's, of a type with an answer: the tests of its request that read the answer, tested when the accept
   * comes; `late` when its request takes amounts from the answer, made then too.
   */
  check?: { predicates: number[]; late: boolean };
  settled?: { apply: Action[]; arms?: RuleArm[] };
  sourceNode?: ts.Node;
};
/** A physical field of a class, by its index in name order: `min` through `max` (a Flag 0 through 1). */
export type PhysicalField = { name: string; codecKind: "number" | "flag"; min: number; max: number };
/** A timeline event type of the root class. Codes are package-wide, by name. */
export type RootTimelineEvent = {
  name: string; code: number; data: Capture[]; once: boolean; sourceNode?: ts.Node;
  /** What a device that hears it late does: absent means "now" (docs/sessions.md#late-entries). */
  late?: Late;
  /** The organizer's change of a runtime param, not the game's. */
  param?: boolean;
  /**
   * A lasting one: its length in seconds unless a send gives its `length`, and the code of its end's type
   * (docs/sessions.md#lasting-events).
   */
  lasts?: number; end?: number;
  /** The end of a lasting one: the code of its type. Never sent; classes react to it. */
  ends?: number;
};
/** A request type of the root class and the rule the root runs for it. Codes are package-wide, by name. */
export type RootRequest = {
  name: string; code: number; captures: Capture[]; predicates: number[]; apply: Action[]; arms?: RuleArm[]; sourceNode?: ts.Node;
};
/** A device class's reaction to timeline event `timelineEvent` (its code); `captures` are the timeline event's data. */
/** `timed`: the action schedules an event, from the game time the device recorded when it applied the timeline event. */
/** `physical`: the physical values it reads, recorded after the timeline event's data. */
export type Reaction = {
  timelineEvent: number; predicates: number[]; apply: Action[]; arms?: RuleArm[]; timed?: boolean; physical?: Capture[]; sourceNode?: ts.Node;
};
/**
 * Where a setup key's value comes from (docs/storage.md): the device's or card's row, the setup's
 * game-wide values (`defineGame`), or the persistent name a device row matched, through the key's labels.
 */
export type SetupSource = "row" | "game" | "identifier";
/** A setup key, shared by every field initialized from it. */
export type SetupKey = {
  key: number;
  name: string;
  /** `names`: a list of names; its range is how many. */
  kind: "number" | "flag" | "names";
  min: number;
  max: number;
  labels: { label: string; value: number }[];
  /** Of a key that picks one of a list of setup names: the list's key name. */
  names?: string;
  /** Absent: from the row. */
  source?: Exclude<SetupSource, "row">;
  /**
   * A row key that the setup tool works out for each row, which the setup does not give (docs/setups.md): the position
   * of the row's name in the list `names` (`setup.fromIdentifier(name, list)`), or the bits of the nodes linked to the
   * row's node, the value of key `node`, in the graph the setup gives as `graph` (`<graph>.neighbours`). The package
   * holds it as any row key.
   */
  derived?: { from: "name"; names: string } | { graph: string; nodes: string; edges: number; node: string };
};
/** Environment start value, resolved once by the root when it creates a session. */
export type EnvironmentInitializer =
  | { code: number; kind: "literal"; value: number }
  | { code: number; kind: "random"; min: number; max: number }
  | { code: number; kind: "bundle"; key: number };
/** One device adapter entry file for a (class, device type) pair. */
export type AdapterDeclaration = { className: string; deviceType: string; path: string; node?: ts.Node };
/** One interaction's declared timing: `listener` hears neighbors of class `neighbor` (class names). */
export type NeighborhoodPair = {
  listener: string; neighbor: string; advertiseEvery?: number; leaveAfter?: number; node?: ts.Node;
};
/** Distance thresholds of one device type, in dBm. */
export type DistanceThreshold = { deviceType: string; touch: number; near: number };
/** `definePackage({ deviceTypes })`: one device type's table budgets in bytes, the defaults filled in. */
export type DeviceTypeBudget = { deviceType: string; neighborhoodBytes: number; transactionBytes: number; node?: ts.Node };
/** `definePackage({ neighborhood })`, with the game-wide defaults filled in; distances sorted by device type bytes. */
export interface NeighborhoodDeclaration {
  advertiseEvery: number;
  leaveAfter: number;
  pairs: NeighborhoodPair[];
  distance: DistanceThreshold[];
  node?: ts.Node;
}
/** Package-wide metadata, shared by every class of one build. */
/**
 * A step of the game's schedule (docs/rules.md#schedule): what the root does, by which clock and after how many
 * seconds, a literal or the game-wide value of setup key `key`, also seconds, and whether it is written into the timeline ahead. A step
 * that sends a timeline event does so by the root's event whose `schedule` is the step's index.
 */
export interface ScheduleStep {
  action: "start" | "pause" | "provision" | "endProvision" | "send";
  clock: "gameTime" | "after" | "sinceStart";
  seconds: number;
  key?: number;
  prepared: boolean;
}
export interface PackageMetadata {
  /** The `definePackage(...)` call, or the default export: where the build reports what concerns the whole package. */
  node?: ts.Node;
  keys: SetupKey[];
  environment: EnvironmentInitializer[];
  adapters: AdapterDeclaration[];
  /** Neighborhood timing and distances; the defaults when the package declares none. */
  neighborhood?: NeighborhoodDeclaration;
  /** The shared values, each one's place its slot in every class. */
  shared?: SharedValue[];
  /** The values of devices that `all` reads, and its counts of them, whose slots follow the shared values'. */
  devices?: DeviceValues;
  /** The fields of the entries of `keyed` and `indexed` values of the game. */
  nested?: Nested[];
  /** Table budgets of the device types the package names; others have the defaults. */
  deviceTypes?: DeviceTypeBudget[];
  /** The interfaces each device type that the package says so for hosts guests by (device-types.ts). */
  hostInterfaces?: Readonly<Record<string, readonly string[]>>;
  /** How many hours a session is expected to last, from definePackage's `expectedHours`. */
  expectedHours?: number;
  /** How long after its event a merge marked "auto" applies by itself, in ms, from definePackage's `autoMergeAfter`. */
  autoMergeAfter?: number;
  /** The game's schedule, from definePackage's `schedule` (docs/rules.md#schedule). */
  schedule?: ScheduleStep[];
  /**
   * Who may change a device's own state (games with a full root; docs/full-root.md).
   * Absent means `"pausedCorrectionsOnly"`, the only setting of a game with a partial root.
   */
  corrections?: Corrections;
  /** What a device that hears a pause late does: definePackage's `late.pause`; absent means "now". */
  latePause?: Late;
  /**
   * Partial or full, derived from the constructs the package uses unless definePackage declares `root`
   * (docs/rules.md). Until the partial-root runtime replaces solo mode, the package's root byte
   * still follows `GameModel.requiredRoot`.
   */
  kind?: "partial" | "full";
  /** Timeline event types of the root class, by code. */
  timelineEvents?: RootTimelineEvent[];
  /** The invariant bundle, ES5, when a full root checks them (invariants.ts). */
  invariants?: string;
  /** The game-wide invariants as declared, which the build checks against the rules (invariant-checks.ts). */
  declaredInvariants?: DeclaredInvariant[];
}
/**
 * A field an invariant reads: field `field` (1-based) of class `cls` (package class index), or the game's shared value
 * `shared` (1-based slot); `label` is `class.field`.
 */
export type InvariantField = { cls: number; field?: number; shared?: number; label: string };
/** One side of an invariant's comparison: a literal, or an aggregate over the devices. */
export type InvariantAggregate =
  | { kind: "literal"; value: number }
  | { kind: "total"; fields: InvariantField[] }
  | { kind: "highest" | "lowest"; field: InvariantField }
  | { kind: "count"; cls: number };
/** A game-wide invariant: its name, where it is declared, and its check. */
export type DeclaredInvariant = { name: string; node: ts.Node } & (
  | { kind: "conserved"; fields: InvariantField[] }
  | { kind: "exactlyOne"; field: InvariantField }
  | { kind: "compare"; op: "atMost" | "atLeast" | "equals"; left: InvariantAggregate; right: InvariantAggregate }
  | { kind: "function" });
/** A class of guests, run by hosts of its host classes during a visit. */
export interface GuestClass {
  /** Indexes of the classes whose hosts may run it, in build (name) order. */
  hosts: number[];
  node: ts.Node;
}
export type Corrections = "pausedCorrectionsOnly" | "liveCorrections";
/** What a device that hears a timeline entry late does with it (docs/sessions.md#late-entries). */
export type Late = "now" | "atItsTimeIfAlone" | "atItsTime";
export const lates: readonly Late[] = ["now", "atItsTimeIfAlone", "atItsTime"];
export interface GameModel {
  /** Its declaration, `deviceClass(...)` or `defineGame(...)`: where the build reports what concerns the whole class. */
  node?: ts.Node;
  requiredRoot?: "partial" | "full";
  guest?: GuestClass;
  /** A host class's `provisions(guest)` calls: the guest class (by index) it gives a card no setup row names. */
  provisions?: { guest: number; node: ts.Node }[];
  classInfo?: { name: string; code: number; root: boolean };
  /** Its params that the build fixes (`literal.number`): no field, the number wherever it is read. */
  literals?: { name: string; value: number }[];
  /** Stable setup keys this class's setup row must contain, ascending. */
  requiredKeys?: number[];
  package?: PackageMetadata;
  fields: Field[];
  targets: Target[];
  /** Container fields of its local state, in declaration order after its scalar fields (partial-root runtime classes only). */
  containers?: Container[];
  /** Physical state its events may read (games with a partial root). */
  physical?: PhysicalField[];
  predicates: Predicate[];
  operations: Operation[];
  /** The root class's request types, by code (only on the root class). */
  requests?: RootRequest[];
  /** This device class's reactions to timeline events. */
  reactions?: Reaction[];
  /** Its parts in transactions, by transaction code (games with a partial root). */
  transactions?: TransactionRole[];
  /** The JS callbacks its handlers run, each use its own (docs/screens.md). */
  callbacks?: Callback[];
  /** The callbacks bundled with what they use and lowered to ES5: calls `__tetRegister` with each distinct one. */
  callbackCode?: string;
}
/** `code` is the GAME diagnostic number; 1003 (unsupported) unless the failure has its own. */
export class InvalidDefinition extends Error {
  /**
   * `related`: the calls of the definition's own functions that led to `node`, innermost first. `notes`: other places the
   * message concerns, each said in its own words, as where a duplicate was first declared.
   */
  constructor(readonly node: ts.Node, message: string, readonly code = 1003, readonly related: readonly ts.Node[] = [],
    readonly notes: readonly { node: ts.Node; message: string }[] = []) { super(message); }
}

/** The most refusals one build reports (docs/errors.md): it stops at the next one. */
export const maxRefusals = 50;

/** The refusals of one stage of a build, in the order they were found; the first is the error itself. */
export class InvalidDefinitions extends InvalidDefinition {
  /** `capped`: the build stopped at `maxRefusals`, and there may be more. */
  constructor(readonly all: readonly InvalidDefinition[], readonly capped = false) {
    super(all[0].node, all[0].message, all[0].code, all[0].related, all[0].notes);
  }
}

/**
 * Collects refusals so that one build reports several (docs/errors.md): code that refuses by throwing InvalidDefinition
 * runs in `attempt`, which keeps the refusal and goes on past it, and `checkpoint` ends the stage by throwing what was
 * kept. One place is refused once: a later refusal at the same source is dropped, as it most likely follows from the
 * first.
 */
export class Refusals {
  readonly found: InvalidDefinition[] = [];
  private readonly places = new Set<string>();

  /** Runs `body`; what it refuses is kept, and `undefined` returned. */
  attempt<T>(body: () => T): T | undefined {
    try {
      return body();
    } catch (error) {
      if (error instanceof InvalidDefinitions || !(error instanceof InvalidDefinition)) throw error;
      this.keep(error);
      return undefined;
    }
  }

  /** Keeps a refusal; at `maxRefusals`, the stage ends. */
  keep(error: InvalidDefinition): void {
    const node = error.node;
    const place = `${node.getSourceFile().fileName}:${node.getStart()}:${node.end}`;
    if (this.places.has(place)) return;
    this.places.add(place);
    this.found.push(error);
    if (this.found.length >= maxRefusals) throw new InvalidDefinitions(this.found, true);
  }

  /** Whether anything was refused. */
  get any(): boolean { return this.found.length > 0; }

  /** Ends the stage if anything was refused, past the first `from`: what follows would build on what was refused. */
  checkpoint(from = 0): void {
    if (this.found.length > from) throw new InvalidDefinitions(this.found);
  }
}

/**
 * The ways a rule runs, each with every predicate it needs: its arms, after the rule's own guard, or the rule itself.
 * A responder's own guard is read before its half writes and its arms after the initiator's came in.
 */
export function ruleArms(rule: { predicates?: number[]; apply: Action[]; arms?: RuleArm[] }): RuleArm[] {
  const predicates = rule.predicates ?? [];
  return rule.arms?.map(arm => ({ predicates: [...predicates, ...arm.predicates], apply: arm.apply })) ?? [{ predicates, apply: rule.apply }];
}

/** A rule's human-facing name and where its source is, `enter(factory, else) [game.ts:42]`. */
export function located({ name, sourceNode, armNode }: { name: string; sourceNode?: ts.Node; armNode?: ts.Node }): string {
  const node = armNode ?? sourceNode;
  if (!node) return name;
  const file = node.getSourceFile();
  const { line } = file.getLineAndCharacterOfPosition(node.getStart());
  return `${name} [${file.fileName.split("/").pop()}:${line + 1}]`;
}

/** Action kinds that write a container. */
export const containerActions: readonly Action["kind"][] = ["append", "pop", "clear", "put"];

/** Normalize legacy single guards and scoped conjunctions. Indices are one-based. */
export function operationPredicates(game: GameModel, operation: Operation): Predicate[] {
  return (operation.predicates ?? (operation.predicate ? [operation.predicate] : []))
    .map(index => game.predicates[index - 1]);
}

/** Whether one of the JS callbacks among `actions` may change a field of `scope`: it names that part of the state. */
export function callbackWrites(game: GameModel, actions: readonly Action[], scope: FieldMetadata["scope"]): boolean {
  return actions.some(item => item.kind === "callback" && game.callbacks![item.code - 1].parts.some(part => part === scope));
}
/** What the JS callbacks among `actions` do through their `api`. */
export function callbackEffects(game: GameModel, actions: readonly Action[]): CallbackEffect[] {
  return actions.flatMap(item => item.kind === "callback" ? game.callbacks?.[item.code - 1]?.effects ?? [] : []);
}

/** A line of a table the runtime reads (`JsGame::Words`). */
export function tableLine(words: readonly (string | number)[]): string {
  for (const word of words) {
    if (/[\t\n]/.test(String(word))) throw Error(`A name in a game has a tab or a line break: ${JSON.stringify(word)}`);
  }
  return words.join("\t");
}
