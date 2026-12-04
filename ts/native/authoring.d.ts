import type { VerificationQuery } from "../verification/model.js";

export interface PredicateDefinition {
  readonly source: "field" | "target";
  readonly name: string;
  readonly atLeast: number;
}

export interface FieldUpdate {
  readonly field: string;
  readonly kind: "add" | "subtract";
  readonly value: number;
}

export interface Operation {
  readonly predicate?: string;
  readonly apply?: readonly FieldUpdate[];
  readonly reconcile?: readonly FieldUpdate[];
  readonly contribution?: { readonly target: string; readonly value: number };
  readonly requiresStable?: boolean;
  readonly verification?: VerificationQuery | readonly VerificationQuery[];
}

export interface GameDefinition {
  readonly fields: Readonly<Record<string, number>>;
  readonly targets: Readonly<Record<string, "flag" | "counter">>;
  readonly predicates: Readonly<Record<string, PredicateDefinition>>;
  readonly operations: Readonly<Record<string, Operation>>;
}

/** Build-time declaration. Native code implements the game and these data types. */
export declare function defineGame<const D extends GameDefinition>(definition: D): D;

// Device-class authoring. All functions below are build-time descriptions;
// none load a JavaScript game runtime onto the device.
declare const actionBrand: unique symbol;
declare const stableActionBrand: unique symbol;
declare const randomSpecBrand: unique symbol;
declare const eventSpecBrand: unique symbol;
declare const captureBrand: unique symbol;
declare const capturesBrand: unique symbol;
declare const fieldBrand: unique symbol;
declare const conditionBrand: unique symbol;
declare const setupValueBrand: unique symbol;
declare const observedBrand: unique symbol;
declare const fieldScopeBrand: unique symbol;
declare const notificationBrand: unique symbol;
declare const requestBrand: unique symbol;

export interface Action { readonly [actionBrand]: true }
export interface StableAction extends Action { readonly [stableActionBrand]: true }
export type ActionTree = Action | readonly ActionTree[];
export type StableActionTree = StableAction | readonly StableActionTree[];
export declare function sequence(...children: readonly StableActionTree[]): StableAction;
export declare function sequence(...children: readonly ActionTree[]): Action;

export interface RandomSpec<T> { readonly [randomSpecBrand]: T }
export interface EventSpec<T> { readonly [eventSpecBrand]: T }
export interface Captured<T> { readonly [captureBrand]: T }
export interface CapturedList<T> extends Captured<readonly T[]> {
  readonly length: number;
  at(index: number): Captured<T>;
}
export type CaptureMap = Readonly<Record<string, RandomSpec<unknown>>>;
export type EventCaptureMap = Readonly<Record<string, RandomSpec<unknown> | EventSpec<unknown>>>;
type CaptureSpec<T> = RandomSpec<T> | EventSpec<T>;
export interface CaptureBinding { readonly [capturesBrand]: true }
export type Captures<M extends EventCaptureMap> = CaptureBinding & {
  readonly [K in keyof M]: M[K] extends RecordedRead
    ? ObservedValue
    : M[K] extends CaptureSpec<readonly (infer T)[]>
    ? CapturedList<T>
    : M[K] extends CaptureSpec<infer T> ? Captured<T> : never;
};
export declare namespace random {
  /** Inclusive u32 bounds. Arguments must be build-time constants. */
  function u32(min: number, max: number): RandomSpec<number>;
  /** Fixed-length list of independent draws with replacement. */
  function list(length: number, element: RandomSpec<number>): RandomSpec<readonly number[]>;
  /** At most 32 names and 64 total scalar/list elements per event. */
  function capture<const M extends CaptureMap>(values: M): Captures<M>;
}
export declare namespace event {
  /** Inclusive bounds of a u32 supplied when the event is submitted. */
  function u32(min: number, max: number): EventSpec<number>;
  /** A fixed-length list supplied when the event is submitted. */
  function list(length: number, element: EventSpec<number>): EventSpec<readonly number[]>;
  /**
   * Bind recorded event inputs and optional deterministic random draws.
   * Payload words follow capture-name order, with list elements contiguous.
   * At most 24 recorded input words fit in one event. Random draws use no payload words.
   */
  function capture<const M extends EventCaptureMap>(values: M): Captures<M>;
}

/**
 * A value of other devices that a rule reads in a game with a partial root: bind it in `event.capture` like a recorded input. The
 * device that creates the event records what it knows when it creates it, in one payload word after the device adapter's
 * inputs; replay reads that word, so the rule's result never changes afterwards. Verification treats it as any value
 * in the field's declared range.
 */
export interface RecordedRead extends EventSpec<number> { readonly [observedBrand]: true }
/** A recorded read: an operand, and testable with `atLeast` only (an upper bound on a growing value would not last). */
export interface ObservedValue extends Captured<number> {
  atLeast(value: U32PredicateOperand): Predicate;
}
/** A state field of `S` scope, of any device class. */
export type ScopedField<S extends FieldScope> =
  | (ReadableField<number> & Scoped<S>)
  | (ReadableField<boolean> & Scoped<S>);
export declare namespace observe {
  /**
   * An LVar's exact value as the creating device knows it: its start value joined with every contribution heard. A
   * KeyedCounter needs `slot`: a literal, or an info field initialised from the counter's setup key.
   */
  function environment(field: ScopedField<"environment">, slot?: U32Operand): RecordedRead;
  /** Over the other owners of the field's class in radio reach of the creating device. */
  namespace neighborhood {
    /** The largest value; the field's declared minimum when none is in reach. */
    function max(field: ScopedField<"neighborhood">): RecordedRead;
    /** The sum of the values, saturating at u32 (for a Flag: how many raised it); 0 when none is in reach. */
    function sum(field: ScopedField<"neighborhood">): RecordedRead;
  }
}

export interface SetupValue<T> { readonly [setupValueBrand]: T }
export declare namespace setup {
  /**
   * Read an initializer from the device's setup row. The row key is
   * `fnv1a32("tet.setup:" + name) | 0x80000000`, so it survives reordering and
   * adding declarations; renaming makes the key "missing" in old setups.
   * Optional labels name allowed values for setup tools, e.g.
   * `setup.fromBundle("team", { values: { red: 0, blue: 1 } })`.
   */
  function fromBundle<T extends number | boolean = never>(
    name: string, options?: { readonly values: Readonly<Record<string, T>> },
  ): SetupValue<T>;
  namespace random {
    /** Draw a u32 at setup time with inclusive bounds. */
    function u32(min: number, max: number): SetupValue<number>;
  }
}

export interface Predicate { readonly [conditionBrand]: true }
/** Conjunction of one or more declarative predicates. All must hold. */
export declare function all(...dependencies: readonly Predicate[]): Predicate;
/**
 * Holds when the run had been running at least `ms` of game time when the event was created.
 * The event records its device's game time once (one payload word, after its recorded inputs);
 * replay and reconciliation read that record, never a live clock, so the result never changes.
 * A pause the creating device had not heard of still counts. `ms` is a build-time constant;
 * `seconds(n)` and `minutes(n)` spell it in larger units.
 */
export declare function elapsed(ms: number): Predicate;
/**
 * Holds when this event's scheduled game time has come: an earlier event of the same owner scheduled it with
 * `schedule(event, delay)`, and this event's recorded game time is at or after the time it was scheduled for.
 * The owner's device submits the event itself once its game time gets there; no device adapter is involved, so a
 * scheduled event records no inputs. Its action first consumes the pending time, then runs.
 */
export declare function due(): Predicate;
/** `n` seconds in milliseconds, for timer arguments. `n` must be a literal. */
export declare function seconds(n: number): number;
/** `n` minutes in milliseconds, for timer arguments. `n` must be a literal. */
export declare function minutes(n: number): number;
export interface ReadableField<T> { readonly [fieldBrand]: T }
/** The declared scope of a state field, which says who can read it through `observe`. */
export interface Scoped<S extends FieldScope> { readonly [fieldScopeBrand]: S }
export type U32PredicateOperand = number | ReadableU32Field | Captured<number>;
export type U32Operand = U32PredicateOperand;
export interface ReadableU32Field extends ReadableField<number> {
  atLeast(value: U32PredicateOperand): Predicate;
  /**
   * An upper bound, only on fields with one writer: a device class's own fields in its events and reactions, and the
   * root class's fields in its events and request rules; in games with a partial or a full root.
   */
  atMost(value: U32PredicateOperand): Predicate;
}
export interface U32Field<S extends FieldScope = FieldScope> extends ReadableU32Field, Scoped<S> {
  set(value: U32Operand): Action;
  add(value: U32Operand): Action;
  subtract(value: U32Operand): Action;
  subtractClamped(value: U32Operand): Action;
}
export interface FlagField<S extends FieldScope = FieldScope> extends ReadableField<boolean>, Scoped<S> {
  raise(): StableAction;
}
export interface GCounterField<S extends FieldScope = FieldScope> extends ReadableField<number>, Scoped<S> {
  add(amount: number): StableAction;
  /** In a game with a partial root, also inside a guarded event: `amount` may be a local field or a capture. */
  add(amount: U32Operand): Action;
}
/**
 * A threshold on an LVar, directly in a guard of a game with a partial root: it holds once the joined value reaches `value` and then
 * stays true, so the event records no word for it. Root request rules may test it too.
 */
export interface LvarThreshold {
  atLeast(value: U32PredicateOperand): Predicate;
}
export interface EnvironmentFlagField extends FlagField<"environment">, LvarThreshold {}
export interface EnvironmentGCounterField extends GCounterField<"environment">, LvarThreshold {}
/** An LVar joined by maximum (games with a partial root). */
export interface MaxField extends ReadableField<number>, Scoped<"environment">, LvarThreshold {
  max(value: U32Operand): Action;
}
/** A counter per value of a setup key (games with a partial root), such as points per team. */
export interface KeyedCounterField extends ReadableField<number>, Scoped<"environment"> {
  /**
   * Add `amount` to `slot`'s counter. On devices `slot` is a literal or an info field initialised from the counter's
   * setup key; in root rules it may also be request data.
   */
  add(slot: U32Operand, amount: U32Operand): Action;
  /** One slot's counter, for a threshold. `slot` as for `add`. */
  at(slot: U32Operand): LvarThreshold;
}
declare const codecBrand: unique symbol;
declare const scopeBrand: unique symbol;
export interface Codec<T> { readonly [codecBrand]: T }
export type DeviceScope = "local" | "neighborhood" | "global";
export type FieldScope = DeviceScope | "environment";
export interface MaxCodec extends Codec<number> {
  readonly [scopeBrand]: "environment";
  readonly kind: "max";
}
export interface KeyedCounterCodec extends Codec<number> {
  readonly [scopeBrand]: "environment";
  readonly kind: "keyed";
}
export interface NumberCodec<S extends DeviceScope = DeviceScope> extends Codec<number> {
  readonly [scopeBrand]: S;
  readonly kind: "number";
}
export interface FlagCodec<S extends FieldScope = FieldScope> extends Codec<boolean> {
  readonly [scopeBrand]: S;
  readonly kind: "flag";
}
export interface GCounterCodec<S extends FieldScope = FieldScope> extends Codec<number> {
  readonly [scopeBrand]: S;
  readonly kind: "counter";
}
export type CodecMap = Readonly<Record<string, Codec<unknown>>>;
export type TypeOf<C extends Codec<unknown>> = C extends Codec<infer T> ? T : never;
export interface ObjectCodec<S extends CodecMap> extends Codec<{
  readonly [K in keyof S]: TypeOf<S[K]>;
}> { readonly properties: S }
export type StateHandles<S extends CodecMap> = {
  readonly [K in keyof S]: S[K] extends MaxCodec ? MaxField
    : S[K] extends KeyedCounterCodec ? KeyedCounterField
    : S[K] extends FlagCodec<"environment"> ? EnvironmentFlagField
    : S[K] extends GCounterCodec<"environment"> ? EnvironmentGCounterField
    : S[K] extends FlagCodec<infer Sc> ? FlagField<Sc>
    : S[K] extends GCounterCodec<infer Sc> ? GCounterField<Sc>
    : S[K] extends NumberCodec<infer Sc> ? U32Field<Sc> : U32Field;
};
export type InfoHandles<I extends CodecMap> = {
  readonly [K in keyof I]: I[K] extends FlagCodec ? ReadableField<boolean> : ReadableU32Field;
};
export interface NumberRange {
  readonly min: number;
  readonly max: number;
}
export type Initializer<T> = T | SetupValue<T>;

/** Per-device fields visible to the owning device. */
export declare namespace local {
  function number(range: NumberRange, initial: Initializer<number>): NumberCodec<"local">;
  function number(initial?: Initializer<number>): NumberCodec<"local">;
  function Flag(initial?: Initializer<boolean>): FlagCodec<"local">;
  function GCounter(initial?: Initializer<number>): GCounterCodec<"local">;
}
/** Per-device fields visible within the device's neighborhood. */
export declare namespace neighborhood {
  function number(range: NumberRange, initial: Initializer<number>): NumberCodec<"neighborhood">;
  function number(initial?: Initializer<number>): NumberCodec<"neighborhood">;
  function Flag(initial?: Initializer<boolean>): FlagCodec<"neighborhood">;
  function GCounter(initial?: Initializer<number>): GCounterCodec<"neighborhood">;
}
/** Per-device fields visible throughout the game. Games with a full root only (games with a partial root refuse them). */
export declare namespace global {
  function number(range: NumberRange, initial: Initializer<number>): NumberCodec<"global">;
  function number(initial?: Initializer<number>): NumberCodec<"global">;
  function Flag(initial?: Initializer<boolean>): FlagCodec<"global">;
  function GCounter(initial?: Initializer<number>): GCounterCodec<"global">;
}
/**
 * Shared monotonic fields declared on the singleton root and contributed to by every class: in a game with a partial root, the
 * LVars (order-independent merges).
 */
export declare namespace environment {
  function Flag(initial?: Initializer<boolean>): FlagCodec<"environment">;
  function GCounter(initial?: Initializer<number>): GCounterCodec<"environment">;
  /** The largest value contributed with `.max(v)` (games with a partial root). */
  function Max(range: NumberRange, initial?: Initializer<number>): MaxCodec;
  /**
   * One counter per value of setup key `key` (games with a partial root); the key's range gives the slots, at most 16. `options`
   * labels the values as in `setup.fromBundle`.
   */
  function KeyedCounter(key: string, options?: { readonly values: Readonly<Record<string, number>> }): KeyedCounterCodec;
}
export declare function object<const S extends CodecMap>(properties: S): ObjectCodec<S>;
export interface DeviceClassSchema<I extends CodecMap, S extends CodecMap> {
  readonly info?: ObjectCodec<I>;
  readonly state: ObjectCodec<S>;
}
/**
 * Without `root` the build derives it: partial when every construct is allowed in a game with a partial root, else full (it says which,
 * GAME1010). `"partial"` asserts it, refusing each construct a game with a partial root cannot have (GAME1011); `"full"` forces Bayou.
 */
export type RootRequirement = "partial" | "full";
/**
 * What becomes of events a device created while the run was paused, before it heard of the pause. Only for a pausable
 * game, which must say so: `discard`, the commitment authority skips them, judged by the root's timeline.
 */
export type PausedEvents = "discard";
/** Game-wide package policy. A singleton class is independent of the root's device type. */
/**
 * Device adapter entry files by class name, then device type, relative to this file:
 * `{ player: { "esp32-badge": "./badge.ts" } }`. One package holds every pair.
 */
export type AdapterPaths = Readonly<Record<string, Readonly<Record<string, string>>>>;
/**
 * `allowPause` (default false): whether the root may pause a run of this game. A pausable game must also declare
 * `pausedEvents: "discard"` and cannot have stable (Flag, GCounter) events.
 */
export declare function definePackage<const C extends readonly unknown[]>(definition: {
  readonly root?: RootRequirement;
  readonly allowPause?: boolean;
  readonly pausedEvents?: PausedEvents;
  readonly classes: C;
  readonly adapters?: AdapterPaths;
}): {
  readonly root?: RootRequirement; readonly allowPause?: boolean; readonly pausedEvents?: PausedEvents;
  readonly classes: C; readonly adapters?: AdapterPaths;
};

// Device adapter authoring. Device adapters run on the device, outside replay: they turn
// hardware events into event payloads and render the class's own fields.
/** Event payload words: the event code followed by its recorded inputs. */
export type AdapterInput = readonly number[];
/** This class's events by name; arguments are recorded inputs in capture-name order. */
export interface AdapterEvents {
  readonly [event: string]: (...inputs: number[]) => AdapterInput;
}
export interface AdapterValue<T> {
  get(): T;
}
export type AdapterInfo<C> = C extends { readonly info: infer H } ? {
  readonly [K in keyof H]: AdapterValue<H[K] extends ReadableField<infer T> ? T : never>;
} : never;
/** Numeric state only: monotonic Flags and GCounters live in the replica's ledger. */
export type AdapterState<C> = C extends { readonly state: infer H } ? {
  readonly [K in keyof H as H[K] extends U32Field ? K : never]: AdapterValue<number>;
} : never;
export interface AdapterGame<C> {
  readonly events: AdapterEvents;
  readonly info: AdapterInfo<C>;
  readonly state: AdapterState<C>;
  /**
   * Game time in ms: how long the run has been running, by the timeline this device knows.
   * Read-only and not replicated; rules see only the game time their event recorded.
   */
  readonly time: AdapterValue<number>;
}
/**
 * UI state that is not part of the game (cursors, menus, animation phases) belongs in
 * ordinary variables of the device adapter module: they persist for the session on this device
 * and are never replicated or replayed.
 */
export interface Adapter {
  /**
   * Return an event payload, or undefined to ignore the hardware event. `now` is the
   * device's local clock in ms, a hardware value that differs between devices. For a guest
   * class, the device adapter runs on the host during a visit and `host` is the host's owner id.
   */
  input(event: string, now: number, host?: number): AdapterInput | undefined;
  /** Presentation only; `paused` is the run's pause status and `now` the device's local clock in ms. */
  render(paused: boolean, now: number): string;
}
/**
 * Register this class's device adapter, e.g. `defineAdapter<typeof player>(game => ({ ... }))`.
 * Import the class with `import type`; device adapters cannot run game declarations.
 * Device adapters are synchronous: async functions, generators, Promise and import() are rejected.
 */
export declare function defineAdapter<C>(factory: (game: AdapterGame<C>) => Adapter): void;
/**
 * A guest class runs on guests, devices without a radio; cards (MIFARE Ultralight / NTAG) are the one
 * kind so far. A host of a host class runs it during a visit, against the state the card carries. Its
 * events reach the root as reports in the host's history.
 */
export interface GuestOptions {
  /** Names of the classes whose hosts may run this class. */
  readonly hosts: readonly string[];
  /**
   * Events kept only in the card's state slots. Every other event also stays in the card's ring until
   * the root confirms its report, so a report lost with a host is sent again by the next host.
   * Events contributing to monotonic fields always use the ring.
   */
  readonly stateOnly?: readonly string[];
}
export interface DeviceClassOptions {
  readonly singleton?: boolean;
  readonly guest?: GuestOptions;
}
/** A notification's data: named event inputs (`event.u32`, `event.list`), limited only by the radio frame. */
export type NotificationDataMap = Readonly<Record<string, EventSpec<unknown>>>;
/** One argument per datum: an operand, or for a list an array of operands or a captured list of its length. */
export type DataArgument<T> = T extends readonly number[] ? readonly U32Operand[] | CapturedList<number> : U32Operand;
export interface NotificationOptions {
  /** Ask the verifier to prove that the root emits this notification at most once in a run. */
  readonly once?: boolean;
}
export interface NotificationHandle { readonly [notificationBrand]: true }
/** A notification type of the root class; every device receives every notification, in the root's order. */
export interface Notification<D extends NotificationDataMap> extends NotificationHandle {
  /** The data as captures, for reactions (`on`). */
  readonly data: Captures<D>;
  /** Emit it from a root class event or request rule, at most one per event or rule. */
  notify(args: { readonly [K in keyof D]: D[K] extends EventSpec<infer T> ? DataArgument<T> : never }): Action;
}
/** The arguments of a request: one per capture name, as for notification data. */
export type RequestArgs<C> = {
  readonly [K in keyof C as K extends string ? K : never]: C[K] extends CapturedList<number> ? DataArgument<number[]> : U32Operand;
};
/** A request type of the root class: a device's action sends it; it has no reply. */
export interface Request<C extends CaptureBinding> {
  readonly [requestBrand]: true;
  send(args: RequestArgs<C>): Action;
}
export declare class DeviceClass<S extends CodecMap, I extends CodecMap = Record<never, never>> {
  readonly info: InfoHandles<I>;
  readonly state: StateHandles<S>;
  constructor(name: string, schema: DeviceClassSchema<I, S>, options?: DeviceClassOptions);
  /** @deprecated Pass a schema with a state property. */
  constructor(name: string, codec: ObjectCodec<S>);
  /**
   * A stable event (one Flag raise or GCounter add of a literal), or, in a game with a partial root, any unguarded event. Games with a partial root
   * take no merge argument (a refused input is refused at once); games with a full root keep it. The root class's events are
   * its organizer inputs: they run on the root against its own state, take no merge in either kind of game, may read
   * LVar thresholds, contribute to LVars and emit at most one notification.
   */
  registerEvent(event: string, action: Action): void;
  registerEvent(event: string, dependency: Predicate, action: Action): void;
  registerEvent(event: string, captures: CaptureBinding, action: Action): void;
  registerEvent(event: string, captures: CaptureBinding, dependency: Predicate, action: Action): void;
  registerEvent(event: string, dependency: Predicate, action: Action, merge: Action): void;
  registerEvent(event: string, captures: CaptureBinding, dependency: Predicate, action: Action, merge: Action): void;
  /**
   * Declare a notification type on the singleton, which makes it the root class: its `local` fields are the root's
   * state, changed only by its own events and its request rules. Data are event inputs.
   */
  notification<const D extends NotificationDataMap>(name: string, data: D, options?: NotificationOptions): Notification<D>;
  /**
   * Declare a request type on the singleton (the root class) and the rule the root runs for each request, in arrival
   * order. The rule reads root state, the request data and LVar thresholds; its action updates root state,
   * contributes to LVars and emits at most one notification. A request has no reply.
   */
  request<C extends CaptureBinding>(name: string, captures: C, action: Action): Request<C>;
  request<C extends CaptureBinding>(name: string, captures: C, dependency: Predicate, action: Action): Request<C>;
  /**
   * React to a notification on a device class, at most once per notification. The guard tests only this class's fields
   * and `notification.data` (no LVars, no timers); the action may update this class's state, contribute to LVars and
   * send requests, and schedule this class's events from the game time the device records with the notice.
   */
  on(notification: NotificationHandle, action: Action): void;
  on(notification: NotificationHandle, dependency: Predicate, action: Action): void;
  /**
   * Schedule this class's event `event` (whose guard uses `due()`) at this event's recorded game time plus
   * `delay` ms. One time is pending per scheduled event: scheduling again replaces it. An event may schedule
   * itself, which makes a periodic flow. `delay` is a build-time constant of at least one second.
   */
  schedule(event: string, delay: number): Action;
  /** Drop the pending time of a scheduled event, if any. */
  cancel(event: string): Action;
}
