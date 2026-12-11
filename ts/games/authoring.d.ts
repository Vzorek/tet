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
declare const globalReadBrand: unique symbol;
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
 * or guard it is written in: `player.on("pay", run(({ local }) => { local.gold -= 5; }))`. Nothing of the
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
  readonly [K in keyof M]: M[K] extends NeighborAggregate | GlobalRead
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
  /**
   * Draws of an event or tick, the same wherever it is replayed: `const dice = random.capture({ roll: random.u32(1, 6) })`,
   * used in its conditions and actions as `dice.roll`. An event with an input draws among its values instead.
   */
  function capture<const M extends CaptureMap>(values: M): Captures<M>;
}
export declare namespace event {
  /** Inclusive bounds of a u32 supplied when the event is submitted. */
  function u32(min: number, max: number): EventSpec<number>;
  /** A device id supplied when the event is submitted, such as a card adapter's `host`. */
  function device(): EventSpec<DeviceId>;
  /** A fixed-length list supplied when the event is submitted. */
  function list(length: number, element: EventSpec<number>): EventSpec<readonly number[]>;
}

/**
 * A value of other devices that an event or tick reads, as an operand or tested with `atLeast`; a JS callback reads it among
 * its event's inputs (`cls.input`). The device that creates the event records what it knows when it creates it, after the device adapter's
 * inputs; replay reads that value, so the rule's result never changes afterwards. Verification treats it as any value
 * in the field's declared range.
 */
export interface RecordedRead extends EventSpec<number>, Captured<number> {
  readonly [observedBrand]: true;
  atLeast(value: U32PredicateOperand): Predicate;
}
/**
 * A number over the neighbors in a range, `charger.near.max(charger.state.level)`, for a condition or an action of an
 * event or a tick: the device records it with the event, which is then replayed with it, and a rule may test how old it
 * is. A callback in `run()` reads it among its event's inputs (`cls.input`).
 */
export interface NeighborAggregate extends RecordedRead, Stale {
  atLeast(value: U32PredicateOperand): Predicate;
  atMost(value: U32PredicateOperand): Predicate;
  is(value: U32PredicateOperand): Predicate;
}
/**
 * A recorded read of a singleton's global value, as this device last heard it published (games with a full root). Its
 * heard time is the owner's game time when it published the value. The root judges the event's global writes again at
 * commit with the committed value in its place (tet/docs/neighborhood-interactions.md#global-reads).
 */
export interface GlobalRead extends RecordedRead, Stale { readonly [globalReadBrand]: true }
/** A shared value as the device showed it, recorded with the event. */
export interface SharedRead extends RecordedRead {
  atMost(value: U32PredicateOperand): Predicate;
  is(value: U32PredicateOperand): Predicate;
}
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
/** A recorded neighborhood read: a bound neighbor's `state`, or an aggregate among an event's inputs. */
export interface NeighborhoodValue extends ObservedValue, Stale {}
/** A state field of `S` scope, of any device class. */
export type ScopedField<S extends FieldScope> =
  | (ReadableField<number> & Scoped<S>)
  | (ReadableField<boolean> & Scoped<S>);
export declare namespace observe {
  /**
   * An LVar's exact value as the creating device knows it: its start value joined with every contribution heard. A
   * KeyedCounter needs `slot`: a literal, or the setup param of the counter's key.
   */
  function environment(field: ScopedField<"environment">, slot?: U32Operand): RecordedRead;
  /**
   * A global field of a singleton class as this device last heard it published; the field's declared minimum, heard
   * at game time 0, if it heard none. Games with a full root only.
   */
  function global(field: ScopedField<"global">): GlobalRead;
  /**
   * A shared value as this device shows it when the event happens, recorded with it: what an action computes with, or a
   * JS callback reads among its `inputs`. A test alone needs none: `boss.state.hp.atLeast(1)`.
   */
  function global(field: SharedField): SharedRead;
}

/** A bound neighbor's advertised neighborhood fields, as recorded reads. */
export type NeighborState<C> = C extends { readonly state: infer H } ? {
  readonly [K in keyof H as H[K] extends Scoped<"neighborhood"> ? K : never]:
    H[K] extends DeviceField<any> ? Captured<DeviceId> : NeighborhoodValue;
} : never;
declare const reachBrand: unique symbol;
/**
 * The devices of a class at most this far by signal strength (`charger.touch` is within `near`, and that within `far`,
 * anywhere in reach), and whose advertised values pass its `where`. In an event's or tick's
 * conditions and actions it is also the nearest of them, by distance, then the strongest signal, keeping the one it
 * bound last while it is among the nearest. A rule that uses it runs only while one is there: to say no more than
 * that, it is a condition itself. A rule binds one neighbor, and naming the same reach again names the same one. The event
 * records its id and each value the rule reads; replay reads them from the record. Reading a class makes this class listen to it.
 */
export interface Reach<C> extends Predicate {
  readonly [reachBrand]: C;
  /** What the nearest advertises. */
  readonly state: NeighborState<C>;
  /** Its id. */
  readonly id: Captured<DeviceId>;
  /**
   * Narrowed to neighbors whose advertised values pass `test`: `atLeast` and `atMost` of literals on the class's
   * neighborhood fields, alone or in `all`, written on the class itself, as `charger.near.where(charger.state.open.atLeast(1))`.
   */
  where(test: Predicate): Reach<C>;
  /** The largest value of a neighborhood `field` of the class; the field's declared minimum when none is there. */
  max(field: ScopedField<"neighborhood">): NeighborAggregate;
  /** The sum of its values, saturating at u32 (for a Flag: how many raised it); 0 when none is there. */
  sum(field: ScopedField<"neighborhood">): NeighborAggregate;
  /** How many are there. */
  count(): NeighborAggregate;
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
/** The arms of `guards` or `match` so far, each tested with a `T`; an action itself, whose callbacks are `C`s. */
export interface Arms<T, C = LooseCallback> extends Branch<C> {
  /**
   * The next arm. In the last call of a chain a callback's parts are typed by the handler. Before it they are untyped, unless
   * the chain starts with their type: `guards<CallbackOf<typeof player>>()`. Nothing checks that such a callback is of the
   * class whose rule takes the chain: another class's fails in play.
   */
  when<D = C>(test: T, action: Handler<NoInfer<D>>): Arms<T, D>;
  /** What to do when no arm holds; nothing follows it. */
  else<D = C>(action: Handler<NoInfer<D>>): Branch<D>;
}
/**
 * Ordered guards, `guards().when(condition, action).when(condition, action).else(action)`: the first arm whose condition
 * holds runs its action, and no other; without one, `else` runs, which is optional. An action, allowed wherever an
 * action is. Arms nest and sequence; an
 * event's, a tick's and an encounter's arms are events of their own (tet/docs/neighborhood-interactions.md#encounters).
 *
 * When no arm holds and it has no `else`:
 * - as a step of a sequence with other steps (`[log, guards().when(...)]`), it does nothing and the other steps still run;
 * - as the whole action of an arm of an enclosing `guards` or `match`, that arm does not hold either, and the next is
 *   tried;
 * - as the whole action of the event or rule, nothing happens: it is refused (a guest's visit too). A response
 *   refuses; a merge and a transaction's `error` do nothing.
 */
export declare function guards<C = LooseCallback>(): Arms<Guard, C>;
/**
 * A case-of on equality, `match(subject).when(value, action).else(action)`: the first arm whose value the subject (a
 * number or device field of this class, an element of its container, a physical number, or an aggregate of neighbors) equals runs its action.
 * `guards` whose conditions are `subject.is(value)`, and the same when none holds.
 */
export declare function match<C = LooseCallback>(
  subject: ReadableU32Field | DeviceField | ElementValue | NeighborAggregate): Arms<U32Operand | DeviceIdOperand, C>;
/** Holds when none is there: `absent(charger.near)`. The rule may then not act on the neighbor. */
export declare function absent(reach: Reach<any>): Predicate;

/** What a transaction ends in when the two neighbors part midway: what it moves may vanish, or exist on both sides. */
export type OnPart = "loss" | "doubling";
export interface TransactionOptions {
  /** Required: the only failure it may end in when its two sides part midway. */
  readonly onPart: OnPart;
  /**
   * Game time in ms after which a side stops waiting for the other and settles its part by `onPart`; `seconds(1)`
   * through `minutes(60)`, by default `seconds(20)`.
   */
  readonly giveUpAfter?: number;
}
/**
 * An exchange with the neighbor its rule binds, which changes both or ends in its declared failure
 * (tet/docs/neighborhood-interactions.md#transactions): an action of a device's event or tick, or an arm of one, once each.
 * A half is an action, or a condition and an action; what it leaves out always holds.
 *
 * The response and the error may read what the neighbor advertised, and the response this class's number fields, as
 * they were when it started: they travel with the offer, at most four numbers.
 */
export interface Transaction extends Action {
  /**
   * This device's half. Its condition is one more of the rule's, or of the arm's. The action runs once, when
   * it starts (a write past a field's limit refuses the rule), but what it changed is held back, reserved and unshown,
   * until the other side agrees. So it changes amounts: numbers and counters.
   */
  request(action: Handler): Transaction;
  request(condition: Guard, action: Handler): Transaction;
  /**
   * The neighbor's half, its own rule on its own fields, written on its class: it refuses when the condition fails or
   * a write passes a field's limit, and else saves. It reads its physical state too, sends no request and starts no timer.
   */
  response(action: Handler): Transaction;
  response(condition: Guard, action: Handler): Transaction;
  /**
   * Moves `amount` units from a `local.number` field of one side to one of the other. The giver must hold them and the
   * receiver have room; until it settles they stay in the giver's field, reserved.
   */
  move(from: U32Field<"local">, to: U32Field<"local">, amount: U32Operand): Transaction;
  /**
   * Moves as much as fits, never refusing: no more than the giver holds above its minimum, the receiver has room for
   * or `most` says, perhaps nothing. Only between a guest and its host: a visit holds both sides' states.
   */
  moveUpTo(from: U32Field<"local">, to: U32Field<"local">, most?: U32Operand): Transaction;
  /** What this device does when the other refused, or did not answer in time. */
  error(action: Handler): Transaction;
}
/** A transaction with the neighbor its rule binds: `player.onEnter(shop.near, transaction({ onPart: "loss" }).request(...).response(...))`. */
export declare function transaction(options: TransactionOptions): Transaction;

export interface SetupValue<T> { readonly [setupValueBrand]: T }
/** Names for a setup value's allowed values, for setup tools. */
export interface SetupLabels { readonly values: Readonly<Record<string, number>> }
/** Numbers the build fixes. */
export declare namespace literal {
  /**
   * The number `n` itself, listed with the params: `const capacity = literal.number(6)` above a class may be a field's limit
   * and one of its params, `params: { capacity }`, at once.
   */
  function number(n: number): number;
}
/**
 * Params the organizer may change during the run, from the console (tet/docs/scoped-setup.md#runtime-params); they start
 * at `value`. A change reaches every device as a timeline event, so all rules after it see the new value. The game then
 * has a singleton class, which the root plays.
 */
export declare namespace runtime {
  function number(range: NumberRange, value: number): SetupValue<number>;
  function Flag(value: boolean): SetupValue<boolean>;
}
export declare namespace setup {
  /**
   * A value the setup gives, fixed when the run starts: the device's row in it, or for a game-wide param
   * (`defineGameParams`) the setup itself. It is keyed by the name of its param, or of the state field that starts from
   * it: the row key is `fnv1a32("tet.setup:" + name) | 0x80000000`, so it survives reordering and adding
   * declarations; renaming makes the key "missing" in old setups. Classes that declare one name share its key, whose
   * value satisfies every one of them. Optional labels name allowed values for setup tools, e.g.
   * `team: setup.number({ min: 0, max: 1 }, { values: { red: 0, blue: 1 } })`.
   */
  function number(range: NumberRange, from?: SetupLabels | SetupValue<number>): SetupValue<number>;
  function number(from?: SetupLabels): SetupValue<number>;
  function Flag(labels?: { readonly values: Readonly<Record<string, boolean>> }): SetupValue<boolean>;
  /**
   * Read an initializer from the identifier the device's setup row matched it by (tet/docs/distribution.md#setup): a
   * device's persistent name (tet/docs/device-linking.md), as the value of the label that is the name, e.g.
   * `setup.fromIdentifier("letter", { values: { A: 0, B: 1 } })` gives 1 to a device matched by name `B`; for a card,
   * the colour of the row that matched it (a colour row, which matches the colour on the card's persistent page), as
   * the number it is, which must be one of the labels' values. A card matched by a UID or marking-only row has no
   * colour, and its setup fails. `name` names the key.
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
 * Where an id comes from: a neighbor binding's `.id`, a bound neighbor's device field, an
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
   * Add `amount` to `slot`'s counter. On devices `slot` is a literal or the param of the counter's
   * setup key; in root rules it may also be request data.
   */
  add(slot: U32Operand, amount: U32Operand): Action;
  /** One slot's counter, for a threshold. `slot` as for `add`. */
  at(slot: U32Operand): LvarThreshold;
}
/**
 * A shared value (tet/docs/shared-state.md), under a full root: any device's event may change it, and reads what its
 * device knows of it. Only events of device classes read and change it; a screen reads `game.global.<name>`.
 */
export interface SharedField {
  atLeast(value: U32PredicateOperand): Predicate;
  atMost(value: U32PredicateOperand): Predicate;
}
/** The sum of what is added; it starts at 0 or its declared value. Grow-only. */
export interface SumField extends SharedField { add(amount: U32Operand): Action }
/** A number that stops at its bounds at once, so that what an addition or subtraction does depends on their order. */
export interface BoundedField extends SharedField {
  add(amount: U32Operand): Action;
  subtract(amount: U32Operand): Action;
}
/** The largest value given. */
export interface SharedMaxField extends SharedField { max(value: U32Operand): Action }
/** The smallest value given. */
export interface SharedMinField extends SharedField { min(value: U32Operand): Action }
/** The value set last. */
export interface LatestField extends SharedField { set(value: U32Operand): Action }
declare const codecBrand: unique symbol;
declare const scopeBrand: unique symbol;
export interface Codec<T> { readonly [codecBrand]: T }
export type DeviceScope = "local" | "neighborhood" | "global";
export type FieldScope = DeviceScope | "environment";
/** A shared value's codec; its handle is an `F`. */
export interface SharedValueCodec<F extends SharedField> extends Codec<number> {
  readonly [scopeBrand]: "shared";
  readonly field: F;
}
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
export type StateHandles<S extends CodecMap> = {
  readonly [K in keyof S]: S[K] extends SharedValueCodec<infer F> ? F
    : S[K] extends MaxCodec ? MaxField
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
/**
 * What a class's or game's params may be: `setup.number` or `setup.Flag`, fixed when the run starts; `setup.random.u32`,
 * drawn then; `runtime.number` or `runtime.Flag`, which the organizer may change during it; or a number,
 * `literal.number(n)`, fixed at build.
 */
export type ParamMap = Readonly<Record<string, SetupValue<number> | SetupValue<boolean> | number>>;
export type ParamHandles<I extends ParamMap> = {
  readonly [K in keyof I]: I[K] extends number ? number : I[K] extends SetupValue<boolean> ? ReadableField<boolean> : ReadableU32Field;
};
/** The params' values: in a JS callback, and beside the state in an invariant. */
export type ParamValues<I extends ParamMap> = { readonly [K in keyof I]: I[K] extends SetupValue<boolean> ? boolean : number };
/** The game-wide params that `defineGameParams` declares, which every class reads as its own. */
export interface GameParams<I extends ParamMap> {
  readonly params: ParamHandles<I>;
}
/**
 * Declares the game-wide params (tet/docs/distribution.md#setup): one set per setup, which every class, device and guest
 * reads, e.g. `export const game = defineGameParams({ duty: setup.number({ min: 0, max: 15 }) })` and then
 * `game.params.duty` in any class's rules. The setup's game-wide values give them, not a row; at most one per package.
 */
export declare function defineGameParams<const I extends ParamMap>(params: I): GameParams<I>;
/**
 * A part of a JS callback's state (tet/docs/callback-handlers.md): a plain object of values, copied in before the call;
 * what the callback changed is written back after it. Each value keeps its field's kind: a number clamps to its
 * declared bounds, a Flag only raises, a GCounter only grows (the difference is the class's contribution); one that
 * cannot be (lowering a Flag, writing a param, a field the part lacks) stops the game with the hard error Logic.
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
 * The state a callback may name: the class's own fields by scope, and its params. It changes only what it names. The
 * singleton's environment fields are not here: the callback's `api` contributes to them.
 */
export type CallbackState<S extends CodecMap, I extends ParamMap = Record<never, never>> = {
  readonly local: StateValues<InScope<S, "local">>;
  readonly neighborhood: StateValues<InScope<S, "neighborhood">>;
  readonly global: StateValues<InScope<S, "global">>;
  readonly params: ParamValues<I>;
};
/** As `CallbackState`, for a guard, which changes nothing. */
export type CallbackReadState<S extends CodecMap, I extends ParamMap = Record<never, never>> = {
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
  readonly [K in keyof M]: M[K] extends RecordedRead ? number
    : M[K] extends CaptureSpec<readonly (infer T)[]> ? readonly T[]
    : M[K] extends CaptureSpec<infer T> ? T : never;
};
/** What the event captured, or the data of a timeline event. */
export type CallbackInputs<M extends EventCaptureMap> = { readonly inputs: CaptureValues<M> };
/** The class's physical state, 0 or 1 for a Flag. */
export type RuleReads<P extends CodecMap = any> = CallbackReads<P> & {
  /**
   * The neighbor its conditions or actions name, as `charger.near`: the build knows which, the type does not, so it is
   * `any` unless `run` is told: `const near = charger.near; run<CallbackOf<typeof player, typeof near>>(({ neighbor }) => …)`.
   */
  readonly neighbor: any;
};
export type CallbackReads<P extends CodecMap = any> = { readonly physical: { readonly [K in keyof P]: number } };
/** The bound neighbor, of class `C`: its id (0: none) and, not in `onLeave`, what it advertises. */
export type NeighborValues<C> = { readonly neighbor: { readonly id: DeviceId; readonly state: C extends DeviceClass<infer S, any, any> ? {
  readonly [K in keyof S as S[K] extends NumberCodec<"neighborhood"> | DeviceCodec<"neighborhood"> ? K : never]:
    S[K] extends DeviceCodec<any> ? DeviceId : number } : never } };
/** A neighbor that left: only its id. */
export type LeftNeighbor = { readonly neighbor: { readonly id: DeviceId } };
/** A callback of class `C` whose event holds `E`. */
type ClassCallback<C, E> = C extends DeviceClass<infer S, infer I, infer P> ? Callback<S, I, E & CallbackReads<P>> : never;
type ClassPredicate<C, E> = C extends DeviceClass<infer S, infer I, infer P> ? CallbackPredicate<S, I, E & CallbackReads<P>> : never;
/**
 * A callback's requests, `api.send.claim({ amount: 1 })`: a device class's events and reactions, under a partial root; or the
 * root's timeline events, `api.send.won({ by: 1 })`: the root class's events and request rules, once an event.
 */
export interface ApiSend { readonly [message: string]: (data?: CallbackData) => void }
/** Its class's timers, `api.timers.ring.start(ms)`: events and reactions. */
export interface ApiTimers {
  readonly [event: string]: {
    /** Its event comes `delay` ms after this one, at least 1000, in place of when it was to. */
    start(delay: number): void;
    cancel(): void;
  };
}
/** The environment Flags, `api.raise.alarm()`: under a partial root, or an event of one under `"never"`, as `max` and `add`. */
export interface ApiRaise { readonly [field: string]: () => void }
/** The environment and shared Max fields, `api.max.best(value)`; a smaller value changes nothing. */
export interface ApiMax { readonly [field: string]: (value: number) => void }
/** The environment counters and shared Sums and Bounded values, `api.add.total(amount)`, and `api.add.scores(slot, amount)` for a KeyedCounter. */
export interface ApiAdd {
  readonly [field: string]: {
    (amount: number): void;
    (slot: number, amount: number): void;
  };
}
/** The shared Bounded values, `api.subtract.hp(amount)`: an event's action, as every change of a shared value. */
export interface ApiSubtract { readonly [value: string]: (amount: number) => void }
/** The shared Min values, `api.min.best(value)`. */
export interface ApiMin { readonly [value: string]: (value: number) => void }
/** The shared Latest values, `api.set.holder(value)`. */
export interface ApiSet { readonly [value: string]: (value: number) => void }
/**
 * The environment fields' joined values, `api.read.total()`: only where the root runs the callback. On a device,
 * name `observe.environment(field)` among the event's inputs, which records what it knew.
 */
export interface ApiRead { readonly [field: string]: (slot?: number) => number }
/**
 * What a callback may do beyond its class's state: what the DSL does, under its rules. The build refuses a name that
 * the game lacks; what cannot be done where the callback runs stops the game (the hard error Logic). A number is
 * clamped to its declared range and rounded down.
 */
export interface CallbackApi {
  readonly send: ApiSend;
  readonly timers: ApiTimers;
  readonly raise: ApiRaise;
  readonly max: ApiMax;
  readonly add: ApiAdd;
  readonly subtract: ApiSubtract;
  readonly min: ApiMin;
  readonly set: ApiSet;
  readonly read: ApiRead;
  /** The device the callback runs for. */
  readonly self: DeviceId;
  /** The event's or reaction's recorded game time, in ms; request and transaction rules have none. */
  readonly time: number;
  /** The other side, in a transaction's rules. */
  readonly counterpart: DeviceId;
}
/** A message's data, every name of its declaration: a number, or an array for a list. */
export type CallbackData = { readonly [name: string]: number | readonly number[] };
/**
 * A JS callback a handler runs instead of an action. It runs on every device that applies the event, so it must compute
 * the same there. Its one argument holds parts, and it names those it takes: `run(({ local, inputs }) => …)`.
 */
export type Callback<S extends CodecMap, I extends ParamMap = Record<never, never>, E = CallbackEvent> =
  (parts: CallbackState<S, I> & E & { readonly api: CallbackApi }) => void;
/** What a guard's `api` has: it reads only. */
export type CallbackReadApi = Pick<CallbackApi, "read" | "self" | "time" | "counterpart">;
/** A JS callback as a guard: it reads the state before the event and writes nothing. */
export type CallbackPredicate<S extends CodecMap, I extends ParamMap = Record<never, never>, E = CallbackEvent> =
  (parts: CallbackReadState<S, I> & E & { readonly api: CallbackReadApi }) => boolean;
/**
 * A callback where its class is not known (a guard inside `all`): its parts are untyped; declare it with
 * `CallbackOf<typeof cls>` to type it.
 */
export type LooseCallback = (parts: any) => void;
export type LooseCallbackPredicate = (parts: any) => boolean;
/**
 * A callback of class `C`, to declare one apart from its event: `const buy: CallbackOf<typeof player,
 * typeof order>`, with `order` its event's input.
 */
export type CallbackOf<C, B = undefined> = ClassCallback<C, EventOf<B>>;
/**
 * What a callback may name of an event with binding `B`: `typeof` a `cls.input(...)`, a request, a `charger.near` or a
 * timeline event; without one, no `inputs` or `neighbor`.
 */
export type EventOf<B> = [B] extends [undefined] ? unknown : B extends Reach<infer C> ? NeighborValues<C>
  : B extends TimelineEvent<infer D> ? CallbackInputs<D> : B extends Request<infer D> ? CallbackInputs<D>
  : B extends Captures<infer M> ? CallbackInputs<M> : CallbackEvent;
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
  /** Starting from a setup value, the field's own name keys it: `local.number(setup.number({ min: 0, max: 9 }))`. */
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
  /**
   * Shared values, in the singleton class's state: many devices change one, and the root puts the changes in the order they
   * happened (tet/docs/shared-state.md). They replace `environment` under a full root.
   */
  function Sum(initial?: number): SharedValueCodec<SumField>;
  function Bounded(range: NumberRange, initial?: number): SharedValueCodec<BoundedField>;
  function Max(range: NumberRange, initial?: number): SharedValueCodec<SharedMaxField>;
  /** It starts at the range's `max`. */
  function Min(range: NumberRange, initial?: number): SharedValueCodec<SharedMinField>;
  function Latest(range: NumberRange, initial?: number): SharedValueCodec<LatestField>;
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
   * labels the values as in `setup.number`.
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
/** What `deviceClass` takes: the class's name, unique in its game, what it is and its fields. */
export interface DeviceClassDefinition<I extends ParamMap, S extends CodecMap, P extends CodecMap> {
  readonly name: string;
  /** Its devices carry no radio (cards are the one kind so far): a host runs it during a visit, against the state the
   * guest carries. Its hosts are the classes with an `onEnter` between them, either way; the build prints them. */
  readonly guest?: boolean;
  /** One device of the game plays it: the root's class, if it declares requests or timeline events. */
  readonly singleton?: boolean;
  /** Values fixed for the run or the build: `setup.number(...)`, `setup.Flag()`, `literal.number(n)`. */
  readonly params?: I;
  /** Physical state its events may read (games with a partial root); a guest class and the root class have none. */
  readonly physical?: P;
  readonly state?: S;
}
/** Declares a device class: `const player = deviceClass({ name: "player", state: { hp: local.number(10) } })`. */
export declare function deviceClass<const S extends CodecMap = Record<never, never>, const I extends ParamMap = Record<never, never>,
  const P extends CodecMap = Record<never, never>>(definition: DeviceClassDefinition<I, S, P>): DeviceClass<S, I, P>;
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
 * One device type: what it hosts, and the RAM budgets of its tables, in bytes: `neighborhoodBytes` (default 8192) for its neighbor table, a ring
 * that drops the neighbor heard longest ago, and `transactionBytes` (default 2048) for its transaction tables, which do
 * not answer a new initiator when full.
 */
export interface DeviceTypeBudget {
  readonly neighborhoodBytes?: number;
  readonly transactionBytes?: number;
  /**
   * The interfaces by which devices of this type host guests; the build knows the repo's own device types, so only another
   * type says it (tet/docs/guests.md#device-types). A guest is a card, so it needs a host that hosts "nfc".
   */
  readonly hosts?: readonly "nfc"[];
}
// Game invariants (tet/docs/neighborhood-interactions.md#game-invariants): checked by a full root in the default mode
// over every device's state, as warnings to the organizer; never refusing anything. Under a partial root, or under
// remoteReconciliation "always", the build warns (GAME1017) and leaves them out.
declare const invariantCheckBrand: unique symbol;
declare const gameInvariantBrand: unique symbol;
/**
 * A class's state as an invariant reads it: every number and device id field (0 when none), as a number, and in the
 * singleton class the shared values. Its setup values (`params`) are read the same way, beside it.
 */
export type InvariantState<S extends CodecMap> = {
  readonly [K in keyof S as S[K] extends NumberCodec<any> | DeviceCodec<any> | SharedValueCodec<any> ? K : never]: number;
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
/** A number or device id field of a resident class's state, a shared value, or a number of its setup values, as an aggregate takes it. */
export type InvariantField = U32Field | DeviceField | ReadableU32Field | SharedField;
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
/** The game's shared values by name. */
export interface AdapterShared {
  readonly [value: string]: AdapterValue<number>;
}
/** The class's params; not those the build fixes, which an adapter that needs one imports from where the game names it. */
export type AdapterParams<C> = C extends { readonly params: infer H } ? {
  readonly [K in keyof H as H[K] extends ReadableField<any> ? K : never]: AdapterValue<H[K] extends ReadableField<infer T> ? T : never>;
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
  readonly params: AdapterParams<C>;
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
  /** The game's shared values, by name, as this device shows them; untyped, as `environment`. */
  readonly global: AdapterShared;
  /**
   * The game time at which this class's timer `timer` ends, from the rules' own record of it, or undefined
   * while it is not running (tet/docs/game-time.md#scheduled-events).
   */
  scheduled(timer: string): AdapterValue<number | undefined>;
}
/**
 * UI state that is not part of the game (cursors, menus, animation phases) belongs in
 * ordinary variables of the device adapter module: they persist for the session on this device
 * and are never replicated or replayed.
 */
export interface Adapter {
  /**
   * What each hardware event makes, by its name: `on: { button: () => game.events.fire() }`. A handler returns a game
   * event, or undefined for none; a hardware event not named here is ignored, and the build refuses one that the repo's own
   * device type lacks. `now` is the device's local clock in ms,
   * a hardware value that differs between devices. For a guest class, the device adapter runs on the host during a
   * visit and `host` is the host's MAC as a device id.
   */
  readonly on: { readonly [event: string]: (now: number, host?: DeviceId) => AdapterInput | undefined | void };
  /** Replaced by `on`. */
  readonly input?: never;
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
 * physical state from the hardware's readings. It gets no `game`: it sees the hardware, never device state, params or
 * game time, and it may share no mutable module variable with the device adapter's `on` and `render`. Call it at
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
 * A timeline event's data: named event inputs (`event.u32`, `event.list`). One timeline event must fit the run's timeline,
 * 1,363 bytes for the game's events (tet/docs/distribution.md#the-timeline).
 */
export type TimelineEventDataMap = Readonly<Record<string, EventSpec<unknown>>>;
/** What a timeline event or request is sent with: one argument per name of its data. */
export type DataArguments<D extends TimelineEventDataMap> = { readonly [K in keyof D]: D[K] extends EventSpec<infer T> ? DataArgument<T> : never };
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
  /** Send it from a root class event or request rule, at most one per event or rule. */
  send(args: DataArguments<D>): Action;
}
/** A request type of the root class: a device's action sends it; it has no reply. */
export interface Request<D extends TimelineEventDataMap> {
  readonly [requestBrand]: true;
  /** The data as captures, for the root's rule (`on`). */
  readonly data: Captures<D>;
  send(args: DataArguments<D>): Action;
}
/**
 * Who applies a merge once the precondition turns out not to have held: the game itself, or the organizer, warned of it
 * or not (tet/docs/authoring.md#conditions).
 */
export type Application = "auto" | "manualHighSeverity" | "manualLowSeverity";
/** What a rule may be on: an event's name, its input, a timer, a timeline event or a request. */
export type RuleEvent = string | Timer | CaptureBinding | TimelineEvent<any> | Request<any>;
/** What a JS callback of a rule on `E` finds besides its state. */
export type RuleParts<E, P extends CodecMap> = E extends string | Timer ? RuleReads<P>
  : E extends Request<infer D> ? CallbackInputs<D> : EventOf<E> & CallbackReads<P>;
/** A rule of `on` or `every`, whose conditions chain after it. */
export interface Rule<S extends CodecMap, I extends ParamMap, E> {
  /**
   * What must hold when the event is made: otherwise it does not happen. The root tests it again when it hears late what
   * happened before (in the default mode only its tests of shared values), and `merge` is what then happens instead, `[]`
   * for nothing. In the default mode both the action and the merge change only shared values (tet/docs/authoring.md#conditions).
   * Without an `application`, `"manualHighSeverity"`.
   */
  precondition(test: Guard<CallbackPredicate<S, I, E>>, merge?: Handler<Callback<S, I, E>>, application?: Application): Rule<S, I, E>;
  /**
   * What must hold of shared values right after the event's own changes: otherwise it does not happen. The rest is as a
   * precondition's. A rule with both has a merge for one, whose other then tests no shared value.
   */
  postcondition(test: Guard<CallbackPredicate<S, I, E>>, merge?: Handler<Callback<S, I, E>>, application?: Application): Rule<S, I, E>;
}
declare const timerBrand: unique symbol;
/** A class's timer: its event happens at its time, made by the device itself, with no inputs. */
export interface Timer {
  readonly [timerBrand]: true;
  /**
   * An action of this class's events and reactions: the timer's event comes `delay` ms after this event's
   * recorded game time. One time is pending per timer: starting it again replaces it, and its own rule may start it again, which makes
   * a periodic flow. `delay` is a build-time constant of at least one second, or a param of this class (a setup value, such as a
   * process's duration) declared with a `min` of at least one second.
   */
  start(delay: number | ReadableU32Field): Action;
  /** Drop the pending time, if any. */
  cancel(): Action;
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
/** A device class, as `deviceClass` declares it. */
export interface DeviceClass<S extends CodecMap, I extends ParamMap = Record<never, never>,
  P extends CodecMap = Record<never, never>> {
  readonly params: ParamHandles<I>;
  readonly state: StateHandles<S>;
  readonly physical: PhysicalHandles<P>;
  /** This device's id, as `self.id` in an encounter's callback. */
  readonly id: Captured<DeviceId>;
  /** This class met at most this far, as an encounter's binding (`charger.near`); `where` narrows it further. */
  readonly touch: Reach<DeviceClass<S, I, P>>;
  readonly near: Reach<DeviceClass<S, I, P>>;
  readonly far: Reach<DeviceClass<S, I, P>>;
  /**
   * `cls.on(event, action)`: what the class does when something happens, with its conditions chained after it
   * (tet/docs/authoring.md#events): `pack.on("fire", pack.state.charge.subtract(5)).precondition(pack.state.charge.atLeast(5))`.
   *
   * - `"fire"`: an event its device adapter makes (`game.events.fire()`). With values, declare an input first.
   *   The root class's are its organizer inputs: they run on the root against its own state, may read LVar thresholds,
   *   contribute to LVars and send one timeline event. An action that branches with `guards` or `match` makes
   *   each arm an event of its own: the event runs the first arm that holds (under a full root's "always", the first its
   *   history accepts), and is refused if none does.
   * - an input, `cls.input("award", { team: event.u32(0, 1) })`: such an event with values, read as `award.team`.
   * - a timeline event: the class's reaction, one per timeline event. It tests only this class's fields and the data
   *   (`won.data.team`; no LVars, no timers), may update this class's state, contribute to LVars and send requests, and
   *   start this class's timers from the game time the device records with the timeline event.
   * - a timer, `cls.timer("ring")`, when its time comes.
   * - a request, on the root class: its one rule, run for each in arrival order. It reads root state, the request's data
   *   and LVar thresholds, updates root state, contributes to LVars and sends at most one timeline event.
   */
  on<E extends RuleEvent>(event: E, action: Handler<Callback<S, I, RuleParts<E, P>>>): Rule<S, I, RuleParts<E, P>>;
  /**
   * An event of this class with values, for one `on`: `const award = cls.input("award", { team: event.u32(0, 1) })`. Its
   * adapter gives them in name order, `game.events.award(1)`; a rule reads them as `award.team`. Besides `event.u32`,
   * `event.list` and `event.device`, it may name draws (`random.u32`) and reads of other devices (`charger.near.max(...)`,
   * `observe.environment(...)`), which a JS callback then finds among its `inputs`. At most 32 names and 64 scalars and
   * list elements. Values are recorded in name order, each at the width its range implies, at most 96 B; draws record nothing.
   */
  input<const M extends EventCaptureMap>(name: string, values: M): Captures<M>;
  /**
   * A periodic event the runtime makes at the exact game times `period`, 2·`period`, … of the run, with no drift
   * `period` is a build-time constant of at least one second. A firing
   * whose precondition is false is not journaled and is tried again at the next period. It may bind a neighbor (`charger.near`), the
   * nearest at each firing. Nothing
   * fires while the run is paused, when game time stands still; periods that pass while the device is off are not
   * made up: it fires next at the first period after it boots. A tick that binds a class owns the pair, as `onEnter`
   * does. An action that branches with `guards` or `match` fires its first arm that holds, each arm an event of its
   * own; a firing where none holds is not journaled.
   */
  every(period: number, action: Handler<Callback<S, I, RuleReads<P>>>, options?: TickOptions): Rule<S, I, RuleReads<P>>;
  /**
   * Declare a timeline event type on the singleton, which makes it the root class: its `local` fields are the root's
   * state, changed only by its own events and its request rules. Data are event inputs.
   */
  timelineEvent<const D extends TimelineEventDataMap>(name: string, data: D, options?: TimelineEventOptions): TimelineEvent<D>;
  /**
   * Declare a request type on the singleton (the root class): a device's action sends it, and the root runs the rule
   * its `on` gives. A request has no reply.
   */
  request<const D extends TimelineEventDataMap>(name: string, data: D): Request<D>;
  /**
   * Declare a timer of this class, whose `on` says what happens when its time comes
   * (tet/docs/game-time.md#scheduled-events): `const ring = player.timer("ring"); player.on(ring, action);`.
   */
  timer(name: string): Timer;
  /**
   * `cls.onEnter(other, (self, other) => action)`: an event the runtime makes when a neighbor of class `other` enters
   * this device's neighborhood: is first heard, or heard again after leaving, and is within the binding's range with
   * values that pass its `where` (`other.near.where(test)`), or later comes within them. Its binding is that
   * neighbor. Like any event it is journaled with what it reads and refused while the run is paused; a neighbor still
   * there when the run resumes enters then. One per binding:
   * branch inside it with `guards` or `match`.
   *
   * The action may stand in place of the function, `cls.onEnter(shop.near, action)`, and name the neighbor as `shop.state.f`.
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
    action: Handler<Callback<S, I, NeighborValues<C> & CallbackReads<P>>> |
      ((self: DeviceClass<S, I, P>, other: Met<C>) => Handler<Callback<S, I, NeighborValues<C> & CallbackReads<P>>>)): void;
  /**
   * `cls.onLeave(other, (self, other) => action)`: an event the runtime makes when a neighbor that matched the binding
   * leaves: it is not heard for the leave time of the pair, or goes out of the binding's range or `where`. Of the
   * neighbor it sees only the id, `other.id`: the build refuses its fields here (GAME1018),
   * and it starts no transaction with
   * it (GAME1018). One per binding, owned and branched as `onEnter`'s; a guest class has none.
   */
  onLeave<C extends DeviceClass<any, any, any>>(other: C | Reach<C>,
    action: Handler<Callback<S, I, LeftNeighbor & CallbackReads<P>>> |
      ((self: DeviceClass<S, I, P>, other: Left) => Handler<Callback<S, I, LeftNeighbor & CallbackReads<P>>>)): void;
  /**
   * On a host class: give a card that no setup card row names the guest class `guest` when this class's host
   * provisions it, with its literal and random initial values. At most one per host class; this class must be one of
   * the guest's hosts, and the guest read no setup row.
   */
  provisions(guest: DeviceClass<any, any, any>): void;
  /**
   * A game invariant over one device's state and setup values, checked for every device of this class
   * (tet/docs/neighborhood-interactions.md#game-invariants); not on a guest class. The function may use only its parameter, its own
   * variables and the library mQuickJS provides; it is lowered to ES5 syntax and runs on the root.
   */
  invariant(name: string, check: (state: InvariantState<S> & { readonly [K in keyof I as I[K] extends number ? never : K]: number }) => boolean): void;
}
