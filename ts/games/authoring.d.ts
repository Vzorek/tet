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
declare const captureMapBrand: unique symbol;
declare const fieldBrand: unique symbol;
declare const conditionBrand: unique symbol;
declare const setupValueBrand: unique symbol;
declare const observedBrand: unique symbol;
declare const neighborhoodReadBrand: unique symbol;
declare const globalReadBrand: unique symbol;
declare const neighborBrand: unique symbol;
declare const fieldScopeBrand: unique symbol;
declare const timelineEventBrand: unique symbol;
declare const requestBrand: unique symbol;
declare const deviceIdBrand: unique symbol;

export interface Action { readonly [actionBrand]: true }
export interface StableAction extends Action { readonly [stableActionBrand]: true }
/** What a `sequence` takes: DSL actions only, never a JS callback. */
export type ActionTree = Action | readonly ActionTree[];
export type StableActionTree = StableAction | readonly StableActionTree[];
declare const runBrand: unique symbol;
declare const branchBrand: unique symbol;
/** A JS callback `C`, as a handler or a guard takes it: only `run` makes one. It is no action: no `sequence` takes one. */
export interface Run<C> { readonly [runBrand]: C }
/**
 * Marks `callback` as a JS callback (tet/docs/callback-handlers.md), which runs on every device that applies the event;
 * any other function in a game runs once, in the build. Its one argument holds the parts it names, typed by the handler
 * or guard it is written in: `player.registerEvent("pay", run(({ local }) => { local.gold -= 5; }))`. Nothing of the
 * definition (a class, a field, an encounter's `self` or neighbor) exists in it.
 */
export declare function run<C extends (...args: any[]) => unknown = LooseCallback>(callback: NoInfer<C>): Run<C>;
/** An action that branches, whose arms' callbacks are `C`s; only the type knows. */
interface Branch<C> extends Action { readonly [branchBrand]?: C }
/**
 * What a handler runs: a JS callback in `run`, an action (an array is a sequence), or `guards` or `match`, whose arms may
 * be callbacks too.
 */
export type Handler<C = LooseCallback> = Run<C> | Branch<C> | ActionTree;
/**
 * Actions applied in order, as one atomic event: every operand reads the state before the event, never an earlier
 * step's write, so `sequence(x.add(1), y.set(x))` sets `y` to `x`'s old value. Writes to one field compose in order
 * (`x.add(1), x.add(2)` adds 3), and the event applies whole or not at all.
 */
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
export type Captures<M extends EventCaptureMap> = CaptureBinding & { readonly [captureMapBrand]?: M } & {
  readonly [K in keyof M]: M[K] extends NeighborhoodRead | GlobalRead
    ? NeighborhoodValue
    : M[K] extends RecordedRead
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
  /** A device id supplied when the event is submitted, such as a card adapter's `host`. */
  function device(): EventSpec<DeviceId>;
  /** A fixed-length list supplied when the event is submitted. */
  function list(length: number, element: EventSpec<number>): EventSpec<readonly number[]>;
  /**
   * Bind recorded event inputs and optional deterministic random draws.
   * Recorded values follow capture-name order, list elements contiguous, each at the width its range implies; a
   * payload holds at most 96 B. Random draws record nothing.
   */
  function capture<const M extends EventCaptureMap>(values: M): Captures<M>;
}

/**
 * A value of other devices that a rule reads in a game with a partial root: bind it in `event.capture` like a recorded input. The
 * device that creates the event records what it knows when it creates it, after the device adapter's
 * inputs; replay reads that value, so the rule's result never changes afterwards. Verification treats it as any value
 * in the field's declared range.
 */
export interface RecordedRead extends EventSpec<number> { readonly [observedBrand]: true }
/** A recorded read of the neighbors in reach, whose age a rule may test. */
export interface NeighborhoodRead extends RecordedRead { readonly [neighborhoodReadBrand]: true }
/**
 * A recorded read of a singleton's global value, as this device last heard it published (games with a full root). Its
 * heard time is the owner's game time when it published the value. The root judges the event's global writes again at
 * commit with the committed value in its place (tet/docs/neighborhood-interactions.md#global-reads).
 */
export interface GlobalRead extends RecordedRead { readonly [globalReadBrand]: true }
/**
 * A neighborhood read, which may be old: besides its value, the game time at which this device heard it. For an
 * aggregate that is when the neighbor heard longest ago among those it covers was heard; with nobody in reach, the
 * event's own game time. The time is recorded with the event, one more u32, only when a rule tests it.
 */
export interface Stale {
  /**
   * Holds when the value was heard at most `ms` of game time before the event was made: its recorded game time less
   * the read's recorded time. `ms` is a build-time constant; `seconds(n)` and `minutes(n)` spell it in larger units.
   */
  heardWithin(ms: number): Predicate;
}
/** A recorded read: an operand, and testable with `atLeast` only (an upper bound on a growing value would not last). */
export interface ObservedValue extends Captured<number> {
  atLeast(value: U32PredicateOperand): Predicate;
}
/** A recorded neighborhood read (`observe.neighborhood.max|sum`, a bound neighbor's `state`). */
export interface NeighborhoodValue extends ObservedValue, Stale {}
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
    function max(field: ScopedField<"neighborhood">): NeighborhoodRead;
    /** The sum of the values, saturating at u32 (for a Flag: how many raised it); 0 when none is in reach. */
    function sum(field: ScopedField<"neighborhood">): NeighborhoodRead;
  }
  /**
   * A global field of a singleton class as this device last heard it published; the field's declared minimum, heard
   * at game time 0, if it heard none. Games with a full root only.
   */
  function global(field: ScopedField<"global">): GlobalRead;
}

/** How far a neighbor is, by signal strength: `touch` is within `near`, and `near` within `far` (anywhere in reach). */
export type Range = "touch" | "near" | "far";
/** A bound neighbor's advertised neighborhood fields, as recorded reads. */
export type NeighborState<C> = C extends { readonly state: infer H } ? {
  readonly [K in keyof H as H[K] extends Scoped<"neighborhood"> ? K : never]:
    H[K] extends DeviceField<any> ? Captured<DeviceId> : NeighborhoodValue;
} : never;
/**
 * One neighbor of class `C` in an event, a capture binding (`neighbor`). In an `onEnter` or `onLeave` event it is the
 * neighbor that entered or left (an `onLeave` reads only its `id`); in any other event the nearest that matches when
 * the event is made. The event records its owner id (0 when none matched) and each advertised value it reads; replay
 * reads them from the record.
 */
export interface Neighbor<C> extends CaptureBinding {
  readonly [neighborBrand]: C;
  /** Its advertised neighborhood fields; with none bound, each field's declared minimum. */
  readonly state: NeighborState<C>;
  /** Its device id, or none when none is bound. */
  readonly id: Captured<DeviceId>;
}
export interface NeighborOptions {
  /** At most this far; omitted, anywhere in reach. */
  readonly range?: Range;
  /**
   * Tests of its advertised values, `atLeast`, `atMost` and `is` of literals on the class's neighborhood fields, alone or in
   * `all`: written on the class itself, as `charger.state.open.atLeast(1)`.
   */
  readonly where?: Predicate;
}
/**
 * A neighbor binding (games with a partial root): a neighbor of class `cls`, at most `range` away, whose advertised
 * values pass `where`. Pass it where an event takes its captures. Among the matching neighbors an event binds the nearest
 * by distance, then the strongest signal, keeping the one it bound last while it is among the nearest. Binding a class
 * makes this class listen to it.
 */
export declare function neighbor<C extends DeviceClass<any, any>>(cls: C, options?: NeighborOptions): Neighbor<C>;
declare const reachBrand: unique symbol;
/** A class an encounter meets at most this far (`charger.near`), and whose advertised values pass its `where`. */
export interface Reach<C> {
  readonly [reachBrand]: C;
  /**
   * Narrowed to neighbors whose advertised values pass `test`: `atLeast` and `atMost` of literals on the class's
   * neighborhood fields, alone or in `all`, written on the class itself, as `charger.near.where(charger.state.open.atLeast(1))`.
   */
  where(test: Predicate): Reach<C>;
}
/** The neighbor an `onEnter` met, its callback's second parameter: its advertised fields and its id. */
export interface Met<C> {
  readonly state: NeighborState<C>;
  readonly id: Captured<DeviceId>;
}
/** The neighbor an `onLeave` saw leave: only its id. */
export interface Left {
  readonly id: Captured<DeviceId>;
}
declare const wildcardBrand: unique symbol;
/** The catch-all of `guards` and `match`: it always holds. */
export declare const any: { readonly [wildcardBrand]: true };
/**
 * Ordered guards: the first arm whose condition holds runs its
 * action, and no other; `any` always holds. An action, allowed wherever an action is.
 * Arms nest and sequence; an event's, a tick's and an encounter's arms
 * are events of their own (tet/docs/neighborhood-interactions.md#encounters).
 *
 * When none of its arms holds:
 * - as a step of a sequence with other steps (`[log, guards(...)]`), it does nothing and the other steps still run;
 * - as the whole action of an arm of an enclosing `guards` or `match`, that arm does not hold either, and the next is
 *   tried;
 * - as the whole action of the event or rule, nothing happens: it is refused (a guest's visit too). A responder's
 *   action refuses the offer; a merge, an `onSettled` and an `onFailed` do nothing.
 */
export declare function guards<C = LooseCallback>(
  ...arms: readonly (readonly [Guard | typeof any, Handler<NoInfer<C>>])[]): Branch<C>;
/**
 * A case-of on equality: the first arm whose value the subject (a number or device field of this class, an element of
 * its container, or a physical number) equals runs its action; `any` matches anything. `guards` whose conditions are `subject.is(value)`,
 * and the same when none holds.
 */
export declare function match<C = LooseCallback>(subject: ReadableU32Field | DeviceField | ElementValue,
  ...arms: readonly (readonly [U32Operand | DeviceIdOperand | typeof any, Handler<NoInfer<C>>])[]): Branch<C>;
/** Holds when the event bound a neighbor. An action that uses a binding's values or id needs it in its guard. */
export declare function present(binding: Neighbor<any>): Predicate;
/** Holds when the event bound no neighbor. */
export declare function absent(binding: Neighbor<any>): Predicate;

/** What happens to a transaction's legs when the two neighbors part midway: they may vanish, or exist on both sides. */
export type OnPart = "loss" | "doubling";
/** A transaction's data: named `event.u32` values, at most four, which travel with its offer. */
export type TransactionDataMap = Readonly<Record<string, EventSpec<number>>>;
export interface TransactionOptions<I, R, D extends TransactionDataMap> {
  /** The class whose event starts it, with `start`. */
  readonly initiator: I;
  /** The class of the neighbor it is started with, which runs `respond`. */
  readonly responder: R;
  /** Required: the only failure a transaction may end in when its two sides part midway. */
  readonly onPart: OnPart;
  /**
   * Game time in ms after which a side stops waiting for the other and settles its part by `onPart`; `seconds(1)`
   * through `minutes(60)`, by default `seconds(20)`.
   */
  readonly giveUpAfter?: number;
  /** Values the initiator gives when it starts it, which the responder's rule and the initiator's outcome rules read. */
  readonly data?: D;
}
declare const transactionBrand: unique symbol;
/**
 * An explicit exchange between two neighbors that changes both (games with a partial root;
 * tet/docs/neighborhood-interactions.md#transactions). It settles on both sides, or ends in its declared failure.
 */
export interface Transaction<I, R, D extends TransactionDataMap> {
  readonly [transactionBrand]: [I, R];
  /** The data, as captures, for `respond`, `onSettled` and `onFailed`. */
  readonly data: Captures<D>;
  /** The other side's device id, in `respond`, `onSettled` and `onFailed`. */
  readonly counterpart: Captured<DeviceId>;
  /**
   * A leg: `amount` units of a `local.number` field of one side to a `local.number` field of the other; `amount` is a
   * literal, or one of `data`, which the start gives. The giving side
   * must hold them when it commits its part, the receiving side must have room; otherwise it refuses. One to four legs.
   * Until it settles, the units stay in the giver's field, reserved: its own rules still read them, but `subtract` may
   * not spend them and `subtractClamped` stops above them; the initiator's room for what it receives is reserved too:
   * its own `add` may not fill it and `addClamped` stops below it.
   */
  move(from: U32Field<"local">, to: U32Field<"local">, amount: number | Captured<number>): void;
  /**
   * A leg that moves as much as fits, never refusing: at most `most`, one of `data`, and no more than the giver holds
   * above its minimum or the receiver has room for below its maximum, perhaps nothing. `most` then holds what moved,
   * for `respond`, `onSettled` and the records, so its declared minimum is 0. Only between a guest and its host: a
   * visit holds both sides' states. A transaction moves each field in one leg at most.
   */
  moveUpTo(from: U32Field<"local">, to: U32Field<"local">, most: Captured<number>): void;
  /**
   * The responder's rule: its guard reads the responder's own fields, its physical state and `data`; a false guard
   * refuses. Its action runs when it accepts, after the legs: it changes the responder's own state and may contribute
   * to LVars, but sends no request and schedules nothing.
   */
  respond(): void;
  respond(action: ActionTree): void;
  respond(dependency: Guard<ClassPredicate<R, CallbackInputs<D>>>, action?: Handler<ClassCallback<R, CallbackInputs<D>>>): void;
  /** The initiator's action when it learns that the transaction settled; it reads its own fields and `data`. */
  onSettled(action: Handler<OutcomeCallback<I, CallbackInputs<D>>>): void;
  /** The initiator's action when it learns that the transaction was refused, or it gave up. */
  onFailed(action: Handler<OutcomeCallback<I, CallbackInputs<D>>>): void;
  /**
   * Start it with the bound neighbor `binding` of the responder class, from an action of an initiator event whose guard
   * tests `present(binding)`. The initiator's giving legs, and room for what it receives, are reserved at once.
   */
  start(binding: Neighbor<R> | Met<R> | R, data?: { readonly [K in keyof D]: U32Operand }): Action;
}
/** Declare a transaction between an initiator class and a responder class, with its failure mode. */
export declare function transaction<I extends DeviceClass<any, any, any>, R extends DeviceClass<any, any, any>,
  const D extends TransactionDataMap = Record<never, never>>(name: string, options: TransactionOptions<I, R, D>): Transaction<I, R, D>;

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
  /**
   * Read an initializer from the identifier the device's setup row matched it by (tet/docs/distribution.md#setup): a
   * device's persistent name (tet/docs/device-linking.md), as the value of the label that is the name, e.g.
   * `setup.fromIdentifier("letter", { values: { A: 0, B: 1 } })` gives 1 to a device matched by name `B`; for a card,
   * the colour of the row that matched it (a colour row, which matches the colour on the card's persistent page), as
   * the number it is, which must be one of the labels' values. A card matched by a UID or marking-only row has no
   * colour, and its setup fails. `name` names the key, as in `fromBundle`.
   */
  function fromIdentifier(name: string, options: { readonly values: Readonly<Record<string, number>> }):
    SetupValue<number>;
  namespace random {
    /** Draw a u32 at setup time with inclusive bounds. */
    function u32(min: number, max: number): SetupValue<number>;
  }
}

export interface Predicate { readonly [conditionBrand]: true }
declare const callbackBrand: unique symbol;
/** A conjunction whose callbacks are `C`s; only the type knows. */
interface Conjunction<C> extends Predicate { readonly [callbackBrand]?: C }
/** A handler's guard: a predicate, or a JS callback `C` in `run`, alone or inside `all`. */
export type Guard<C extends (...args: any[]) => boolean = LooseCallbackPredicate> = Predicate | Conjunction<C> | Run<C>;
/** Conjunction of one or more predicates and JS callback guards, typed by the handler they are written in. All must hold. */
export declare function all<C extends (...args: any[]) => boolean = LooseCallbackPredicate>(
  ...dependencies: readonly (Predicate | Run<NoInfer<C>>)[]): Conjunction<C>;
/**
 * Holds when the run had been running at least `ms` of game time when the event was created.
 * The event records its device's game time once (a u32 after its recorded inputs);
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
  /** Equal to `value`; only on a number field, physical ones included, of the device class whose rule tests it, as `atMost`. */
  is(value: U32PredicateOperand): Predicate;
  /** Not equal to `value`; as `is`, but not of a physical field. */
  isNot(value: U32PredicateOperand): Predicate;
}
/**
 * A number field's writes. Played by `LocalPlay` and on the root (a partial root, the default mode of a full root, and
 * every root class), a result past the declared bounds clamps to them, local and global fields alike:
 * only a guard stops an event. Under remoteReconciliation
 * `"always"` a device class's result past them fails the action.
 */
export interface U32Field<S extends FieldScope = FieldScope> extends ReadableU32Field, Scoped<S> {
  set(value: U32Operand): Action;
  add(value: U32Operand): Action;
  subtract(value: U32Operand): Action;
  /**
   * Subtracts, but stops at the declared minimum (plus the units reserved for open transactions to give) instead of
   * failing the action.
   */
  subtractClamped(value: U32Operand): Action;
  /**
   * Adds, but stops at the declared maximum (less the room reserved for open transactions' units to come) instead of
   * failing the action.
   */
  addClamped(value: U32Operand): Action;
}
/**
 * A device's 6-byte id (tet/docs/state-layout.md#device-ids-as-values), or none. It is compared only for equality: no
 * arithmetic, no ordering, no use as an amount, a slot or any other number.
 */
export type DeviceId = number & { readonly [deviceIdBrand]: true };
/**
 * Where an id comes from: a neighbor binding's `.id`, a bound neighbor's device field, a transaction's `counterpart`, an
 * `event.device()` input (a card adapter's host), the device's own (`self.id`), or a device field of this class.
 */
export type DeviceIdOperand = Captured<DeviceId> | DeviceField;
/** A field holding a device id, or none (6 bytes). */
export interface DeviceField<S extends FieldScope = FieldScope> extends ReadableField<DeviceId>, Scoped<S> {
  set(id: DeviceIdOperand): Action;
  /** Holds none. */
  clear(): Action;
  is(id: DeviceIdOperand): Predicate;
  isNot(id: DeviceIdOperand): Predicate;
  /** Holds some id. */
  present(): Predicate;
  /** Holds none. */
  absent(): Predicate;
}
/**
 * A container element as a rule reads it, tested as a number or device field is: past the container's size the guard
 * is false and an action fails.
 */
type ElementOf<T> = T extends DeviceId ? Pick<DeviceField, "is" | "isNot"> & Captured<DeviceId> : ElementValue;
/** A number element: tested as a number field is, or as a member of a set of numbers below 32 given as bits. */
export interface ElementValue extends ReadableU32Field, Captured<number> {
  is(value: U32PredicateOperand): Predicate;
  isNot(value: U32PredicateOperand): Predicate;
  /** Holds when bit `value` of `mask` is 1, the element one of the numbers `mask` lists; never for an element of 32 or more. */
  inBits(mask: U32PredicateOperand): Predicate;
  /** Holds when bit `value` of `mask` is 0; always for an element of 32 or more. */
  notInBits(mask: U32PredicateOperand): Predicate;
}
type ElementOperand<T> = T extends DeviceId ? DeviceIdOperand : U32Operand;
/** Elements packed from index 0: the size counts them up to the first empty slot (tet/docs/state-layout.md#containers). */
export interface ContainerField<T> extends Scoped<"local"> {
  size(): ReadableU32Field & Captured<number>;
  /** Element `index`, a literal below the capacity. */
  at(index: number): ElementOf<T>;
  /** The newest element. */
  last(): ElementOf<T>;
  has(value: ElementOperand<T>): Predicate;
}
/** A ring or a stack: they differ only when full, where a ring drops its oldest element and a stack fails the action. */
export interface ListField<T> extends ContainerField<T> {
  append(value: ElementOperand<T>): Action;
  /** Drops the newest element; on an empty list the action fails. */
  pop(): Action;
  clear(): Action;
}
export interface ArrayField<T> extends ContainerField<T> {
  set(index: number, value: ElementOperand<T>): Action;
}
/** The device an event runs on. */
export declare const self: { readonly id: Captured<DeviceId> };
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
 * stays true, so the event records nothing for it. Root request rules may test it too.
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
export interface DeviceCodec<S extends DeviceScope = DeviceScope> extends Codec<DeviceId> {
  readonly [scopeBrand]: S;
  readonly kind: "device";
}
/** A container of local state (tet/docs/state-layout.md#containers) of elements of type `T`. */
export interface ContainerCodec<K extends "ring" | "stack" | "array", T> extends Codec<readonly T[]> {
  readonly [scopeBrand]: "local";
  readonly kind: K;
}
/**
 * A container element: a number in `min`..`max` (`min` 0 by default) stored in `bits` bits, at most 32, by default the
 * fewest that hold `max`. Its all-ones value marks an empty slot, so `max` stays below it. Or `local.device()`, a device
 * id of 48 bits.
 */
export interface ElementRange {
  readonly min?: number;
  readonly max?: number;
  readonly bits?: number;
}
export interface FlagCodec<S extends FieldScope = FieldScope> extends Codec<boolean> {
  readonly [scopeBrand]: S;
  readonly kind: "flag";
}
export interface GCounterCodec<S extends FieldScope = FieldScope> extends Codec<number> {
  readonly [scopeBrand]: S;
  readonly kind: "counter";
}
/** A field of every device's: an environment LVar. */
type SharedCodec = MaxCodec | KeyedCounterCodec | FlagCodec<"environment"> | GCounterCodec<"environment">;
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
    : S[K] extends DeviceCodec<infer Sc> ? DeviceField<Sc>
    : S[K] extends ContainerCodec<"ring" | "stack", infer T> ? ListField<T>
    : S[K] extends ContainerCodec<"array", infer T> ? ArrayField<T>
    : S[K] extends NumberCodec<infer Sc> ? U32Field<Sc> : U32Field;
};
/** The game-wide setup values that `defineGameInfo` declares, which every class reads as its own info. */
export interface GameInfo<I extends CodecMap> {
  readonly info: InfoHandles<I>;
}
/**
 * Declare the game-wide setup values (tet/docs/distribution.md#setup): one set per setup, which every class, device and
 * guest reads, e.g. `export const game = defineGameInfo(object({ duty: local.number({ min: 0, max: 15 },
 * setup.fromBundle("duty")) }))` and then `game.info.duty` in any class's rules. Each field is a local number or Flag,
 * a literal or `setup.fromBundle`, whose key the setup's game-wide values give, not a row; at most one per package.
 */
export declare function defineGameInfo<const I extends CodecMap>(info: ObjectCodec<I>): GameInfo<I>;
export type InfoHandles<I extends CodecMap> = {
  readonly [K in keyof I]: I[K] extends FlagCodec ? ReadableField<boolean> : ReadableU32Field;
};
/**
 * A part of a JS callback's state (tet/docs/callback-handlers.md): a plain object of values, copied in before the call;
 * what the callback changed is written back after it. Each value keeps its field's kind: a number clamps to its
 * declared bounds, a Flag only raises, a GCounter only grows (the difference is the class's contribution); one that
 * cannot be (lowering a Flag, writing info, a field the part lacks) stops the game with the hard error Logic.
 * Containers keep their methods. A callback must not keep anything between calls: every device runs it alike.
 */
export type StateValues<S extends CodecMap> = {
  -readonly [K in keyof S as S[K] extends ContainerCodec<any, any> ? never : K]:
    S[K] extends FlagCodec<any> ? boolean : S[K] extends DeviceCodec<any> ? DeviceId | 0 : number;
} & {
  readonly [K in keyof S as S[K] extends ContainerCodec<any, any> ? K : never]:
    S[K] extends ContainerCodec<"ring" | "stack", infer T> ? ListValues<T>
    : S[K] extends ContainerCodec<"array", infer T> ? ArrayValues<T> : never;
};
type InScope<S extends CodecMap, Sc extends DeviceScope> = {
  [K in keyof S as S[K] extends { readonly [scopeBrand]: Sc } ? K : never]: S[K] };
/**
 * The state a callback may name: the class's own fields by scope, and its info. It changes only what it names. The
 * singleton's environment fields are not here: the callback's `api` contributes to them.
 */
export type CallbackState<S extends CodecMap, I extends CodecMap = Record<never, never>> = {
  readonly local: StateValues<InScope<S, "local">>;
  readonly neighborhood: StateValues<InScope<S, "neighborhood">>;
  readonly global: StateValues<InScope<S, "global">>;
  readonly info: { readonly [K in keyof I]: I[K] extends FlagCodec ? boolean : number };
};
/** As `CallbackState`, for a guard, which changes nothing. */
export type CallbackReadState<S extends CodecMap, I extends CodecMap = Record<never, never>> = {
  readonly [P in keyof CallbackState<S, I>]: {
    readonly [K in keyof CallbackState<S, I>[P]]: CallbackState<S, I>[P][K] extends ContainerValues<infer T> ? ContainerValues<T>
      : CallbackState<S, I>[P][K] } };
export interface ContainerValues<T> {
  size(): number;
  /** Element `index`; past the size the event fails. */
  at(index: number): T;
  last(): T;
  has(value: T): boolean;
}
export interface ListValues<T> extends ContainerValues<T> {
  append(value: T): void;
  pop(): void;
  clear(): void;
}
export interface ArrayValues<T> extends ContainerValues<T> { set(index: number, value: T): void }
/** What a callback may name of an event whose handler is not known. */
export type CallbackEvent = { readonly inputs: { readonly [name: string]: any }; readonly neighbor: any; readonly physical: any };
/** The values of captures `M`: each a number or device id, a list an array of them. */
export type CaptureValues<M extends EventCaptureMap> = {
  readonly [K in keyof M]: M[K] extends NeighborhoodRead | GlobalRead | RecordedRead ? number
    : M[K] extends CaptureSpec<readonly (infer T)[]> ? readonly T[]
    : M[K] extends CaptureSpec<infer T> ? T : never;
};
/** What the event captured, or the data of a timeline event or transaction. */
export type CallbackInputs<M extends EventCaptureMap> = { readonly inputs: CaptureValues<M> };
/** The class's physical state, 0 or 1 for a Flag. */
export type CallbackReads<P extends CodecMap = any> = { readonly physical: { readonly [K in keyof P]: number } };
/** The bound neighbor, of class `C`: its id (0: none) and, not in `onLeave`, what it advertises. */
export type NeighborValues<C> = { readonly neighbor: { readonly id: DeviceId; readonly state: C extends DeviceClass<infer S, any, any> ? {
  readonly [K in keyof S as S[K] extends NumberCodec<"neighborhood"> | DeviceCodec<"neighborhood"> ? K : never]:
    S[K] extends DeviceCodec<any> ? DeviceId : number } : never } };
/** A neighbor that left: only its id. */
export type LeftNeighbor = { readonly neighbor: { readonly id: DeviceId } };
/** A callback of class `C` whose event holds `E`. */
type ClassCallback<C, E> = C extends DeviceClass<infer S, infer I, infer P> ? Callback<S, I, E & CallbackReads<P>> : never;
/** As `ClassCallback`, for a transaction's outcome, which reads no physical state. */
type OutcomeCallback<C, E> = C extends DeviceClass<infer S, infer I, any> ? Callback<S, I, E> : never;
type ClassPredicate<C, E> = C extends DeviceClass<infer S, infer I, infer P> ? CallbackPredicate<S, I, E & CallbackReads<P>> : never;
/**
 * What a callback may do beyond its class's state: the DSL's `send`, `push`, `start`, `schedule` and `cancel`, by
 * name and under their rules: what cannot be done where the callback runs stops the game (the hard error Logic).
 * A number is clamped to its declared range and rounded down.
 */
export interface CallbackApi {
  /** Sends request `request`; a device class's events and reactions, under a partial root. */
  send(request: string, data?: CallbackData): void;
  /** Pushes timeline event `event`; the root class's events and request rules, once an event. */
  push(event: string, data?: CallbackData): void;
  /** Starts `transaction` with the neighbor bound on this event, once an event. */
  start(transaction: string, data?: CallbackData): void;
  /** Schedules this class's `event` (guarded by `due()`) `delay` ms after this one, at least 1000. */
  schedule(event: string, delay: number): void;
  /** Cancels this class's scheduled `event`. */
  cancel(event: string): void;
  /** Raises the singleton's environment Flag `field`. A game with a partial root, or an event of one under `"never"`. */
  raise(field: string): void;
  /** Joins `value` to the singleton's environment Max `field`; a smaller one changes nothing. */
  max(field: string, value: number): void;
  /** Adds to the singleton's environment GCounter `field`, or to `slot` of its KeyedCounter `field`. */
  add(field: string, amount: number): void;
  add(field: string, slot: number, amount: number): void;
  /**
   * An environment field's joined value; only where the root runs the callback. On a device, capture
   * `observe.environment(field)` with the event, which records what it knew.
   */
  read(field: string, slot?: number): number;
  /** The device the callback runs for. */
  readonly self: DeviceId;
  /** The event's or reaction's recorded game time, in ms; request and transaction rules have none. */
  readonly time: number;
  /** The other side, in a transaction's rules. */
  readonly counterpart: DeviceId;
}
/** A message's or transaction's data, every name of its declaration: a number, or an array for a list. */
export type CallbackData = { readonly [name: string]: number | readonly number[] };
/**
 * A JS callback a handler runs instead of an action. It runs on every device that applies the event, so it must compute
 * the same there. Its one argument holds parts, and it names those it takes: `run(({ local, inputs }) => …)`.
 */
export type Callback<S extends CodecMap, I extends CodecMap = Record<never, never>, E = CallbackEvent> =
  (parts: CallbackState<S, I> & E & { readonly api: CallbackApi }) => void;
/** What a guard's `api` has: it reads only. */
export type CallbackReadApi = Pick<CallbackApi, "read" | "self" | "time" | "counterpart">;
/** A JS callback as a guard: it reads the state before the event and writes nothing. */
export type CallbackPredicate<S extends CodecMap, I extends CodecMap = Record<never, never>, E = CallbackEvent> =
  (parts: CallbackReadState<S, I> & E & { readonly api: CallbackReadApi }) => boolean;
/**
 * A callback where its class is not known (a guard inside `all`): its parts are untyped; declare it with
 * `CallbackOf<typeof cls>` to type it.
 */
export type LooseCallback = (parts: any) => void;
export type LooseCallbackPredicate = (parts: any) => boolean;
/**
 * A callback of class `C`, to declare one apart from its event: `const buy: CallbackOf<typeof player,
 * typeof order>`, with `order` its event's captures.
 */
export type CallbackOf<C, B = undefined> = ClassCallback<C, EventOf<B>>;
/**
 * What a callback may name of an event with binding `B`: `typeof` an `event.capture(...)`, a `neighbor(...)`, a
 * timeline event or a transaction; without one, no `inputs` or `neighbor`.
 */
export type EventOf<B> = [B] extends [undefined] ? unknown : B extends Neighbor<infer C> ? NeighborValues<C>
  : B extends TimelineEvent<infer D> ? CallbackInputs<D>
  : B extends Transaction<any, any, infer D> ? CallbackInputs<D> : B extends Captures<infer M> ? CallbackInputs<M> : CallbackEvent;
/** A callback guard of class `C`. */
export type CallbackPredicateOf<C, B = undefined> = ClassPredicate<C, EventOf<B>>;
/**
 * A number's declared range, which also gives its width in the class's state: a u8 up to 255, a u16 up to 65,535, else a
 * u32, as is a number declared without one (tet/docs/state-layout.md#widths). A class's state holds at most 256 B.
 */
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
  /** A device id, none at first. */
  function device(): DeviceCodec<"local">;
  /**
   * Up to `capacity` elements (1 to 255), empty at first; appending to a full ring drops its oldest element. Local
   * state of a class that runs ABI 2 only: not in invariants or corrections (tet/docs/state-layout.md#containers).
   */
  function ring(capacity: number, element: ElementRange): ContainerCodec<"ring", number>;
  function ring(capacity: number, element: DeviceCodec<"local">): ContainerCodec<"ring", DeviceId>;
  /** Up to `capacity` elements, empty at first; appending to a full stack fails the action. */
  function stack(capacity: number, element: ElementRange): ContainerCodec<"stack", number>;
  function stack(capacity: number, element: DeviceCodec<"local">): ContainerCodec<"stack", DeviceId>;
  /** Always `size` elements, each `fill` at first (the element's minimum by default); a device array's are none (0). */
  function array(size: number, element: ElementRange, fill?: number): ContainerCodec<"array", number>;
  function array(size: number, element: DeviceCodec<"local">): ContainerCodec<"array", DeviceId>;
}
/** Per-device fields visible within the device's neighborhood. */
export declare namespace neighborhood {
  function number(range: NumberRange, initial: Initializer<number>): NumberCodec<"neighborhood">;
  function number(initial?: Initializer<number>): NumberCodec<"neighborhood">;
  function Flag(initial?: Initializer<boolean>): FlagCodec<"neighborhood">;
  function GCounter(initial?: Initializer<number>): GCounterCodec<"neighborhood">;
  function device(): DeviceCodec<"neighborhood">;
}
/** Per-device fields visible throughout the game. Games with a full root only (games with a partial root refuse them). */
export declare namespace global {
  function number(range: NumberRange, initial: Initializer<number>): NumberCodec<"global">;
  function number(initial?: Initializer<number>): NumberCodec<"global">;
  function Flag(initial?: Initializer<boolean>): FlagCodec<"global">;
  function GCounter(initial?: Initializer<number>): GCounterCodec<"global">;
  function device(): DeviceCodec<"global">;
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
/**
 * The device's own hardware state that its events may read (games with a partial root): a button held down, a sensor's
 * reading. The device adapter's poll function (`definePoll`) reports it; the game never writes it. Each value an event
 * reads is recorded with the event, so its range sets the recorded value's width; a polled value outside it is clamped
 * to it.
 */
export declare namespace physical {
  function number(range: NumberRange): PhysicalCodec;
  function Flag(): PhysicalCodec;
}
declare const physicalBrand: unique symbol;
export interface PhysicalCodec extends Codec<number> { readonly [physicalBrand]: true }
/** A physical value as an event reads it: recorded when the event is made, so an upper bound is as good as a lower. */
export interface PhysicalField extends ReadableU32Field { readonly [physicalBrand]: true }
export type PhysicalHandles<P extends CodecMap> = { readonly [K in keyof P]: PhysicalField };
export declare function object<const S extends CodecMap>(properties: S): ObjectCodec<S>;
export interface DeviceClassSchema<I extends CodecMap, S extends CodecMap, P extends CodecMap = Record<never, never>> {
  readonly info?: ObjectCodec<I>;
  /** Physical state its events may read (games with a partial root); a guest class and the root class have none. */
  readonly physical?: ObjectCodec<P>;
  readonly state: ObjectCodec<S>;
}
/**
 * Without `root` the build derives it: partial when every construct is allowed in a game with a partial root, else full (it says which,
 * GAME1010). `"partial"` asserts it, refusing each construct a game with a partial root cannot have (GAME1011); `"full"` forces Bayou.
 */
export type RootRequirement = "partial" | "full";
/**
 * What becomes of events a device created while the run was paused, before it heard of the pause. Only for a pausable
 * game, which must say so: `discard`. Under remoteReconciliation `"always"` the commitment authority skips them, judged
 * by the root's timeline; in the default mode and under a partial root it changes nothing, since a device ignores
 * inputs once it hears of the pause and keeps what it made before (tet/docs/commitment-engine.md#on-the-device). It
 * goes with Bayou (commitment engine, stage 7).
 */
export type PausedEvents = "discard";
/**
 * Whether the root may reconcile local and neighborhood state in a game with a full root
 * (tet/docs/neighborhood-interactions.md#remote-reconciliation). `"never"`, the default: every field has one writer,
 * its own device, and an event applies once, on the device; the root judges nothing, an event takes no merge action, and
 * the root reaches devices only through timeline events and the organizer's corrections (tet/docs/commitment-engine.md).
 * `"always"`: the root
 * replays whole events in commit order, local writes included; a tick, onEnter or onLeave takes no merge action, and
 * a refused one does nothing. A game with a partial root has only `"never"`.
 */
export type RemoteReconciliation = "never" | "always";
/** Game-wide package policy. A singleton class is independent of the root's device type. */
/**
 * Device adapter entry files by class name, then device type, relative to this file:
 * `{ player: { "esp32-badge": "./badge.ts" } }`. One package holds every pair.
 */
export type AdapterPaths = Readonly<Record<string, Readonly<Record<string, string>>>>;
/** How often a class advertises itself and how long its listeners wait before taking it to have left, in ms. */
export interface NeighborhoodTiming {
  /** A neighbor class's advertisement period; at least `seconds(1)`. */
  readonly advertiseEvery?: number;
  /** How long a listener keeps a neighbor it no longer hears. */
  readonly leaveAfter?: number;
}
/** The timing of one interaction: `listener` reads or binds neighbors of class `neighbor`. */
export interface NeighborhoodPair extends NeighborhoodTiming {
  readonly listener: DeviceClass<any, any>;
  readonly neighbor: DeviceClass<any, any>;
}
/**
 * Signal strengths in dBm that separate a neighbor's distances on one device type, as its receiver measures them: at or
 * above `touch` it is at touch, at or above `near` near, anywhere else in reach far. `touch` must be above `near`.
 */
export interface DistanceThresholds {
  readonly touch: number;
  readonly near: number;
}
/**
 * Neighborhood timing and distances. The game-wide `advertiseEvery` and `leaveAfter` (default `seconds(5)` and
 * `seconds(20)`) apply to every interaction no pair names; a class advertises at the shortest period of the pairs it is
 * the neighbor in. `distance` gives thresholds per device type; a device type without them uses −50 and −70 dBm.
 */
export interface NeighborhoodOptions extends NeighborhoodTiming {
  readonly pairs?: readonly NeighborhoodPair[];
  readonly distance?: Readonly<Record<string, DistanceThresholds>>;
}
/**
 * RAM budgets of one device type's tables, in bytes: `neighborhoodBytes` (default 8192) for its neighbor table, a ring
 * that drops the neighbor heard longest ago, and `transactionBytes` (default 2048) for its transaction tables, which do
 * not answer a new initiator when full.
 */
export interface DeviceTypeBudget {
  readonly neighborhoodBytes?: number;
  readonly transactionBytes?: number;
}
// Game invariants (tet/docs/neighborhood-interactions.md#game-invariants): checked by a full root in the default mode
// over every device's state, as warnings to the organizer; never refusing anything. Under a partial root, or under
// remoteReconciliation "always", the build warns (GAME1017) and leaves them out.
declare const invariantCheckBrand: unique symbol;
declare const gameInvariantBrand: unique symbol;
/**
 * A class's state as an invariant reads it: every number and device id field (0 when none), as a number. Its setup
 * values (`info`) are read the same way, beside it.
 */
export type InvariantState<S extends CodecMap> = {
  readonly [K in keyof S as S[K] extends NumberCodec<any> | DeviceCodec<any> ? K : never]: number;
};
/** One device as a game-wide invariant reads it. */
export interface InvariantDevice {
  readonly id: DeviceId;
  readonly state: Readonly<Record<string, number>>;
}
/**
 * The whole game as a game-wide invariant reads it: by class name, every device of the run, the root's own class
 * included, each with its fields as the device shows them and its setup values (guest classes have none on the root).
 * A copy: read it, never change it.
 */
export type InvariantGame = Readonly<Record<string, readonly InvariantDevice[]>>;
/** A predefined game-wide check, for `invariant`. */
export interface InvariantCheck { readonly [invariantCheckBrand]: true }
/** A number over every device of a class, compared with a literal or another aggregate. */
export interface Aggregate {
  atMost(value: number | Aggregate): InvariantCheck;
  atLeast(value: number | Aggregate): InvariantCheck;
  equals(value: number | Aggregate): InvariantCheck;
}
/** A number or device id field of a resident class's state, or a number of its setup values, as an aggregate takes it. */
export type InvariantField = U32Field | DeviceField | ReadableU32Field;
/** The sum of the fields over every device of each field's class. */
export declare function total(...fields: readonly InvariantField[]): Aggregate;
/** The largest value of the field over every device of its class; 0 with none. */
export declare function highest(field: InvariantField): Aggregate;
/** The smallest value of the field over every device of its class; 0 with none. */
export declare function lowest(field: InvariantField): Aggregate;
/** How many devices of the class the run has; not of a guest class. */
export declare function count(cls: DeviceClass<any, any, any>): Aggregate;
/** Escrow: exactly one device of the field's class holds it (a value other than 0, a device id present). */
export declare function exactlyOne(field: InvariantField): InvariantCheck;
/** Escrow: the fields' total equals their total in the devices' initial states. */
export declare function conserved(...fields: readonly InvariantField[]): InvariantCheck;
/** A named game invariant, for `definePackage({ invariants })`. */
export interface GameInvariant { readonly [gameInvariantBrand]: true }
/**
 * A game-wide invariant: a predefined check, or a function of the whole game. The function may use only its
 * parameter, its own variables and the library mQuickJS provides; it is lowered to ES5 syntax and runs on the root.
 */
export declare function invariant(name: string, check: InvariantCheck | ((game: InvariantGame) => boolean)): GameInvariant;

/**
 * `allowPause` (default false): whether the root may pause a run of this game. A pausable game must also declare
 * `pausedEvents: "discard"` and cannot have stable (Flag, GCounter) events.
 */
export declare function definePackage<const C extends readonly unknown[]>(definition: {
  readonly root?: RootRequirement;
  readonly allowPause?: boolean;
  readonly pausedEvents?: PausedEvents;
  readonly remoteReconciliation?: RemoteReconciliation;
  readonly classes: C;
  readonly adapters?: AdapterPaths;
  readonly neighborhood?: NeighborhoodOptions;
  readonly deviceTypes?: Readonly<Record<string, DeviceTypeBudget>>;
  /** How many hours a run is expected to last, 1 to 255 (default 8); a full root checks its journal against it. */
  readonly expectedHours?: number;
  /** Game-wide invariants, each named once in the package. */
  readonly invariants?: readonly GameInvariant[];
}): {
  readonly root?: RootRequirement; readonly allowPause?: boolean; readonly pausedEvents?: PausedEvents;
  readonly remoteReconciliation?: RemoteReconciliation;
  readonly classes: C; readonly adapters?: AdapterPaths; readonly neighborhood?: NeighborhoodOptions;
  readonly deviceTypes?: Readonly<Record<string, DeviceTypeBudget>>; readonly expectedHours?: number;
  readonly invariants?: readonly GameInvariant[];
};

// Device adapter authoring. Device adapters run on the device, outside replay: they turn
// hardware events into event payloads and render the class's own fields.
/** An event payload: the event code followed by its recorded inputs. */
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
/**
 * Numeric state, device ids and containers, and the class's own monotonic Flags and GCounters: a Flag as a boolean, a
 * GCounter as its value as this device knows it.
 */
export type AdapterState<C> = C extends { readonly state: infer H } ? {
  readonly [K in keyof H as H[K] extends U32Field | DeviceField | ContainerField<any> | FlagField<any> | GCounterField<any>
    ? K : never]:
    H[K] extends ContainerField<any> ? AdapterContainer : H[K] extends FlagField<any> ? AdapterValue<boolean>
      : AdapterValue<number>;
} : never;
/** A container as a device adapter reads it, without allocating: `at` and `last` past its size are undefined. */
export interface AdapterContainer {
  size(): number;
  at(index: number): number | undefined;
  last(): number | undefined;
  has(value: number): boolean;
}
export interface AdapterGame<C> {
  readonly events: AdapterEvents;
  readonly info: AdapterInfo<C>;
  readonly state: AdapterState<C>;
  /**
   * Game time in ms: how long the run has been running, by the timeline this device knows.
   * Read-only and not replicated; rules see only the game time their event recorded.
   */
  readonly time: AdapterValue<number>;
  /**
   * The game's environment Flags and GCounters, by name, as this device knows them: a Flag 1 once raised, else 0. The
   * singleton class declares them, so the adapter of any other class names them here, untyped.
   */
  readonly environment: Readonly<Record<string, AdapterValue<number>>>;
  /**
   * The game time at which this class's scheduled event `event` is due, from the rules' own record of it, or undefined
   * while it is not scheduled (tet/docs/game-time.md#scheduled-events).
   */
  scheduled(event: string): AdapterValue<number | undefined>;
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
   * class, the device adapter runs on the host during a visit and `host` is the host's MAC as a device id.
   */
  input(event: string, now: number, host?: DeviceId): AdapterInput | undefined;
  /**
   * Presentation only; `paused` is the run's pause status, `now` the device's local clock in ms, and `reason` why it runs
   * now. On a host, `guestType` is the kind of guest on its reader (undefined while none is), `guestId` its card id (its
   * UID's six serial bytes, a 48-bit number) once the host has read the card, and `guestRefused` why the host refused it.
   * Game rules never see them.
   */
  render(paused: boolean, now: number, reason: RenderReason, guestType?: GuestType, guestId?: DeviceId,
    guestRefused?: GuestRefusal): string;
}
/**
 * Why the renderer runs: what it shows changed (`"changed"`), its period passed with nothing changed (`"periodic"`, once
 * a second), or a visit to this host finished and its guest may leave (`"guestDone"`, once per visit).
 */
export type RenderReason = "changed" | "periodic" | "guestDone";
/** A kind of guest on a host's reader; each new kind adds a member. */
export type GuestType = "card";
/**
 * Why a host refused the guest on its reader: the card checks of a visit (`CardStore::Status` in C++); `NotHosted`, a
 * card of a class this host does not run; or `NoEvent`, a visit that ran nothing, as no rule applied.
 */
export type GuestRefusal =
  | "Unsupported" | "Undersized" | "Locked" | "Unreadable" | "WrongLayout" | "WrongCard" | "NoState" | "Conflict"
  | "NotHosted" | "NoEvent";
/** The hardware's current readings, by the names its device type gives them; a name it lacks throws. */
export interface HardwareReadings {
  read(name: string): number;
}
/** A class's physical fields as a poll function returns them: a number, or for a Flag also a boolean. */
export type PhysicalValues<C> = C extends { readonly physical: infer H } ? {
  readonly [K in keyof H]: number | boolean;
} : never;
/**
 * Register this device type's poll function for the class, e.g.
 * `definePoll<typeof player>((now, hardware) => ({ trigger: hardware.read("button") }))`: it returns the class's
 * physical state from the hardware's readings. It gets no `game`: it sees the hardware, never device state, info or
 * game time, and it may share no mutable module variable with the device adapter's `input` and `render`. Call it at
 * the top level of the device adapter's module. The runtime calls it just before an event that reads physical state,
 * unless the hardware has not signalled a change since the last call; replay never calls it.
 */
export declare function definePoll<C>(poll: (now: number, hardware: HardwareReadings) => PhysicalValues<C>): void;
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
}
export interface DeviceClassOptions {
  readonly singleton?: boolean;
  readonly guest?: GuestOptions;
}
/**
 * A timeline event's data: named event inputs (`event.u32`, `event.list`). One timeline event must fit the run's timeline,
 * 1,363 bytes for the game's events (tet/docs/distribution.md#the-timeline).
 */
export type TimelineEventDataMap = Readonly<Record<string, EventSpec<unknown>>>;
/** One argument per datum: an operand, or for a list an array of operands or a captured list of its length. */
export type DataArgument<T> = T extends readonly number[] ? readonly U32Operand[] | CapturedList<number> : U32Operand;
export interface TimelineEventOptions {
  /** Ask the verifier to prove that the root emits this timeline event at most once in a run. */
  readonly once?: boolean;
}
export interface TimelineEventHandle { readonly [timelineEventBrand]: true }
/**
 * A timeline event type of the root class: the root pushes each into the run's timeline, so every device receives every
 * timeline event, in the root's order and in order with its pauses. The build reports how many fit and warns of a type
 * the root may push without a proven bound (GAME1015).
 */
export interface TimelineEvent<D extends TimelineEventDataMap> extends TimelineEventHandle {
  /** The data as captures, for reactions (`on`). */
  readonly data: Captures<D>;
  /** Emit it from a root class event or request rule, at most one per event or rule. */
  push(args: { readonly [K in keyof D]: D[K] extends EventSpec<infer T> ? DataArgument<T> : never }): Action;
}
/** The arguments of a request: one per capture name, as for timeline event data. */
export type RequestArgs<C> = {
  readonly [K in keyof C as K extends string ? K : never]: C[K] extends CapturedList<number> ? DataArgument<number[]> : U32Operand;
};
/** A request type of the root class: a device's action sends it; it has no reply. */
export interface Request<C extends CaptureBinding> {
  readonly [requestBrand]: true;
  send(args: RequestArgs<C>): Action;
}
/** A tick's options. */
export interface TickOptions {
  /**
   * The longest span of game time, in ms, that one merged run of the tick may cover: at least its period, at most the
   * longer of its period and `seconds(10)`, which is the default. Equal to the period, the tick never merges
   * (tet/docs/neighborhood-interactions.md#a-bound-on-merged-firings).
   */
  readonly maxMerge?: number;
}
export declare class DeviceClass<S extends CodecMap, I extends CodecMap = Record<never, never>,
  P extends CodecMap = Record<never, never>> {
  readonly info: InfoHandles<I>;
  readonly state: StateHandles<S>;
  readonly physical: PhysicalHandles<P>;
  /** This device's id, as `self.id` in an encounter's callback. */
  readonly id: Captured<DeviceId>;
  /** This class met at most this far, as an encounter's binding (`charger.near`); `where` narrows it further. */
  readonly touch: Reach<DeviceClass<S, I, P>>;
  readonly near: Reach<DeviceClass<S, I, P>>;
  readonly far: Reach<DeviceClass<S, I, P>>;
  constructor(name: string, schema: DeviceClassSchema<I, S, P>, options?: DeviceClassOptions);
  /** @deprecated Pass a schema with a state property. */
  constructor(name: string, codec: ObjectCodec<S>);
  /**
   * A stable event (one Flag raise or GCounter add of a literal), or, in a game with a partial root, any unguarded event. Games with a partial root
   * take no merge argument (a refused input is refused at once), nor do games with a full root under `"never"`; only
   * `"always"` keeps it. The root class's events are
   * its organizer inputs: they run on the root against its own state, take no merge in either kind of game, may read
   * LVar thresholds, contribute to LVars and emit at most one timeline event. An action that branches with `guards` or
   * `match` makes each arm an event of its own: the input runs the first arm that holds (under a full root's
   * "always", the first its history accepts), and is refused if none does.
   */
  registerEvent(event: string, action: Handler<Callback<S, I, CallbackReads<P>>>): void;
  registerEvent(event: string, dependency: Guard<CallbackPredicate<S, I, CallbackReads<P>>>,
    action: Handler<Callback<S, I, CallbackReads<P>>>): void;
  registerEvent(event: string, dependency: Guard<CallbackPredicate<S, I, CallbackReads<P>>>,
    action: Handler<Callback<S, I, CallbackReads<P>>>, merge: Handler<Callback<S, I, CallbackReads<P>>>): void;
  registerEvent<B extends CaptureBinding>(event: string, binding: B, action: Handler<Callback<S, I, EventOf<B> & CallbackReads<P>>>): void;
  registerEvent<B extends CaptureBinding>(event: string, binding: B, dependency: Guard<CallbackPredicate<S, I, EventOf<B> & CallbackReads<P>>>,
    action: Handler<Callback<S, I, EventOf<B> & CallbackReads<P>>>): void;
  registerEvent<B extends CaptureBinding>(event: string, binding: B, dependency: Guard<CallbackPredicate<S, I, EventOf<B> & CallbackReads<P>>>,
    action: Handler<Callback<S, I, EventOf<B> & CallbackReads<P>>>, merge: Handler<Callback<S, I, EventOf<B> & CallbackReads<P>>>): void;
  /**
   * Declare a timeline event type on the singleton, which makes it the root class: its `local` fields are the root's
   * state, changed only by its own events and its request rules. Data are event inputs.
   */
  timelineEvent<const D extends TimelineEventDataMap>(name: string, data: D, options?: TimelineEventOptions): TimelineEvent<D>;
  /**
   * Declare a request type on the singleton (the root class) and the rule the root runs for each request, in arrival
   * order. The rule reads root state, the request data and LVar thresholds; its action updates root state,
   * contributes to LVars and emits at most one timeline event. A request has no reply.
   */
  request<C extends CaptureBinding>(name: string, captures: C, action: Handler<Callback<S, I, EventOf<C>>>): Request<C>;
  request<C extends CaptureBinding>(name: string, captures: C, dependency: Guard<CallbackPredicate<S, I, EventOf<C>>>, action: Handler<Callback<S, I, EventOf<C>>>): Request<C>;
  /**
   * React to a timeline event on a device class, at most once per timeline event. The guard tests only this class's fields
   * and `timelineEvent.data` (no LVars, no timers); the action may update this class's state, contribute to LVars and
   * send requests, and schedule this class's events from the game time the device records with the timeline event.
   */
  on<D extends TimelineEventDataMap>(timelineEvent: TimelineEvent<D>, action: Handler<Callback<S, I, CallbackInputs<D> & CallbackReads<P>>>): void;
  on<D extends TimelineEventDataMap>(timelineEvent: TimelineEvent<D>, dependency: Guard<CallbackPredicate<S, I, CallbackInputs<D> & CallbackReads<P>>>,
    action: Handler<Callback<S, I, CallbackInputs<D> & CallbackReads<P>>>): void;
  /**
   * Schedule this class's event `event` (whose guard uses `due()`) at this event's recorded game time plus
   * `delay` ms. One time is pending per scheduled event: scheduling again replaces it. An event may schedule
   * itself, which makes a periodic flow. `delay` is a build-time constant of at least one second, or an info field
   * of this class (a setup value, such as a process's duration) declared with a `min` of at least one second.
   */
  schedule(event: string, delay: number | ReadableU32Field): Action;
  /**
   * `cls.onEnter(other, (self, other) => action)`: an event the runtime makes when a neighbor of class `other` enters
   * this device's neighborhood: is first heard, or heard again after leaving, and is within the binding's range with
   * values that pass its `where` (`other.near.where(test)`), or later comes within them. Its binding is that
   * neighbor. Like any event it is journaled with what it reads and refused while the run is paused; a neighbor still
   * there when the run resumes enters then. One per binding:
   * branch inside it with `guards` or `match`.
   *
   * The build calls the function once, after the rest of the definition, with recording handles, and what it returns is
   * the action; it declares nothing. No device runs it (a JS callback, which devices run, is `run(...)`, returned or
   * given in its place), so JavaScript cannot branch on a condition, a field or an id:
   * the build refuses an `if`, `?:`, `switch`, `!`, `&&` or comparison on one
   * (tet/docs/neighborhood-interactions.md#encounters). Its first parameter stands for this class, its second for the
   * neighbor (for a guest, its host), in this encounter only: `other.state.f` reads the neighbor's advertised field,
   * `other.id` is its id, `self.state.f` and `self.id` are this device's. An array of actions is a sequence.
   *
   * Each arm of its `guards` and `match` is an event of its own, numbered on the wire, so its record says which arm
   * ran; the build names it from its source, `enter(<class>, <start of the arm's conditions>…)`, for the build output
   * and diagnostics only (tet/docs/neighborhood-interactions.md#encounters). The runtime tries the arms in order and
   * runs the first whose conditions hold, applied or refused; when none holds, nothing happens (a guest's visit is
   * refused). The build warns of an arm that never runs.
   *
   * The class whose onEnter, onLeave or tick binds a class owns the pair; the other may not bind it back in them, but
   * may start a transaction from its own events. Of two devices of one class only the lower id runs it. Under
   * remoteReconciliation "always" it takes no merge action: as a tick's firing, a refused encounter does nothing.
   *
   * On a guest class it binds the host, and runs in every visit on the card's state, before the device adapter's
   * event: the card decides what the visit does, reading its own fields and its host's
   * neighborhood fields, and starts a transaction to change the host.
   */
  onEnter<C extends DeviceClass<any, any, any>>(other: C | Reach<C>,
    action: Run<Callback<S, I, NeighborValues<C> & CallbackReads<P>>> |
      ((self: DeviceClass<S, I, P>, other: Met<C>) => Handler<Callback<S, I, NeighborValues<C> & CallbackReads<P>>>)): void;
  /**
   * `cls.onLeave(other, (self, other) => action)`: an event the runtime makes when a neighbor that matched the binding
   * leaves: it is not heard for the leave time of the pair, or goes out of the binding's range or `where`. Of the
   * neighbor it sees only the id, `other.id`: the build refuses its fields here (GAME1018),
   * and it starts no transaction with
   * it (GAME1018). One per binding, owned and branched as `onEnter`'s; a guest class has none.
   */
  onLeave<C extends DeviceClass<any, any, any>>(other: C | Reach<C>,
    action: Run<Callback<S, I, LeftNeighbor & CallbackReads<P>>> |
      ((self: DeviceClass<S, I, P>, other: Left) => Handler<Callback<S, I, LeftNeighbor & CallbackReads<P>>>)): void;
  /** Drop the pending time of a scheduled event, if any. */
  cancel(event: string): Action;
  /**
   * On a host class: give a card that no setup card row names the guest class `guest` when this class's host
   * provisions it, with its literal and random initial values. At most one per host class; `guest` must list this
   * class among its hosts and read no setup row.
   */
  provisions(guest: DeviceClass<any, any, any>): void;
  /**
   * A periodic event the runtime makes at the exact game times `period`, 2·`period`, … of the run, with no drift
   * (games with a partial root). `period` is a build-time constant of at least one second. Its captures may be a
   * neighbor binding, bound to the nearest match at each firing, or recorded reads, never device adapter inputs. A firing whose guard is false is not journaled and is tried again at the next period. Nothing
   * fires while the run is paused, when game time stands still; periods that pass while the device is off are not
   * made up: it fires next at the first period after it boots. A tick that binds a class owns the pair, as `onEnter`
   * does. An action that branches with `guards` or `match` fires its first arm that holds, each arm an event of its
   * own; a firing where none holds is not journaled.
   */
  tick(event: string, period: number, dependency: Guard<CallbackPredicate<S, I, CallbackReads<P>>>,
    action: Handler<Callback<S, I, CallbackReads<P>>>, options?: TickOptions): void;
  tick<B extends CaptureBinding>(event: string, period: number, binding: B, dependency: Guard<CallbackPredicate<S, I, EventOf<B> & CallbackReads<P>>>,
    action: Handler<Callback<S, I, EventOf<B> & CallbackReads<P>>>, options?: TickOptions): void;
  /**
   * A game invariant over one device's state and setup values, checked for every device of this class
   * (tet/docs/neighborhood-interactions.md#game-invariants); not on a guest class. The function may use only its parameter, its own
   * variables and the library mQuickJS provides; it is lowered to ES5 syntax and runs on the root.
   */
  invariant(name: string, check: (state: InvariantState<S> & InvariantState<I>) => boolean): void;
}
