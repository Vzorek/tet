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
  readonly [K in keyof M]: M[K] extends CaptureSpec<readonly (infer T)[]>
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
 * The event records its board's game time once (one payload word, after its recorded inputs);
 * replay and reconciliation read that record, never a live clock, so the result never changes.
 * A pause the creating board had not heard of still counts. `ms` is a build-time constant;
 * `seconds(n)` and `minutes(n)` spell it in larger units.
 */
export declare function elapsed(ms: number): Predicate;
/**
 * Holds when this event's scheduled game time has come: an earlier event of the same owner scheduled it with
 * `schedule(event, delay)`, and this event's recorded game time is at or after the time it was scheduled for.
 * The owner's board submits the event itself once its game time gets there; no adapter is involved, so a
 * scheduled event records no inputs. Its action first consumes the pending time, then runs.
 */
export declare function due(): Predicate;
/** `n` seconds in milliseconds, for timer arguments. `n` must be a literal. */
export declare function seconds(n: number): number;
/** `n` minutes in milliseconds, for timer arguments. `n` must be a literal. */
export declare function minutes(n: number): number;
export interface ReadableField<T> { readonly [fieldBrand]: T }
export type U32PredicateOperand = number | ReadableU32Field | Captured<number>;
export type U32Operand = U32PredicateOperand;
export interface ReadableU32Field extends ReadableField<number> {
  atLeast(value: U32PredicateOperand): Predicate;
}
export interface U32Field extends ReadableU32Field {
  set(value: U32Operand): Action;
  add(value: U32Operand): Action;
  subtract(value: U32Operand): Action;
  subtractClamped(value: U32Operand): Action;
}
export interface FlagField extends ReadableField<boolean> {
  raise(): StableAction;
}
export interface GCounterField extends ReadableField<number> {
  add(amount: number): StableAction;
}
declare const codecBrand: unique symbol;
declare const scopeBrand: unique symbol;
export interface Codec<T> { readonly [codecBrand]: T }
export type DeviceScope = "local" | "neighborhood" | "global";
export type FieldScope = DeviceScope | "environment";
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
  readonly [K in keyof S]: S[K] extends FlagCodec ? FlagField : S[K] extends GCounterCodec ? GCounterField : U32Field;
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
/** Per-device fields visible throughout the game. */
export declare namespace global {
  function number(range: NumberRange, initial: Initializer<number>): NumberCodec<"global">;
  function number(initial?: Initializer<number>): NumberCodec<"global">;
  function Flag(initial?: Initializer<boolean>): FlagCodec<"global">;
  function GCounter(initial?: Initializer<number>): GCounterCodec<"global">;
}
/** Shared monotonic fields declared on the singleton root. */
export declare namespace environment {
  function Flag(initial?: Initializer<boolean>): FlagCodec<"environment">;
  function GCounter(initial?: Initializer<number>): GCounterCodec<"environment">;
}
export declare function object<const S extends CodecMap>(properties: S): ObjectCodec<S>;
export interface DeviceClassSchema<I extends CodecMap, S extends CodecMap> {
  readonly info?: ObjectCodec<I>;
  readonly state: ObjectCodec<S>;
}
export type RootRequirement = "mini" | "full";
/**
 * What becomes of events a board created while the run was paused, before it heard of the pause. Only for a pausable
 * game, which must say so: `discard`, the commitment authority skips them, judged by the root's timeline.
 */
export type PausedEvents = "discard";
/** Game-wide package policy. A singleton class is independent of root hardware. */
/**
 * Adapter entry files by class name, then hardware type, relative to this file:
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

// Adapter authoring. Adapters run on the device, outside replay: they turn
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
   * Game time in ms: how long the run has been running, by the timeline this board knows.
   * Read-only and not replicated; rules see only the game time their event recorded.
   */
  readonly time: AdapterValue<number>;
}
/**
 * UI state that is not part of the game (cursors, menus, animation phases) belongs in
 * ordinary variables of the adapter module: they persist for the session on this board
 * and are never replicated or replayed.
 */
export interface Adapter {
  /**
   * Return an event payload, or undefined to ignore the hardware event. `now` is the
   * board's local clock in ms, a hardware value that differs between boards. For a proxied
   * class, the adapter runs on the reader during a tap and `host` is the reader's owner id.
   */
  input(event: string, now: number, host?: number): AdapterInput | undefined;
  /** Presentation only; `paused` is the run's pause status and `now` the board's local clock in ms. */
  render(paused: boolean, now: number): string;
}
/**
 * Register this class's adapter, e.g. `defineAdapter<typeof player>(game => ({ ... }))`.
 * Import the class with `import type`; adapters cannot run game declarations.
 * Adapters are synchronous: async functions, generators, Promise and import() are rejected.
 */
export declare function defineAdapter<C>(factory: (game: AdapterGame<C>) => Adapter): void;
/**
 * A proxied class runs on cards (MIFARE Ultralight / NTAG): a reader of a host class runs it during a
 * tap, against the state the card carries. Its events reach the root as reports in the reader's history.
 */
export interface ProxiedOptions {
  /** Names of the classes whose readers may run this class. */
  readonly hosts: readonly string[];
  /**
   * Events kept only in the card's state slots. Every other event also stays in the card's ring until
   * the root confirms its report, so a report lost with a reader is sent again by the next reader.
   * Events contributing to monotonic fields always use the ring.
   */
  readonly stateOnly?: readonly string[];
}
export interface DeviceClassOptions {
  readonly singleton?: boolean;
  readonly proxied?: ProxiedOptions;
}
export declare class DeviceClass<S extends CodecMap, I extends CodecMap = Record<never, never>> {
  readonly info: InfoHandles<I>;
  readonly state: StateHandles<S>;
  constructor(name: string, schema: DeviceClassSchema<I, S>, options?: DeviceClassOptions);
  /** @deprecated Pass a schema with a state property. */
  constructor(name: string, codec: ObjectCodec<S>);
  registerEvent(event: string, action: StableAction): void;
  registerEvent(event: string, dependency: Predicate, action: Action, merge: Action): void;
  registerEvent(event: string, captures: CaptureBinding, dependency: Predicate, action: Action, merge: Action): void;
  /**
   * Schedule this class's event `event` (whose guard uses `due()`) at this event's recorded game time plus
   * `delay` ms. One time is pending per scheduled event: scheduling again replaces it. An event may schedule
   * itself, which makes a periodic flow. `delay` is a build-time constant of at least one second.
   */
  schedule(event: string, delay: number): Action;
  /** Drop the pending time of a scheduled event, if any. */
  cancel(event: string): Action;
}
