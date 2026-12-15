// Device-class authoring. All functions below are build-time descriptions;
// none load a JavaScript game runtime onto the device.
declare const actionBrand: unique symbol;
declare const randomSpecBrand: unique symbol;
declare const eventSpecBrand: unique symbol;
declare const captureBrand: unique symbol;
declare const capturesBrand: unique symbol;
declare const captureMapBrand: unique symbol;
declare const fieldBrand: unique symbol;
declare const conditionBrand: unique symbol;
declare const setupValueBrand: unique symbol;
declare const observedBrand: unique symbol;
declare const fieldScopeBrand: unique symbol;
declare const timelineEventBrand: unique symbol;
declare const lastingPartBrand: unique symbol;
declare const scheduleTimeBrand: unique symbol;
declare const requestBrand: unique symbol;
declare const deviceIdBrand: unique symbol;

export interface Action { readonly [actionBrand]: true }
/** What a `sequence` takes: DSL actions only, never a JS callback. */
export type ActionTree = Action | readonly ActionTree[];
declare const runBrand: unique symbol;
declare const branchBrand: unique symbol;
/** A JS callback `C`, as a handler or a guard takes it: only `run` makes one. It is no action: no `sequence` takes one. */
export interface Run<C> { readonly [runBrand]: C }
/**
 * Marks `callback` as a JS callback (docs/screens.md), which runs on every device that applies the event;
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
  readonly [K in keyof M]: M[K] extends NeighborAggregate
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
  /** One of `names`, supplied when the event is submitted: `event.key(teamNames)`. */
  function key<const L extends Names>(names: L): EventSpec<Key<L>>;
  /**
   * An entry of a transaction's offer or answer that its sender computes: a number from `min` through `max`, the value
   * of `value` when the message is made. A value outside the range refuses the transaction.
   */
  function u32(min: number, max: number, value: U32Operand): MessageSpec;
  /** An entry of a transaction's offer or answer: 1 when `test` holds for its sender as it makes the message, else 0. */
  function flag(test: Guard<never>): MessageSpec;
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
/** A value of the game as the device showed it, recorded with the event. */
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
   * A value of the game as this device shows it when the event happens, recorded with it: what an action computes with,
   * or a JS callback reads among its `inputs`. A test alone needs none: `game.state.global.hp.atLeast(1)`.
   */
  function global(field: SharedField): SharedRead;
}

/** A bound neighbor's advertised neighborhood fields, as recorded reads. */
export type NeighborState<C> = C extends { readonly state: { readonly neighborhood: infer H } } ? {
  readonly [K in keyof H]: H[K] extends DeviceField<any> ? Captured<DeviceId> : NeighborhoodValue;
} : Record<never, never>;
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
declare const everyoneBrand: unique symbol;
/**
 * Every device of a class that has been heard of, itself included; one that is off counts with its last values
 * (docs/state.md). Alone, a condition that there is one. With a full root; the root tests a precondition with it again.
 * It reads the numbers in the class's `global` state, at most 4 bytes of them (1 byte up to 255, 2 up to 65535).
 */
export interface Everyone<C> extends Predicate {
  readonly [everyoneBrand]: C;
  /** Those whose global values pass `test`: `atLeast`, `atMost` or `is` of literals, alone or in `all`. */
  where(test: Predicate): Everyone<C>;
  /** How many there are. */
  count(): DeviceCount;
  /** The sum of their values of a number in the class's global state; 0 when there are none. */
  sum(field: ScopedField<"global">): DeviceCount;
  /** The largest; the field's minimum when there are none. */
  max(field: ScopedField<"global">): DeviceCount;
  /** The smallest; the field's maximum when there are none. */
  min(field: ScopedField<"global">): DeviceCount;
}
/** What `all` works out, for a condition: `artefact.all.where(charged.atLeast(1)).count().atLeast(game.params.artefacts)`. */
export interface DeviceCount {
  atLeast(value: U32PredicateOperand): Predicate;
  atMost(value: U32PredicateOperand): Predicate;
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
 * event's, a tick's and an encounter's arms are events of their own (docs/rules.md).
 *
 * When no arm holds and it has no `else`:
 * - as a step of a sequence with other steps (`[log, guards().when(...)]`), it does nothing and the other steps still run;
 * - as the whole action of an arm of an enclosing `guards` or `match`, that arm does not hold either, and the next is
 *   tried;
 * - as the whole action of the event or rule, nothing happens: it is refused (a guest's visit too). A response
 *   refuses; a merge does nothing.
 */
export declare function guards<C = LooseCallback>(): Arms<Guard, C>;
/**
 * A case-of on equality, `match(subject).when(value, action).else(action)`: the first arm whose value the subject (a
 * number or device field of this class, an element of its container, a physical number, or an aggregate of neighbors) equals runs its action.
 * `guards` whose conditions are `subject.is(value)`, and the same when none holds.
 */
export declare function match<C = LooseCallback>(
  subject: ReadableU32Field | DeviceField | ElementValue | NeighborAggregate): Arms<U32Operand | DeviceIdOperand, C>;
/** A case-of on a `oneOf` field: each arm's value is one of its names. */
export declare function match<L, C = LooseCallback>(subject: OneOfField<L>): Arms<KeyOperand<L>, C>;
/** Holds when none is there: `absent(charger.near)`. The rule may then not act on the neighbor. */
export declare function absent(reach: Reach<any>): Predicate;

/**
 * A number computed from others (docs/rules.md#arithmetic), wherever a rule takes a number: a number field's `set`, `add`,
 * `subtract`, `addClamped` and `subtractClamped`, a test's `atLeast`, `atMost`, `is` and `isNot`, and a message's
 * `event.u32(min, max, value)`. It computes in a wide signed number, as C does: `minus(2, 5)` is -3. It never stops at a
 * bound or refuses: the target does, by its own rules, and a message entry stops at its `min` and `max`. A field read
 * here is read exactly, as `atMost` reads it. Only a game that computes carries the arithmetic.
 */
export type Computed = Captured<number>;
/** `a + b`. */
export declare function plus(a: U32Operand, b: U32Operand): Computed;
/** `a - b`, below 0 if `b` is greater. */
export declare function minus(a: U32Operand, b: U32Operand): Computed;
/** `a × b`. */
export declare function times(a: U32Operand, b: U32Operand): Computed;
/** `a / b`, truncated toward zero, as in C; 0 when `b` is 0. */
export declare function div(a: U32Operand, b: U32Operand): Computed;
/** The remainder of `a / b`, with the sign of `a`, as in C; 0 when `b` is 0. */
export declare function mod(a: U32Operand, b: U32Operand): Computed;
/** The smaller of `a` and `b`. */
export declare function least(a: U32Operand, b: U32Operand): Computed;
/** The greater of `a` and `b`. */
export declare function most(a: U32Operand, b: U32Operand): Computed;
/** `x`, but not below `lo` nor above `hi`: `most(lo, least(x, hi))`. */
export declare function clamp(x: U32Operand, lo: U32Operand, hi: U32Operand): Computed;

/**
 * What a side does that cannot tell how the trade ended, when the two neighbors part midway: it makes none of what it
 * held back, as if the trade failed (`"assumeFailed"`), or all of it, as if it succeeded (`"assumeSucceeded"`). The
 * other side may have ended the other way, so things may vanish or exist on both sides in either mode.
 */
export type OnPart = "assumeFailed" | "assumeSucceeded";
declare const messageSpecBrand: unique symbol;
/** An entry of a transaction's message that its sender computes (`event.u32(min, max, value)`, `event.flag(test)`). */
export interface MessageSpec { readonly [messageSpecBrand]: true }
/** A transaction's message: up to four named entries, each a number field of its sender passed on, or computed. */
export type MessageMap = Readonly<Record<string, ReadableU32Field | MessageSpec>>;
/** An entry of a message as the other side reads it: a number, tested or used as an amount. */
export interface MessageValue extends Captured<number> {
  atLeast(value: U32PredicateOperand): Predicate;
  atMost(value: U32PredicateOperand): Predicate;
  is(value: U32PredicateOperand): Predicate;
}
export type MessageValues<M extends MessageMap> = { readonly [K in keyof M]: MessageValue };
export interface TransactionOptions<O extends MessageMap = {}, A extends MessageMap = {}> {
  /** Required: what a side that cannot tell how the trade ended assumes, when its two sides part midway. */
  readonly onPart: OnPart;
  /**
   * Game time in ms after which a side stops waiting for the other and settles its part by `onPart`; `seconds(1)`
   * through `minutes(60)`, by default `seconds(20)`.
   */
  readonly giveUpAfter?: number;
  /** What the initiator tells the responder with its offer, made as it starts: the response reads it. */
  readonly offer?: O;
  /** What the responder tells the initiator with its accept, made as it accepts: the request reads it. */
  readonly answer?: A;
}
/**
 * An exchange with the neighbor its rule binds, which changes both or neither (docs/rules.md): an action of a device's
 * event or tick, or an arm of one, once each. A half is an action, or a condition and an action; what it leaves out
 * always holds. A trade that fails changes nothing: the device's `render` hears of it (the event "tradeFailed").
 *
 * A half reads the other side only through its message: the response `offer`, the request `answer`, in its tests and
 * as amounts. The request may also read what the neighbor advertised, as it was when it started.
 */
export interface Transaction<O extends MessageMap = {}, A extends MessageMap = {}> extends Action {
  /** The offer's entries, for the response. */
  readonly offer: MessageValues<O>;
  /** The answer's entries, for the request: a test of one is tested again when the accept comes. */
  readonly answer: MessageValues<A>;
  /**
   * This device's half. Its condition is one more of the rule's, or of the arm's. The action runs once, when
   * it starts (a write past a field's limit refuses the rule), but what it changed is held back, reserved and unshown,
   * until the other side agrees. So it changes amounts: numbers and counters.
   */
  request(action: Handler): Transaction<O, A>;
  request(condition: Guard, action: Handler): Transaction<O, A>;
  /**
   * The neighbor's half, its own rule on its own fields, written on its class: it refuses when the condition fails or
   * a write passes a field's limit. What it changes is held back and unshown until the initiator confirms: numbers
   * reserved, other writes (ids, Flags, lists, logs, timers) made when it settles, at most 48 bytes of them. It reads its
   * physical state too and sends no request.
   * A transfer is a write in each half, the amount carried by a message: `request(stock.subtract(t.answer.n))`,
   * `response(cargo.add(...))`.
   */
  response(action: Handler): Transaction<O, A>;
  response(condition: Guard, action: Handler): Transaction<O, A>;
}
/** A transaction with the neighbor its rule binds: `player.onEnter(shop.near, transaction({ onPart: "assumeFailed" }).request(...).response(...))`. */
export declare function transaction<const O extends MessageMap = {}, const A extends MessageMap = {}>(
  options: TransactionOptions<O, A>): Transaction<O, A>;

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
 * Params the organizer may change during the run, on the admin page (docs/rules.md); they start
 * at `value`. A change reaches every device as a timeline event, so all rules after it see the new value.
 */
export declare namespace runtime {
  function number(range: NumberRange, value: number): SetupValue<number>;
  function Flag(value: boolean): SetupValue<boolean>;
}
export declare namespace setup {
  /**
   * A value the setup gives, fixed when the session starts: the device's row in it, or for a game-wide param
   * (`defineGame`) the setup itself. It is keyed by the name of its param, or of the state field that starts from
   * it: the row key is `fnv1a32("tet.setup:" + name) | 0x80000000`, so it survives reordering and adding
   * declarations; renaming makes the key "missing" in old setups. Classes that declare one name share its key, whose
   * value satisfies every one of them. Optional labels name allowed values for setup tools, e.g.
   * `team: setup.number({ min: 0, max: 1 }, { values: { red: 0, blue: 1 } })`.
   */
  function number(range: NumberRange, from?: SetupLabels | SetupValue<number>): SetupValue<number>;
  function number(from?: SetupLabels): SetupValue<number>;
  function Flag(labels?: { readonly values: Readonly<Record<string, boolean>> }): SetupValue<boolean>;
  /**
   * Read an initializer from the identifier the device's setup row matched it by (docs/storage.md): a
   * device's persistent name (docs/sessions.md), as the value of the label that is the name, e.g.
   * `setup.fromIdentifier("letter", { values: { A: 0, B: 1 } })` gives 1 to a device matched by name `B`; for a card,
   * the colour of the row that matched it (a colour row, which matches the colour on the card's persistent page), as
   * the number it is, which must be one of the labels' values. A card matched by a UID or marking-only row has no
   * colour, and its setup fails. `name` names the key.
   */
  function fromIdentifier(name: string, options: { readonly values: Readonly<Record<string, number>> }):
    SetupValue<number>;
  /**
   * The position of the device's persistent name in a list the setup gives, from 0: `setup.fromIdentifier("router",
   * routers)` gives 1 to the device named `B` when the setup's `routers` are `["A", "B"]`. The setup tool writes it in
   * the device's row, which must match by a name of the list (docs/setups.md).
   */
  function fromIdentifier(name: string, names: SetupNames): SetupValue<number>;
  namespace random {
    /** Draw a u32 at setup time with inclusive bounds. */
    function u32(min: number, max: number): SetupValue<number>;
  }
  /**
   * Names the setup gives, `min` to `max` of them, at most 32 (a `keyed` value takes a list of at most 16): `const teamNames = setup.names({ min: 2, max: 8 })`. The
   * setup knows the list by the variable's name. `teamNames[i]` is a name the build checks there is.
   */
  function names(range: NumberRange): SetupNames;
  /** Which of `names` a device has: `team: setup.key(teamNames)`. */
  function key<const L extends Names>(names: L): SetupValue<Key<L>>;
  /**
   * A fixed network: links between the names of `nodes`, each both ways, at most `edges.max` of them, which the setup
   * gives as pairs: `network: ["A-B", "B-C"]` (docs/setups.md). The setup knows it by the variable's name:
   * `const network = setup.graph(routers, { edges: { max: 64 } })`. The setup tool checks it and expands it into each
   * node's row; the devices see only that.
   */
  function graph(nodes: SetupNames, options: { readonly edges: { readonly max: number } }): SetupGraph;
}
/** A fixed network the setup gives (`setup.graph`). */
export interface SetupGraph {
  /**
   * The nodes linked to `node`, a bit each: bit `i` for the `i`-th name of the graph's nodes. `node` is the device's own
   * place among them, `setup.fromIdentifier(name, nodes)`. A field it starts holds the device's neighbours for a rule to
   * test with `inBits`: `last.inBits(router.state.links)` holds when `last` is linked to the router.
   */
  neighbours(node: SetupValue<number>): SetupValue<number>;
}

declare const keyBrand: unique symbol;
declare const namesBrand: unique symbol;
/** A list of names the setup gives (`setup.names`). */
export interface SetupNames {
  readonly [namesBrand]: true;
  readonly [index: number]: Key<SetupNames>;
}
/** Names: literal ones, `["red", "blue"] as const`, or the setup's. */
export type Names = readonly string[] | SetupNames;
/** One of names `L`: a number from 0 that nothing computes with. */
export type Key<L> = number & { readonly [keyBrand]: L };
/** A param that holds one of names `L`. */
export interface KeyField<L> extends ReadableField<Key<L>> {
  is(value: KeyOperand<L>): Predicate;
  isNot(value: KeyOperand<L>): Predicate;
}
/** A `oneOf` field: one of names `L`, tested and set by name. */
export interface OneOfField<L, S extends FieldScope = FieldScope> extends KeyField<L>, Scoped<S> {
  set(value: KeyOperand<L>): Action;
}
/** What picks one of names `L`: a literal name, a `setup.names` entry, a `setup.key` param or an `event.key` value. */
export type KeyOperand<L> = (L extends readonly (infer N)[] ? N : never) | Key<L> | KeyField<L> | Captured<Key<L>>;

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
 * When a step of the game's schedule comes: by one clock, after whole seconds, a literal or a setup param of the game
 * read as seconds; not `seconds()` or `minutes()`, which give ms (docs/rules.md#schedule).
 */
export interface ScheduleTime { readonly [scheduleTimeBrand]: true }
/** At this game time, in seconds: how long the session has run, its pauses left out. */
export declare function gameTime(seconds: number | ReadableU32Field): ScheduleTime;
/** This many seconds on the session clock after the previous step of the schedule came; the first step's, after the first start. */
export declare function after(seconds: number | ReadableU32Field): ScheduleTime;
/** This many seconds on the session clock after the first start. */
export declare function sinceStart(seconds: number | ReadableU32Field): ScheduleTime;
/**
 * A step of the game's schedule: a start, a pause, or provisioning's begin or end, which may be `prepared`, written into
 * the timeline ahead, if a start or a pause; or one of the game's timeline events, sent as a rule of the game sends it,
 * also `prepared`, so that every device applies it at its time by its own clock.
 */
export type ScheduleStep =
  | { readonly do: "start" | "pause" | "provision" | "endProvision"; readonly at: ScheduleTime; readonly prepared?: boolean }
  | { readonly send: Action; readonly at: ScheduleTime; readonly prepared?: boolean };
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
  /** A number field's or param's declared limits, numbers the build fixes: `minus(stock.max, stock)` is its room. */
  readonly min: number;
  readonly max: number;
  atLeast(value: U32PredicateOperand): Predicate;
  /**
   * An upper bound, only on fields with one writer: a device class's own fields in its events and reactions, and the
   * game's fields in its events and request rules; in games with a partial or a full root.
   */
  atMost(value: U32PredicateOperand): Predicate;
  /** Equal to `value`; only on a number field, physical ones included, of the device class whose rule tests it, as `atMost`. */
  is(value: U32PredicateOperand): Predicate;
  /** Not equal to `value`; as `is`, but not of a physical field. */
  isNot(value: U32PredicateOperand): Predicate;
}
/**
 * A number field's writes. In a rule, a result past the declared bounds stops at them, local and global fields alike.
 * In a transaction's halves (docs/rules.md#transactions), `set`, `add` and `subtract` past the bounds refuse the trade;
 * `addClamped` and `subtractClamped` stop at them there too. Any write that eats into the units or the room open
 * transactions hold back fails the action.
 */
export interface U32Field<S extends FieldScope = FieldScope> extends ReadableU32Field, Scoped<S> {
  set(value: U32Operand): Action;
  add(value: U32Operand): Action;
  subtract(value: U32Operand): Action;
  /** Subtracts, but stops at the declared minimum, in a transaction's halves too. */
  subtractClamped(value: U32Operand): Action;
  /** Adds, but stops at the declared maximum, in a transaction's halves too. */
  addClamped(value: U32Operand): Action;
}
/**
 * A device's 6-byte id (docs/state.md), or none. It is compared only for equality: no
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
/** Elements packed from index 0: the size counts them up to the first empty slot (docs/state.md). */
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
/** A `log` (docs/state.md#log): records, each field of its record tested as a container element is. */
export interface LogField<F> extends Scoped<"local"> {
  size(): ReadableU32Field & Captured<number>;
  /** Record `index`, a literal below the capacity. */
  at(index: number): RecordElement<F>;
  last(): RecordElement<F>;
  /** Appends a record, every field but its time, which is the event's game time; a full log drops its oldest. */
  append(record: { readonly [K in keyof F as F[K] extends TimeCodec ? never : K]:
    F[K] extends OneOfCodec<infer L> ? KeyOperand<L> : U32Operand }): Action;
  pop(): Action;
  clear(): Action;
}
/** A record of a log: its fields, each an element value. A read past the log's size fails the condition. */
export type RecordElement<F> = { readonly [K in keyof F]: ElementValue };
export interface ArrayField<T> extends ContainerField<T> {
  set(index: number, value: ElementOperand<T>): Action;
}
/** The device an event runs on. */
export declare const self: { readonly id: Captured<DeviceId> };
/**
 * A device's own Flag: a number from 0 to 1 that `raise` sets to 1. Rules test it as a number, neighbors and invariants read
 * it; a screen reads true or false.
 */
export interface FlagField<S extends FieldScope = FieldScope> extends ReadableField<boolean>, Scoped<S> {
  raise(): Action;
  atLeast(value: U32PredicateOperand): Predicate;
  atMost(value: U32PredicateOperand): Predicate;
  is(value: U32PredicateOperand): Predicate;
  isNot(value: U32PredicateOperand): Predicate;
}
/** A device's own Sum: a number from 0 up that `add` raises, stopping at 4294967295; tested and read as a number. */
export interface CounterField<S extends FieldScope = FieldScope> extends ReadableU32Field, Scoped<S> {
  add(amount: U32Operand): Action;
}
/**
 * A value of the game (docs/state.md): any device's event may change it, and reads what its device knows of it. A
 * screen reads `game.state.global.<name>`. With a partial root, only `atLeast` tests it.
 */
export interface SharedField {
  atLeast(value: U32PredicateOperand): Predicate;
  atMost(value: U32PredicateOperand): Predicate;
}
/** True, for good, once raised. */
export interface SharedFlagField extends SharedField { raise(): Action }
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
/** A value's type: what it holds and how it changes. Its group in `state` says who sees it. */
export interface Codec<T> { readonly [codecBrand]: T }
export type FieldScope = "local" | "neighborhood" | "global";
/** The type of a value only the game has; its handle is an `F`. */
export interface SharedValueCodec<F extends SharedField> extends Codec<number> { readonly field: F }
/** An entry for each of names `L`, each with fields `F`. */
export interface KeyedCodec<F extends EntryCodecs, L extends Names> extends Codec<number> { readonly kind: "keyed"; readonly fields: F; readonly names: L }
/** `count` entries, each with fields `F`. */
export interface IndexedCodec<F extends EntryCodecs> extends Codec<number> { readonly kind: "indexed"; readonly fields: F }
/** The fields of an entry: values of the game. */
export type EntryCodecs = Readonly<Record<string, FlagCodec | SumCodec | SharedValueCodec<any>>>;
export interface NumberCodec extends Codec<number> { readonly kind: "number" }
/** One of names `L`: its place among them, from 0, which the build names (docs/state.md). */
export interface OneOfCodec<L extends Names> extends Codec<Key<L>> { readonly kind: "oneOf"; readonly names: L }
export interface DeviceCodec extends Codec<DeviceId> { readonly kind: "device" }
/** A container (docs/state.md) of elements of type `T`. */
export interface ContainerCodec<K extends "ring" | "stack" | "array", T> extends Codec<readonly T[]> { readonly kind: K }
/**
 * A container element: a number in `min`..`max` (`min` 0 by default) stored in `bits` bits, at most 32, by default the
 * fewest that hold `max`. Its all-ones value marks an empty slot, so `max` stays below it. Or `device()`, a device
 * id of 48 bits.
 */
export interface ElementRange {
  readonly min?: number;
  readonly max?: number;
  readonly bits?: number;
}
export interface FlagCodec extends Codec<boolean> { readonly kind: "flag" }
export interface SumCodec extends Codec<number> { readonly kind: "sum" }
export type CodecMap = Readonly<Record<string, Codec<unknown>>>;
/** What any device's group may hold. */
type OwnCodec = NumberCodec | OneOfCodec<any> | FlagCodec | SumCodec | DeviceCodec;
/** A class's state, in groups by who sees it (docs/state.md). One name is in one group. */
export interface StateGroups {
  /** Its device. */
  readonly local?: Readonly<Record<string, OwnCodec | ContainerCodec<any, any> | LogCodec<any>>>;
  /** Devices near it too. */
  readonly neighborhood?: Readonly<Record<string, OwnCodec>>;
  /** The whole game. With a full root. */
  readonly global?: Readonly<Record<string, OwnCodec>>;
}
/** The state of the game (docs/state.md). */
export interface GameStateGroups {
  /** The root. */
  readonly local?: Readonly<Record<string, OwnCodec | ContainerCodec<any, any> | LogCodec<any>>>;
  /** The whole game; any device changes it. */
  readonly global?: Readonly<Record<string, FlagCodec | SumCodec | SharedValueCodec<any> | KeyedCodec<any, any> | IndexedCodec<any>>>;
}
type AnyGroups = StateGroups | GameStateGroups;
/** The codecs of group `G`, or none. */
type Group<S extends AnyGroups, G extends FieldScope> = S extends { readonly [K in G]: infer M extends CodecMap } ? M : Record<never, never>;
/** The codecs of all groups by name. */
type AllGroups<S extends AnyGroups> = { readonly [G in keyof S]: (codecs: S[G]) => void }[keyof S] extends (codecs: infer M) => void ? M : never;
export type TypeOf<C extends Codec<unknown>> = C extends Codec<infer T> ? T : never;
type Handle<C, G extends FieldScope> =
  C extends FlagCodec ? FlagField<G>
  : C extends SumCodec ? CounterField<G>
  : C extends DeviceCodec ? DeviceField<G>
  : C extends OneOfCodec<infer L> ? OneOfField<L, G>
  : C extends LogCodec<infer F> ? LogField<F>
  : C extends ContainerCodec<"ring" | "stack", infer T> ? ListField<T>
  : C extends ContainerCodec<"array", infer T> ? ArrayField<T> : U32Field<G>;
/** A class's fields in their groups: `player.state.local.hp`. */
export type StateHandles<S extends AnyGroups> = {
  readonly [G in keyof S & FieldScope]: { readonly [K in keyof S[G]]: Handle<S[G][K], G> };
};
/** The game's values by name: `game.state.global.hp`. */
type SharedHandle<C> = C extends SharedValueCodec<infer F> ? F
  : C extends KeyedCodec<infer E, infer L> ? KeyedHandle<E, L>
  : C extends IndexedCodec<infer E> ? IndexedHandle<E>
  : C extends FlagCodec ? SharedFlagField : SumField;
/** An entry's fields: `teams.get(team).points`. */
export type EntryHandles<F extends EntryCodecs> = { readonly [K in keyof F]: SharedHandle<F[K]> };
/** A `keyed` value: `get` an entry, or for literal names one by its name, `teams.red`. */
export type KeyedHandle<F extends EntryCodecs, L extends Names> = { get(key: KeyOperand<L>): EntryHandles<F> }
  & (L extends readonly string[] ? { readonly [N in L[number]]: EntryHandles<F> } : Record<never, never>);
/** An `indexed` value: `bases.get(2)`, or by a param or value of at most its fewest entries less one. */
export interface IndexedHandle<F extends EntryCodecs> { get(index: U32Operand): EntryHandles<F> }
export type GameStateHandles<S extends GameStateGroups> = StateHandles<LocalGroup<S>> & {
  readonly global: { readonly [K in keyof Group<S, "global">]: SharedHandle<Group<S, "global">[K]> };
};
/** Only the group `local`: what the game's own rules and the root's screen see as theirs. */
type LocalGroup<S extends GameStateGroups> = S extends { readonly local: infer L extends NonNullable<GameStateGroups["local"]> } ? { readonly local: L } : Record<never, never>;
/**
 * What a class's or game's params may be: `setup.number` or `setup.Flag`, fixed when the session starts; `setup.random.u32`,
 * drawn then; `runtime.number` or `runtime.Flag`, which the organizer may change during it; or a number,
 * `literal.number(n)`, fixed at build.
 */
export type ParamMap = Readonly<Record<string, SetupValue<number> | SetupValue<boolean> | number>>;
export type ParamHandles<I extends ParamMap> = {
  readonly [K in keyof I]: I[K] extends number ? number : I[K] extends SetupValue<boolean> ? ReadableField<boolean>
    : I[K] extends SetupValue<Key<infer L>> ? KeyField<L> : ReadableU32Field;
};
/** The params' values: in a JS callback, and beside the state in an invariant. */
export type ParamValues<I extends ParamMap> = { readonly [K in keyof I]: I[K] extends SetupValue<boolean> ? boolean : number };
/** What `defineGame` takes: what the whole game shares. */
export interface GameDeclaration<I extends ParamMap, S extends GameStateGroups> {
  /** Values that every class, device and guest reads; the setup's game-wide values give them, not a row. */
  readonly params?: I;
  readonly state?: S;
}
/**
 * Declares the game itself: its params, its state, and its rules, which the root runs (docs/rules.md). At most one.
 * `export const game = defineGame({ state: { global: { alarms: Sum() } } })`, then `game.state.global.alarms.add(1)`.
 */
export declare function defineGame<const S extends GameStateGroups = Record<never, never>, const I extends ParamMap = Record<never, never>>(
  declaration: GameDeclaration<I, S>): Game<S, I> & GameTyping<I>;
/**
 * A part of a JS callback's state (docs/screens.md): a plain object of values, copied in before the call;
 * what the callback changed is written back after it. Each value keeps its field's kind: a number clamps to its
 * declared bounds, a Flag only raises, a Sum only grows (the difference is the class's contribution); one that
 * cannot be (lowering a Flag, writing a param, a field the part lacks) stops the game with the hard error Logic.
 * Containers keep their methods. A callback must not keep anything between calls: every device runs it alike.
 */
export type StateValues<S extends CodecMap> = {
  -readonly [K in keyof S as S[K] extends ContainerCodec<any, any> | LogCodec<any> | SharedValueCodec<any> ? never : K]:
    S[K] extends FlagCodec ? boolean : S[K] extends DeviceCodec ? DeviceId | 0 : number;
} & {
  readonly [K in keyof S as S[K] extends ContainerCodec<any, any> | LogCodec<any> ? K : never]:
    S[K] extends LogCodec<any> ? ListValues<number>
    : S[K] extends ContainerCodec<"ring" | "stack", infer T> ? ListValues<T>
    : S[K] extends ContainerCodec<"array", infer T> ? ArrayValues<T> : never;
};
/**
 * The state a callback may name: the class's own fields by scope, and its params. It changes only what it names. The
 * game's values are not here: the callback's `api` changes them.
 */
export type CallbackState<S extends AnyGroups, I extends ParamMap = Record<never, never>> = {
  readonly local: StateValues<Group<S, "local">>;
  readonly neighborhood: StateValues<Group<S, "neighborhood">>;
  readonly global: StateValues<Group<S, "global">>;
  readonly params: ParamValues<I>;
};
/** As `CallbackState`, for a guard, which changes nothing. */
export type CallbackReadState<S extends AnyGroups, I extends ParamMap = Record<never, never>> = {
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
export type NeighborValues<C> = { readonly neighbor: { readonly id: DeviceId; readonly state: C extends DeviceClass<infer S, any, any> ? NeighborNumbers<Group<S, "neighborhood">> : never } };
type NeighborNumbers<S extends CodecMap> = {
  readonly [K in keyof S as S[K] extends NumberCodec | DeviceCodec ? K : never]: S[K] extends DeviceCodec ? DeviceId : number };
/** A neighbor that left: only its id. */
export type LeftNeighbor = { readonly neighbor: { readonly id: DeviceId } };
/** A callback of class `C` whose event holds `E`. */
type ClassCallback<C, E> = C extends DeviceClass<infer S, infer I, infer P> ? Callback<S, I, E & CallbackReads<P>>
  : C extends Game<infer S, infer I> ? Callback<LocalGroup<S>, I, E> : never;
type ClassPredicate<C, E> = C extends DeviceClass<infer S, infer I, infer P> ? CallbackPredicate<S, I, E & CallbackReads<P>>
  : C extends Game<infer S, infer I> ? CallbackPredicate<LocalGroup<S>, I, E> : never;
/**
 * A callback's requests, `api.send.claim({ amount: 1 })`: a device class's events and reactions, under a partial root; or the
 * game's timeline events, `api.send.won({ by: 1 })`: the game's own events and request rules, once an event.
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
/** The game's Flags, `api.raise.alarm()`. */
export interface ApiRaise { readonly [field: string]: () => void }
/** The game's Max values, `api.max.best(value)`; a smaller value changes nothing. */
export interface ApiMax { readonly [field: string]: (value: number) => void }
/** The game's Sums and Bounded values, `api.add.total(amount)`. */
export interface ApiAdd { readonly [field: string]: (amount: number) => void }
/** The game's Bounded values, `api.subtract.hp(amount)`: an event's action, as every change of a value of the game under a full root. */
export interface ApiSubtract { readonly [value: string]: (amount: number) => void }
/** The game's Min values, `api.min.best(value)`. */
export interface ApiMin { readonly [value: string]: (value: number) => void }
/** The game's Latest values, `api.set.holder(value)`. */
export interface ApiSet { readonly [value: string]: (value: number) => void }
/**
 * The game's values with a partial root, `api.read.total()`: only in the game's own rules. On a device,
 * name `observe.global(field)` among the event's inputs, which records what it knew.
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
export type Callback<S extends AnyGroups, I extends ParamMap = Record<never, never>, E = CallbackEvent> =
  (parts: CallbackState<S, I> & E & { readonly api: CallbackApi }) => void;
/** What a guard's `api` has: it reads only. */
export type CallbackReadApi = Pick<CallbackApi, "read" | "self" | "time" | "counterpart">;
/** A JS callback as a guard: it reads the state before the event and writes nothing. */
export type CallbackPredicate<S extends AnyGroups, I extends ParamMap = Record<never, never>, E = CallbackEvent> =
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
  : B extends TimelineEvent<infer D> ? CallbackInputs<D> : B extends LastingPart<infer D> ? CallbackInputs<D & { readonly length: EventSpec<number> }>
  : B extends Request<infer D> ? CallbackInputs<D>
  : B extends Captures<infer M> ? CallbackInputs<M> : CallbackEvent;
/** A callback guard of class `C`. */
export type CallbackPredicateOf<C, B = undefined> = ClassPredicate<C, EventOf<B>>;
/**
 * A number's declared range, which also gives its width in the class's state: a u8 up to 255, a u16 up to 65,535, else a
 * u32, as is a number declared without one (docs/storage.md). A class's state holds at most 256 B.
 */
export interface NumberRange {
  readonly min: number;
  readonly max: number;
}
export type Initializer<T> = T | SetupValue<T>;

// The types of state (docs/state.md), in the groups of `state`.
export declare function number(range: NumberRange, initial: Initializer<number>): NumberCodec;
/** Starting from a setup value, the field's own name keys it: `number(setup.number({ min: 0, max: 9 }))`. */
export declare function number(initial?: Initializer<number>): NumberCodec;
export declare function Flag(initial?: Initializer<boolean>): FlagCodec;
/**
 * One of a list of names, a named state: `heading: oneOf(["up", "right", "down", "left"] as const, "right")`, or of a
 * list the setup gives, `winner: oneOf(teamNames)`. It starts at `initial`, else the first name. It holds the name's
 * place from 0 in as few bytes as a number of that range; the names stay in the build. Tested and set by name, not
 * computed with.
 */
export declare function oneOf<const L extends Names>(names: L, initial?: KeyOperand<L>): OneOfCodec<L>;
/** Only grows. */
export declare function Sum(initial?: Initializer<number>): SumCodec;
/** A device id, none at first. */
export declare function device(): DeviceCodec;
/**
 * Up to `capacity` elements (1 to 255), empty at first; appending to a full ring drops its oldest element. Only in
 * `local`; not in invariants or corrections (docs/state.md).
 */
export declare function ring(capacity: number, element: ElementRange): ContainerCodec<"ring", number>;
export declare function ring(capacity: number, element: DeviceCodec): ContainerCodec<"ring", DeviceId>;
/** Up to `capacity` elements, empty at first; appending to a full stack fails the action. Only in `local`. */
export declare function stack(capacity: number, element: ElementRange): ContainerCodec<"stack", number>;
export declare function stack(capacity: number, element: DeviceCodec): ContainerCodec<"stack", DeviceId>;
/**
 * Always `size` elements, each `fill` at first (the element's minimum by default); a device array's are none (0). Only
 * in `local`.
 */
export declare function array(size: number, element: ElementRange, fill?: number): ContainerCodec<"array", number>;
/**
 * Up to `capacity` records (1 to 255), a ring of them: appending to a full log drops its oldest. Each field is a number
 * up to its `max`, one of names (`oneOf(names)`) or a `time()`; together at most 32 bits. Only in `local`.
 * `visits: log(8, { where: oneOf(routers), when: time(), load: { max: 6 } })` (docs/state.md#log).
 */
export declare function log<const F extends RecordFields>(capacity: number, fields: F): LogCodec<F>;
/** A record's game time in whole seconds, up to 65,535 (18 h); the event that appends the record stamps it. */
export declare function time(): TimeCodec;
export interface TimeCodec { readonly kind: "time" }
/** The fields of a log's record. */
export type RecordFields = Readonly<Record<string, { readonly max: number } | OneOfCodec<any> | TimeCodec>>;
export interface LogCodec<F extends RecordFields> extends Codec<readonly number[]> { readonly kind: "log"; readonly fields: F }
export declare function array(size: number, element: DeviceCodec): ContainerCodec<"array", DeviceId>;
// Only in the game's `global`: many devices change one.
export declare function Bounded(range: NumberRange, initial?: number): SharedValueCodec<BoundedField>;
/** The largest value given. */
export declare function Max(range: NumberRange, initial?: Initializer<number>): SharedValueCodec<SharedMaxField>;
/** It starts at the range's `max`. */
export declare function Min(range: NumberRange, initial?: number): SharedValueCodec<SharedMinField>;
export declare function Latest(range: NumberRange, initial?: number): SharedValueCodec<LatestField>;
/**
 * An entry for each of `names`, each with `fields`, at most 16: `keyed({ points: Sum() }, ["red", "blue"])`, read as
 * `teams.red.points` or `teams.get(player.params.team).points`.
 */
export declare function keyed<const F extends EntryCodecs, const L extends Names>(fields: F, names: L): KeyedCodec<F, L>;
/**
 * `count` entries, each with `fields`: a number, or a `setup.number({ min, max })` the setup gives, at most 16. Read as
 * `bases.get(2).taken`.
 */
export declare function indexed<const F extends EntryCodecs>(fields: F, options: { readonly count: number | SetupValue<number> }): IndexedCodec<F>;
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
export interface DeviceClassDefinition<I extends ParamMap, S extends StateGroups, P extends CodecMap> {
  readonly name: string;
  /** Its devices carry no radio (cards are the one kind so far): a host runs it during a visit, against the state the
   * guest carries. Its hosts are the classes with an `onEnter` between them, either way; the build prints them. */
  readonly guest?: boolean;
  /** Values fixed for the run or the build: `setup.number(...)`, `setup.Flag()`, `literal.number(n)`. */
  readonly params?: I;
  /** Physical state its events may read (games with a partial root); a guest class has none. */
  readonly physical?: P;
  readonly state?: S;
}
/** Declares a device class: `const player = deviceClass({ name: "player", state: { local: { hp: number(10) } } })`. */
export declare function deviceClass<const S extends StateGroups = Record<never, never>, const I extends ParamMap = Record<never, never>,
  const P extends CodecMap = Record<never, never>, const N extends string = string, const G extends boolean = false>(
  definition: DeviceClassDefinition<I, S, P> & { readonly name: N; readonly guest?: G }): DeviceClass<S, I, P> & ClassTyping<N, G, I>;
/**
 * The kind of root the game runs with; `"full"` when not given. A partial root is a full root with features turned off: under
 * `"partial"` the build refuses each feature that needs a full root and names it (GAME1011). The build never chooses the kind itself.
 */
export type RootRequirement = "partial" | "full";
/**
 * Who may change a device's own state in a game with a full root (docs/state.md). `"pausedCorrectionsOnly"`, the
 * default: every field has one writer, its own device, and an event applies once, on the device. Only its tests of values
 * of the game are judged again by the root, and a merge changes values of the game only. The organizer corrects a device
 * only while the game is paused.
 * `"liveCorrections"`: the same, but an event with a merge, and its merge, may also change the class's own fields; when
 * the merge applies, the root sends those changes to the device. The organizer corrects a device at any time
 * (docs/full-root.md). A game with a partial root has only `"pausedCorrectionsOnly"`.
 */
export type Corrections = "pausedCorrectionsOnly" | "liveCorrections";
/**
 * What a device that hears a timeline entry late, a pause or a timeline event, does with it
 * (docs/sessions.md#late-entries). `"now"`: it takes it when it hears it; what it did meanwhile counts. The default.
 * `"atItsTime"`: it plays its own events again as if it had heard the entry at its time: those in a pause, and those
 * that no longer apply, are undone; what involved another device, a card or the root stays. `"atItsTimeIfAlone"`: so,
 * unless something in between involved another; then `"now"`.
 */
export type Late = "now" | "atItsTimeIfAlone" | "atItsTime";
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
   * type says it (docs/cards.md). A guest is a card, so it needs a host that hosts "nfc".
   */
  readonly hosts?: readonly "nfc"[];
}
// Game invariants (docs/rules.md): checked by a full root over every device's state, as warnings to the organizer;
// never refusing anything. Under a partial root the build warns (GAME1017) and leaves them out.
declare const invariantCheckBrand: unique symbol;
declare const gameInvariantBrand: unique symbol;
/**
 * A class's state as an invariant reads it: every number, Flag (0 or 1), Sum and device id field (0 when none), as a
 * number, and for the game its values. Its setup values (`params`) are read the same way, beside it.
 */
export type InvariantState<S extends AnyGroups> = InvariantNumbers<AllGroups<S>>;
type InvariantNumbers<S> = {
  readonly [K in keyof S as S[K] extends NumberCodec | FlagCodec | SumCodec | DeviceCodec | SharedValueCodec<any> ? K : never]: number;
};
type GameInvariantState<S extends GameStateGroups> = InvariantNumbers<Group<S, "local">> & {
  readonly [K in keyof Group<S, "global">]: number;
};
/** One device as a game-wide invariant reads it. */
export interface InvariantDevice {
  readonly id: DeviceId;
  readonly state: Readonly<Record<string, number>>;
}
/**
 * The whole game as a game-wide invariant reads it: by class name, every device of the run, and the game itself
 * as `game`, each with its fields as the device shows them and its setup values (guest classes have none on the root).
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
/** A number or device id field of a resident class's state, a value of the game, or a number of its setup values, as an aggregate takes it. */
export type InvariantField = U32Field | DeviceField | ReadableU32Field | SharedField;
/** The sum of the fields over every device of each field's class. */
export declare function total(...fields: readonly InvariantField[]): Aggregate;
/** The largest value of the field over every device of its class; 0 with none. */
export declare function highest(field: InvariantField): Aggregate;
/** The smallest value of the field over every device of its class; 0 with none. */
export declare function lowest(field: InvariantField): Aggregate;
/** How many devices of the class the run has; not of a guest class. */
export declare function count(cls: DeviceClass<any, any, any>): Aggregate;
/**
 * Escrow: exactly one device of the field's class holds it (a value other than 0, a device id present). The build checks
 * that one can at the start, and that only a transaction passes it (docs/rules.md#invariants).
 */
export declare function exactlyOne(field: InvariantField): InvariantCheck;
/**
 * Escrow: the fields' sum over the devices equals its sum over their starting states. The build checks that no rule of
 * one device changes it, and that each transaction's halves move as much (docs/rules.md#invariants).
 */
export declare function conserved(...fields: readonly InvariantField[]): InvariantCheck;
/** A named game invariant, for `definePackage({ invariants })`. */
export interface GameInvariant { readonly [gameInvariantBrand]: true }
/**
 * A game-wide invariant: a predefined check, or a function of the whole game. The function may use only its
 * parameter, its own variables and the library mQuickJS provides; it is lowered to ES5 syntax and runs on the root.
 */
export declare function invariant(name: string, check: InvariantCheck | ((game: InvariantGame) => boolean)): GameInvariant;

/** What the game consists of, and its settings (docs/rules.md). Every game may be paused. */
export declare function definePackage<const C extends readonly unknown[]>(definition: {
  readonly root?: RootRequirement;
  readonly corrections?: Corrections;
  /** What a device that hears a pause late does: `{ pause: "now" }` unless said (docs/sessions.md#late-entries). */
  readonly late?: { readonly pause?: Late };
  readonly classes: C;
  readonly adapters?: AdapterPaths;
  readonly neighborhood?: NeighborhoodOptions;
  readonly deviceTypes?: Readonly<Record<string, DeviceTypeBudget>>;
  /** How many hours a session is expected to last, 1 to 255 (default 8); a full root checks its journal against it. */
  readonly expectedHours?: number;
  /** How long after its event a merge marked "auto" applies by itself: `minutes(2)` unless said (docs/state.md). */
  readonly autoMergeAfter?: number;
  /** Game-wide invariants, each named once in the package. */
  readonly invariants?: readonly GameInvariant[];
  /** What the root does, and when, by itself: starts, pauses, provisioning and timeline events (docs/rules.md#schedule). */
  readonly schedule?: readonly ScheduleStep[];
}): {
  readonly root?: RootRequirement;
  readonly corrections?: Corrections; readonly late?: { readonly pause?: Late };
  readonly classes: C; readonly adapters?: AdapterPaths; readonly neighborhood?: NeighborhoodOptions;
  readonly deviceTypes?: Readonly<Record<string, DeviceTypeBudget>>; readonly expectedHours?: number;
  readonly autoMergeAfter?: number; readonly invariants?: readonly GameInvariant[]; readonly schedule?: readonly ScheduleStep[];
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
/**
 * The class an adapter of `C` serves: `C` itself, a class or the game, or the first of `[class, game]`, which an adapter
 * that reads the game's values names (`defineAdapter<[typeof station, typeof game]>`).
 */
export type AdapterClassOf<C> = C extends readonly [infer K, unknown] ? K : C;
/** The game whose values an adapter of `C` reads: the second of `[class, game]`, or `C` if it is the game; a guest's none. */
type AdapterGameOf<C> = C extends readonly [infer K, infer G]
  ? [K extends { readonly [classTypingBrand]?: infer B } ? NonNullable<B> : never] extends [{ readonly guest: true }] ? never : G
  : C;
/**
 * The class's params; not those the build fixes, which an adapter that needs one imports from where the game names it.
 * A `setup.key` param of setup names also has its name (`AdapterKey`).
 */
export type AdapterParams<C> = C extends { readonly params: infer H } ? AdapterParamValues<H> : never;
type AdapterParamValues<H> = {
  readonly [K in keyof H as H[K] extends ReadableField<any> ? K : never]: H[K] extends KeyField<SetupNames> ? AdapterKey
    : AdapterValue<H[K] extends ReadableField<infer T> ? T : never>;
};
/** A `setup.key` param of a list of setup names: its place in the list, and `name()`, its name in the setup's list. */
export interface AdapterKey extends AdapterValue<number> {
  name(): string;
}
/**
 * The device's state in the groups and with the names of the rules (docs/screens.md): the class's own `local`,
 * `neighborhood` and `global` state, its Flags as booleans and its Sums as this device knows them; and in `global` the
 * game's values, if the adapter names the game. The root's adapter, the game's, has the game's `local` and `global`.
 */
export type AdapterState<C> = AdapterGroups<AdapterClassOf<C>> & AdapterGameState<AdapterGameOf<C>>;
type AdapterGroups<C> = C extends DeviceClass<infer S, any, any>
  ? { readonly [G in keyof S & FieldScope]: AdapterValues<S[G]> }
  : C extends Game<infer S, any> ? { readonly [G in keyof S & "local"]: AdapterValues<S[G]> } : Record<never, never>;
type AdapterGameState<G> = [G] extends [Game<infer S, any>]
  ? S extends { readonly global: infer M } ? { readonly global: AdapterShared<M> } : Record<never, never>
  : Record<never, never>;
type AdapterValues<S> = {
  readonly [K in keyof S as S[K] extends SharedValueCodec<any> | KeyedCodec<any, any> | IndexedCodec<any> ? never : K]:
    S[K] extends ContainerCodec<any, any> ? AdapterContainer : S[K] extends FlagCodec ? AdapterValue<boolean> : AdapterValue<number>;
};
/**
 * The game's values as this device shows them: a number each, a Flag a boolean, true once raised, as the class's own;
 * and the entries of a `keyed` or `indexed` value.
 */
export type AdapterShared<M> = {
  readonly [K in keyof M]: M[K] extends KeyedCodec<infer F, infer L> ? AdapterKeyed<F, L>
    : M[K] extends IndexedCodec<infer F> ? AdapterIndexed<F> : AdapterSharedValue<M[K]>;
};
/** A value of the game, or a field of its entry: a Flag reads as a boolean, any other as a number. */
type AdapterSharedValue<C> = C extends FlagCodec | SharedValueCodec<SharedFlagField> ? AdapterValue<boolean> : AdapterValue<number>;
/** An entry's fields: `teams.get(0).points.get()`. */
export type AdapterEntry<F> = { readonly [K in keyof F]: AdapterSharedValue<F[K]> };
/** An entry as `entries()` lists it: its name (an `indexed` one's is its index), its place from 0, its fields. */
export interface AdapterEntryItem<F> {
  readonly name: string;
  readonly index: number;
  readonly value: AdapterEntry<F>;
}
/** An `indexed` value: `bases.get(2)`, and `entries()`, each entry in order. */
export interface AdapterIndexed<F> {
  get(index: number): AdapterEntry<F>;
  entries(): AdapterEntryItem<F>[];
}
/**
 * A `keyed` value: `get` an entry by its place or its name, and `entries()`, each in order with its name, the setup's for
 * a list of setup names; for fixed names, also `teams.red`. A key past the entries stops the game with `Logic`.
 */
export type AdapterKeyed<F, L> = {
  get(key: number | (L extends readonly string[] ? L[number] : string)): AdapterEntry<F>;
  entries(): AdapterEntryItem<F>[];
} & (L extends readonly string[] ? { readonly [N in L[number]]: AdapterEntry<F> } : Record<never, never>);
/** A container as a device adapter reads it, without allocating: `at` and `last` past its size are undefined. */
export interface AdapterContainer {
  size(): number;
  at(index: number): number | undefined;
  last(): number | undefined;
  has(value: number): boolean;
}
export interface AdapterGame<C> {
  readonly events: AdapterEvents;
  readonly params: AdapterParams<AdapterClassOf<C>>;
  /** The device's state, typed and grouped as the game declares it (`AdapterState`): `game.state.global.alarm.get()`. */
  readonly state: AdapterState<C>;
  /**
   * Game time in ms: how long the run has been running, by the timeline this device knows.
   * Read-only and not replicated; rules see only the game time their event recorded.
   */
  readonly time: AdapterValue<number>;
  /**
   * Game time in ms left until a pause the organizer scheduled stops the run, by the timeline this device knows; undefined
   * while none is scheduled (docs/screens.md). For a countdown on the screen; not replicated.
   */
  readonly left: AdapterValue<number | undefined>;
  /**
   * The game time at which this class's timer `timer` ends, from the rules' own record of it, or undefined
   * while it is not running (docs/rules.md).
   */
  scheduled(timer: string): AdapterValue<number | undefined>;
  /**
   * Whether local input is refused: loaded but not started, paused, or a root that restarted and has not yet paused
   * again. The device adapter decides how a paused game looks; a change renders as "changed".
   */
  readonly paused: AdapterValue<boolean>;
  /** Whether the organizer prepares the game (docs/sessions.md#provisioning): what a host shows a card to prepare. */
  readonly provisioning: AdapterValue<boolean>;
  /** The guest on a host's reader, as the hardware reports it and the last visit read it; undefined while none is. */
  readonly guest: AdapterValue<Guest | undefined>;
  /**
   * The game's lasting timeline events by name, as this device applied them (docs/sessions.md#lasting-events):
   * `game.lasting.disaster.active({ district: 1 })`. A guest has none.
   */
  readonly lasting: Readonly<Record<string, AdapterLasting>>;
}
/** A lasting timeline event as a device adapter reads it. */
export interface AdapterLasting {
  /** Whether one is underway on this device, of those whose data equal `where`'s. */
  active(where?: Readonly<Record<string, number>>): boolean;
}
/** A guest on a host's reader: its kind, its card id once the host read it, and why the host refused it, if it did. */
export interface Guest {
  readonly type: GuestType;
  /** The card's id: its UID's six serial bytes, a 48-bit number. */
  readonly id?: DeviceId;
  readonly refused?: GuestRefusal;
}
/**
 * Why a render runs, one kind per happening, each with its fields: the frame it asked for came due (`"frame"`); what it
 * reads changed (`"changed"`: the run, the pause, provisioning, the guest, its state, or an input since the last); a
 * trade this device started failed, changing nothing (`"tradeFailed"`: the event that started it, and why); a visit to
 * this host finished and its guest may leave (`"guestDone"`, once per visit).
 */
export type RenderEvent =
  | { readonly kind: "frame" }
  | { readonly kind: "changed" }
  | { readonly kind: "tradeFailed"; readonly trade: string; readonly failure: TradeFailure }
  | { readonly kind: "guestDone"; readonly guest: Guest };
/**
 * What a render keeps between frames, `ctx`: when a flash ends, a blink's phase, a menu's cursor. The adapter's
 * `context` declares its keys and what they start as, numbers, booleans and strings of at most 32 bytes; each run starts
 * from a fresh copy. The build refuses a key the context lacks, and a value of another kind. Never sent, journaled or
 * replayed; the game's rules never see it.
 */
export interface AdapterContext {
  [key: string]: any;
}
/** The context's keys and what they start as. */
export type ContextDeclaration = { readonly [key: string]: number | boolean | string };
/** A colour of a board's LEDs or panel: 0xrrggbb. */
export type Colour = number;
/** What every device type can show: one line of text. Studio's simulator and `tet test` keep it as `shown`. */
export interface TextApi {
  /** The device's text: on the RG box its screen's body; on a board without a screen, printed on its console. */
  text(text: string): void;
}
/** A button of the RG box, from left to right. */
export type RgBoxButton = "primary" | "secondary" | "back";
/** The sounds the RG box and the Logic boards have of their own. */
export type BoardSound = "accept" | "beep" | "drop" | "error" | "points";
/** The RG box's screen and sounds (docs/screens.md#the-rg-box). */
export interface RgBoxApi extends TextApi {
  readonly screen: {
    /** At most 80 bytes; longer is cut. */
    title(text: string): void;
    /** At most 2048 bytes; it scrolls. */
    body(text: string): void;
    /** At most 24 bytes; an empty label hides the button; enabled unless `enabled` is false. */
    button(slot: RgBoxButton, label: string, enabled?: boolean): void;
    /** A panel over the main one, whose buttons take the place of the main panel's until it is closed. */
    popup(title: string, body: string): void;
    popupButton(slot: RgBoxButton, label: string, enabled?: boolean): void;
    closePopup(): void;
    /** The bar on top: a label of at most 12 bytes in place of the device's name, a countdown in place of the clock. */
    status(label: string, countdownSeconds?: number): void;
    /** No title, body, buttons or popup. */
    clear(): void;
  };
  /** Plays one of the box's own sounds once. */
  playSound(name: BoardSound): void;
}
/** The semaphore's 12 LEDs, LED 0 first (docs/screens.md#the-semaphore). */
export interface SemaphoreApi extends TextApi {
  readonly leds: { set(index: number, colour: Colour): void; fill(colour: Colour): void };
}
/** A Logic board's two LED strips and its buzzer (docs/screens.md#the-logic-boards). */
export interface LogicApi extends TextApi {
  /** The 10×10: column `x` from the left, row `y` from the top, 0 to 9. */
  readonly display: { set(x: number, y: number, colour: Colour): void; fill(colour: Colour): void };
  /** The 5 LEDs on top, `index` from the left. */
  readonly status: { set(index: number, colour: Colour): void; fill(colour: Colour): void };
  /** Holds a tone of 50 to 10000 Hz until the next, 0 none; `volume` 0 to 100, 100 when left out. */
  readonly buzzer: { setTone(hz: number, volume?: number): void };
  /** Plays one of the board's own sounds once, over the tone held. */
  playSound(name: BoardSound): void;
}
/** The RoboDeck's 64×64 panel, at most 16 colours at once (docs/screens.md#the-robodeck). */
export interface RoboDeckApi extends TextApi {
  readonly panel: {
    set(x: number, y: number, colour: Colour): void;
    rect(x: number, y: number, w: number, h: number, colour: Colour): void;
    fill(colour: Colour): void;
  };
}
/** Each device type's render API, by the device type or family. */
export interface DeviceApis {
  readonly "logic": LogicApi;
  readonly "logic-v2.0": LogicApi;
  readonly "logic-v2.1": LogicApi;
  readonly "rg_box": RgBoxApi;
  readonly "semaphore": SemaphoreApi;
  readonly "s3-root": TextApi;
  readonly "robodeck": RoboDeckApi;
}
/** The render API of device type `T`, the text alone for an adapter that names none. */
// [T] extends [undefined] first: without strictNullChecks undefined extends every type, and a bare T would pick
// DeviceApis[undefined], unknown.
export type RenderApi<T> = [T] extends [undefined] ? TextApi : T extends keyof DeviceApis ? DeviceApis[T] : TextApi;
/**
 * A device adapter: what each hardware event makes, and the render, which calls its device type's API to set what the
 * device shows and plays.
 */
export interface Adapter<C = unknown, T extends DeviceType | undefined = undefined> {
  /**
   * What each hardware event makes, by its name: `on: { button: () => game.events.fire() }`. A handler returns a game
   * event, or undefined for none; a hardware event not named here is ignored, and the build refuses one that the repo's own
   * device type lacks. `now` is the device's local clock in ms,
   * a hardware value that differs between devices. `parameters` are the hardware event's, by the names its device type
   * gives them, such as a Logic chord's `buttons`; the build refuses a name the event lacks. With `T`, a device type or
   * family of `DeviceEvents`, handlers are typed by its events. For a guest class, the device adapter runs on the host
   * during a visit and `host` is the host's MAC as a device id. Last comes `ctx`, the render's own values, which a
   * handler may change too: a button that moves a menu's cursor.
   */
  readonly on: AdapterHandlers<C, T>;
  /** Replaced by `on`. */
  readonly input?: never;
  /** What `ctx` starts as in each run (`AdapterContext`). */
  readonly context?: ContextDeclaration;
  /**
   * Presentation only: sets what the device shows and plays through `api`, its device type's (`RenderApi`), from what
   * it reads of `game`. `event` says why it runs, `ctx` is its own values between frames, and `dt` the ms since its last
   * render. Each call sets a part, and what it does not set stays. Returns the ms until it wants its next frame, at
   * least 20, or nothing to wait for an event. Game rules never see any of it.
   */
  render(event: RenderEvent, api: RenderApi<T>, ctx: AdapterContext, dt: number): number | undefined | void;
  /** Replaced by `render`, which reads `game.provisioning`. */
  readonly provisioning?: never;
}
/** A hardware event's parameters, by the names its device type gives them; `{}` for an event without any. */
export interface EventParameters {
  readonly [name: string]: number;
}
/** What a handler returns: a game event, or nothing. */
export type AdapterResult = AdapterInput | undefined | void;
/** The handlers of `Adapter.on`: a guest class's get its host, a device class's its hardware event's parameters. */
export type AdapterHandlers<C, T extends DeviceType | undefined> =
  [AdapterClassOf<C> extends { readonly [classTypingBrand]?: infer B } ? NonNullable<B> : never] extends [{ readonly guest: true }]
    ? { readonly [event: string]: (now: number, host: DeviceId | undefined, ctx: AdapterContext) => AdapterResult }
    : [T] extends [undefined] ? { readonly [event: string]: (now: number, parameters: EventParameters, ctx: AdapterContext) => AdapterResult }
    : T extends DeviceType ? { readonly [E in keyof DeviceEvents[T]]?: (now: number, parameters: DeviceEvents[T][E], ctx: AdapterContext) => AdapterResult }
    : { readonly [event: string]: (now: number, parameters: EventParameters, ctx: AdapterContext) => AdapterResult };
/** A device type or family whose hardware events the build knows. */
export type DeviceType = keyof DeviceEvents;
// device events: from deviceEventsDeclaration() in ts/analysis/device-types.ts; do not edit by hand.
type DeviceEvents0 = {
  readonly left_up_pressed: {};
  readonly left_up_released: {};
  readonly left_up_clicked: {};
  readonly left_up_double_clicked: {};
  readonly left_up_hold_started: {};
  readonly left_up_hold_ended: {};
  readonly left_down_pressed: {};
  readonly left_down_released: {};
  readonly left_down_clicked: {};
  readonly left_down_double_clicked: {};
  readonly left_down_hold_started: {};
  readonly left_down_hold_ended: {};
  readonly left_left_pressed: {};
  readonly left_left_released: {};
  readonly left_left_clicked: {};
  readonly left_left_double_clicked: {};
  readonly left_left_hold_started: {};
  readonly left_left_hold_ended: {};
  readonly left_right_pressed: {};
  readonly left_right_released: {};
  readonly left_right_clicked: {};
  readonly left_right_double_clicked: {};
  readonly left_right_hold_started: {};
  readonly left_right_hold_ended: {};
  readonly left_enter_pressed: {};
  readonly left_enter_released: {};
  readonly left_enter_clicked: {};
  readonly left_enter_double_clicked: {};
  readonly left_enter_hold_started: {};
  readonly left_enter_hold_ended: {};
  readonly right_up_pressed: {};
  readonly right_up_released: {};
  readonly right_up_clicked: {};
  readonly right_up_double_clicked: {};
  readonly right_up_hold_started: {};
  readonly right_up_hold_ended: {};
  readonly right_down_pressed: {};
  readonly right_down_released: {};
  readonly right_down_clicked: {};
  readonly right_down_double_clicked: {};
  readonly right_down_hold_started: {};
  readonly right_down_hold_ended: {};
  readonly right_left_pressed: {};
  readonly right_left_released: {};
  readonly right_left_clicked: {};
  readonly right_left_double_clicked: {};
  readonly right_left_hold_started: {};
  readonly right_left_hold_ended: {};
  readonly right_right_pressed: {};
  readonly right_right_released: {};
  readonly right_right_clicked: {};
  readonly right_right_double_clicked: {};
  readonly right_right_hold_started: {};
  readonly right_right_hold_ended: {};
  readonly right_enter_pressed: {};
  readonly right_enter_released: {};
  readonly right_enter_clicked: {};
  readonly right_enter_double_clicked: {};
  readonly right_enter_hold_started: {};
  readonly right_enter_hold_ended: {};
  readonly left_chord: { readonly buttons: number; };
  readonly right_chord: { readonly buttons: number; };
};
type DeviceEvents1 = {
  readonly tap: {};
  readonly light: {};
  readonly primary: {};
  readonly secondary: {};
  readonly back: {};
  readonly tick: {};
};
type DeviceEvents2 = {
  readonly tap: {};
  readonly light: {};
  readonly sw1_pressed: {};
  readonly sw1_released: {};
  readonly sw1_clicked: {};
  readonly sw1_double_clicked: {};
  readonly sw1_hold_started: {};
  readonly sw1_hold_ended: {};
  readonly sw2_pressed: {};
  readonly sw2_released: {};
  readonly sw2_clicked: {};
  readonly sw2_double_clicked: {};
  readonly sw2_hold_started: {};
  readonly sw2_hold_ended: {};
  readonly chord: { readonly buttons: number; };
};
type DeviceEvents3 = {
  readonly tap: {};
  readonly light: {};
};
type DeviceEvents4 = {
  readonly boot: {};
  readonly up_pressed: {};
  readonly up_released: {};
  readonly up_clicked: {};
  readonly up_double_clicked: {};
  readonly up_hold_started: {};
  readonly up_hold_ended: {};
  readonly down_pressed: {};
  readonly down_released: {};
  readonly down_clicked: {};
  readonly down_double_clicked: {};
  readonly down_hold_started: {};
  readonly down_hold_ended: {};
  readonly left_pressed: {};
  readonly left_released: {};
  readonly left_clicked: {};
  readonly left_double_clicked: {};
  readonly left_hold_started: {};
  readonly left_hold_ended: {};
  readonly right_pressed: {};
  readonly right_released: {};
  readonly right_clicked: {};
  readonly right_double_clicked: {};
  readonly right_hold_started: {};
  readonly right_hold_ended: {};
  readonly chord: { readonly buttons: number; };
};
/** The hardware events of the repo's device types and families, each with its parameters (ts/analysis/device-types.ts). */
export interface DeviceEvents {
  readonly "logic": DeviceEvents0;
  readonly "rg_box": DeviceEvents1;
  readonly "semaphore": DeviceEvents2;
  readonly "s3-root": DeviceEvents3;
  readonly "logic-v2.0": DeviceEvents0;
  readonly "logic-v2.1": DeviceEvents0;
  readonly "robodeck": DeviceEvents4;
}
// end of device events
/**
 * Why a trade this device started failed, changing nothing: the other side refused it (`"refused"`), its request's test
 * failed on the answer (`"declined"`), or no answer came in time (`"noAnswer"`, which `onPart` settles).
 */
export type TradeFailure = "refused" | "declined" | "noAnswer";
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
 * Register this class's device adapter, e.g. `defineAdapter<typeof player>(game => ({ ... }))`, or
 * `defineAdapter<typeof player, "logic">(...)` to type its handlers by the events of a device type or family. An adapter
 * that reads the game's values names the game after the class, `defineAdapter<[typeof player, typeof game]>`, so that
 * `game.state.global` has them. Import the class with `import type`; device adapters cannot run game declarations.
 * Device adapters are synchronous: async functions, generators, Promise and import() are rejected.
 */
export declare function defineAdapter<C, T extends DeviceType | undefined = undefined>(
  factory: (game: AdapterGame<C>) => Adapter<C, T>): void;
/**
 * A timeline event's data: named event inputs (`event.u32`, `event.list`). One timeline event must fit the session's timeline,
 * 1,357 bytes for the game's events (docs/sessions.md).
 */
export type TimelineEventDataMap = Readonly<Record<string, EventSpec<unknown>>>;
/** What a timeline event or request is sent with: one argument per name of its data. */
export type DataArguments<D extends TimelineEventDataMap> = { readonly [K in keyof D]: D[K] extends EventSpec<infer T> ? DataArgument<T> : never };
/** One argument per datum: an operand, or for a list an array of operands or a captured list of its length. */
export type DataArgument<T> = T extends readonly number[] ? readonly U32Operand[] | CapturedList<number>
  : T extends Key<infer L> ? KeyOperand<L> : U32Operand;
export interface TimelineEventOptions {
  /** Ask the verifier to prove that the root emits this timeline event at most once in a run. */
  readonly once?: boolean;
  /** What a device that hears it late does: `"now"` unless said (docs/sessions.md#late-entries). */
  readonly late?: Late;
}
/** A lasting timeline event's options (docs/sessions.md#lasting-events). */
export interface LastingEventOptions extends TimelineEventOptions {
  /**
   * How long it lasts in game time when a send gives no `length`: whole seconds, `seconds(30)`, at most 65,535 s. It is
   * active from its time to its end, which every device applies by its own clock.
   */
  readonly lasts: number;
}
export interface TimelineEventHandle { readonly [timelineEventBrand]: true }
/**
 * A timeline event type of the game: the root pushes each into the session's timeline, so every device receives every
 * timeline event, in the root's order and in order with its pauses. The build reports how many fit and warns of a type
 * the root may push without a proven bound (GAME1015).
 */
export interface TimelineEvent<D extends TimelineEventDataMap> extends TimelineEventHandle {
  /** The data as captures, for reactions (`on`). */
  readonly data: Captures<D>;
  /** Send it from one of the game's rules, at most one per event. */
  send(args: DataArguments<D>): Action;
}
/** A lasting timeline event's start or end, which a class reacts to: `cls.on(disaster.end, action)`. */
export interface LastingPart<D extends TimelineEventDataMap> extends TimelineEventHandle {
  readonly [lastingPartBrand]: D;
}
/** A lasting timeline event's data tests: each datum named equals its operand. */
export type LastingWhere<D extends TimelineEventDataMap> = { readonly [K in keyof D]?: DataArgument<D[K] extends EventSpec<infer T> ? T : never> };
/**
 * A lasting timeline event type of the game (docs/sessions.md#lasting-events): active from its time for its length in
 * game time, which its data carry in seconds (`length`, `lasts` unless a send gives it). The organizer ends one sooner
 * or makes it longer (`end <n>` on the root's console). Classes react to its `start` and its `end`, which each device
 * applies by its own clock, and test whether one is `active`.
 */
export interface LastingEvent<D extends TimelineEventDataMap> extends TimelineEventHandle {
  /** The data as captures, for reactions to its start and its end. */
  readonly data: Captures<D & { readonly length: EventSpec<number> }>;
  /** It starts: a reaction runs where the device applies it. */
  readonly start: LastingPart<D>;
  /** It ends, by the device's own clock: at its length, or as the organizer changed it. Each one ends once. */
  readonly end: LastingPart<D>;
  /** Send it from one of the game's rules or a schedule step; its `length` in seconds, `lasts` unless given. */
  send(args: DataArguments<D> & { readonly length?: U32Operand }): Action;
  /** Whether one is underway where the rule runs, of those whose data equal `where`'s. */
  active(where?: LastingWhere<D>): Predicate;
  /** Whether none is underway, of those whose data equal `where`'s. */
  inactive(where?: LastingWhere<D>): Predicate;
}
/** A request type of the game: a device's action sends it; it has no reply. */
export interface Request<D extends TimelineEventDataMap> {
  readonly [requestBrand]: true;
  /** The data as captures, for the root's rule (`on`). */
  readonly data: Captures<D>;
  send(args: DataArguments<D>): Action;
}
/**
 * Who applies a merge once the precondition turns out not to have held: the game itself, or the organizer, warned of it
 * or not (docs/rules.md).
 */
export type Application = "auto" | "manualHighSeverity" | "manualLowSeverity";
/** What a rule may be on: an event's name, its input, a timer, a timeline event or a request. */
export type RuleEvent = string | Timer | CaptureBinding | TimelineEvent<any> | LastingPart<any> | Request<any>;
/** What a JS callback of a rule on `E` finds besides its state. */
export type RuleParts<E, P extends CodecMap> = E extends string | Timer ? RuleReads<P>
  : E extends Request<infer D> ? CallbackInputs<D> : EventOf<E> & CallbackReads<P>;
/** A rule of `on` or `every`, whose conditions chain after it. */
export interface Rule<S extends AnyGroups, I extends ParamMap, E> {
  /**
   * What must hold when the event is made: otherwise it does not happen. The root tests its tests of values of the game
   * again when it hears late what happened before, and `merge` is what then happens instead, `[]` for nothing. Both the
   * action and the merge change only values of the game; under corrections `"liveCorrections"` also the class's own fields
   * (docs/rules.md). Without an `application`, `"manualHighSeverity"`.
   */
  precondition(test: Guard<CallbackPredicate<S, I, E>>, merge?: Handler<Callback<S, I, E>>, application?: Application): Rule<S, I, E>;
  /**
   * What must hold of values of the game right after the event's own changes: otherwise it does not happen. The rest is as a
   * precondition's. A rule with both has a merge for one, whose other then tests no value of the game.
   */
  postcondition(test: Guard<CallbackPredicate<S, I, E>>, merge?: Handler<Callback<S, I, E>>, application?: Application): Rule<S, I, E>;
}
declare const timerBrand: unique symbol;
/**
 * A class's timer: its event happens at its time, made by the device itself, with no inputs. If its rule is refused then,
 * the timer is spent: the rule does not run later, when its condition comes to hold.
 */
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
   * (docs/errors.md).
   */
  readonly maxMerge?: number;
}
/** What a device class and the game have alike. */
interface Rules<S extends AnyGroups, I extends ParamMap, P extends CodecMap> {
  readonly params: ParamHandles<I>;
  /**
   * `cls.on(event, action)`: what the class does when something happens, with its conditions chained after it
   * (docs/rules.md): `pack.on("fire", pack.state.charge.subtract(5)).precondition(pack.state.charge.atLeast(5))`.
   *
   * - `"fire"`: an event its device adapter makes (`game.events.fire()`). With values, declare an input first.
   *   The game's are the organizer's inputs: they run on the root against its own state and may send one timeline
   *   event. An action that branches with `guards` or `match` makes
   *   each arm an event of its own: the event runs the first arm that holds, and is refused if none does.
   * - an input, `cls.input("award", { team: event.u32(0, 1) })`: such an event with values, read as `award.team`.
   * - a timeline event: the class's reaction, one per timeline event. It tests only this class's fields and the data
   *   (`won.data.team`; no values of the game, no timers), may update this class's state and, with a partial root, the
   *   game's, send requests, and
   *   start this class's timers from the game time the device records with the timeline event.
   * - a timer, `cls.timer("ring")`, when its time comes.
   * - a request, on the game: its one rule, run for each in arrival order. It tests and changes the game's state, and
   *   sends at most one timeline event.
   */
  on<E extends RuleEvent>(event: E, action: Handler<Callback<S, I, RuleParts<E, P>>>): Rule<S, I, RuleParts<E, P>>;
  /**
   * An event of this class with values, for one `on`: `const award = cls.input("award", { team: event.u32(0, 1) })`. Its
   * adapter gives them in name order, `game.events.award(1)`; a rule reads them as `award.team`. Besides `event.u32`,
   * `event.list` and `event.device`, it may name draws (`random.u32`) and reads of other devices (`charger.near.max(...)`,
   * `observe.global(...)`), which a JS callback then finds among its `inputs`. At most 32 names and 64 scalars and
   * list elements. Values are recorded in name order, each at the width its range implies, at most 96 B; draws record nothing.
   */
  input<const M extends EventCaptureMap>(name: string, values: M): Captures<M>;
  /**
   * A periodic event the runtime makes at the exact game times `period`, 2·`period`, … of the session, with no drift.
   * `period` is a build-time constant of at least 100 ms, fixed in the game: not a param. Under a second apart, the build
   * warns of the journal records its firings take (docs/storage.md). A firing
   * whose precondition is false is not journaled and is tried again at the next period. It may bind a neighbor (`charger.near`), the
   * nearest at each firing. Nothing
   * fires while the run is paused, when game time stands still; periods that pass while the device is off are not
   * made up: it fires next at the first period after it boots. A tick that binds a class owns the pair, as `onEnter`
   * does. An action that branches with `guards` or `match` fires its first arm that holds, each arm an event of its
   * own; a firing where none holds is not journaled. The game's ticks run on the root, against its state, and bind no
   * neighbor.
   */
  every(period: number, action: Handler<Callback<S, I, RuleReads<P>>>, options?: TickOptions): Rule<S, I, RuleReads<P>>;
  /**
   * Declare a timer of this class, whose `on` says what happens when its time comes
   * (docs/rules.md): `const ring = player.timer("ring"); player.on(ring, action);`.
   */
  timer(name: string): Timer;
}
/**
 * The game, as `defineGame` declares it. The root runs its rules; its `local` state is the root's alone, its `global`
 * state the whole game's. Its adapters are those of the class `game`.
 */
export interface Game<S extends GameStateGroups, I extends ParamMap = Record<never, never>> extends Rules<LocalGroup<S>, I, Record<never, never>> {
  readonly state: GameStateHandles<S>;
  /**
   * Declare a timeline event type, which every class may react to. Data are event inputs.
   */
  timelineEvent<const D extends TimelineEventDataMap>(name: string, data: D, options: LastingEventOptions): LastingEvent<D>;
  timelineEvent<const D extends TimelineEventDataMap>(name: string, data: D, options?: TimelineEventOptions): TimelineEvent<D>;
  /**
   * Declare a request type: a device's action sends it, and the root runs the rule its `on` gives. A request has no reply.
   */
  request<const D extends TimelineEventDataMap>(name: string, data: D): Request<D>;
  /** A game invariant over the game's state and params (docs/rules.md), as a class's. */
  invariant(name: string, check: (state: GameInvariantState<S> & { readonly [K in keyof I as I[K] extends number ? never : K]: number }) => boolean): void;
}
/** A device class, as `deviceClass` declares it. */
export interface DeviceClass<S extends StateGroups, I extends ParamMap = Record<never, never>,
  P extends CodecMap = Record<never, never>> extends Rules<S, I, P> {
  readonly state: StateHandles<S>;
  readonly physical: PhysicalHandles<P>;
  /** This device's id, as `self.id` in an encounter's callback. */
  readonly id: Captured<DeviceId>;
  /** This class met at most this far, as an encounter's binding (`charger.near`); `where` narrows it further. */
  readonly touch: Reach<DeviceClass<S, I, P>>;
  readonly near: Reach<DeviceClass<S, I, P>>;
  readonly far: Reach<DeviceClass<S, I, P>>;
  /** Every device of this class, with a full root: `artefact.all.where(test).count()` (docs/state.md). */
  readonly all: Everyone<DeviceClass<S, I, P>>;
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
   * (docs/rules.md). Its first parameter stands for this class, its second for the
   * neighbor (for a guest, its host), in this encounter only: `other.state.f` reads the neighbor's advertised field,
   * `other.id` is its id, `self.state.f` and `self.id` are this device's. An array of actions is a sequence.
   *
   * Each arm of its `guards` and `match` is an event of its own, numbered on the wire, so its record says which arm
   * ran; the build names it from its source, `enter(<class>, <start of the arm's conditions>…)`, for the build output
   * and diagnostics only (docs/rules.md). The runtime tries the arms in order and
   * runs the first whose conditions hold, applied or refused; when none holds, nothing happens (a guest's visit is
   * refused). The build warns of an arm that never runs.
   *
   * The class whose onEnter, onLeave or tick binds a class owns the pair; the other may not bind it back in them, but
   * may start a transaction from its own events. Of two devices of one class only the lower id runs it. It takes no
   * merge action: as a tick's firing, a refused encounter does nothing.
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
   * (docs/rules.md); not on a guest class. The function may use only its parameter, its own
   * variables and the library mQuickJS provides; it is lowered to ES5 syntax and runs on the root.
   */
  invariant(name: string, check: (state: InvariantState<S> & { readonly [K in keyof I as I[K] extends number ? never : K]: number }) => boolean): void;
}

// Setups (docs/setups.md). A setup file beside the game: `setup.ts`, or one of `setups/*.ts`.
declare const classTypingBrand: unique symbol;
declare const gameTypingBrand: unique symbol;
declare const setupDefinitionBrand: unique symbol;
/** What a setup file reads of a class's type: its name, whether it is a guest, and its params. Only the type has it. */
export interface ClassTyping<N extends string, G extends boolean, I extends ParamMap> {
  readonly [classTypingBrand]?: { readonly name: N; readonly guest: G; readonly params: I };
}
/** What a setup file reads of the game's type: its params. Only the type has it. */
export interface GameTyping<I extends ParamMap> { readonly [gameTypingBrand]?: I }
/** A value a setup gives for a param: a number or one of its labels, `true` or `false`, or one of its names or their number. */
export type SetupInput<V> = V extends SetupValue<infer T>
  ? [T] extends [boolean] ? boolean : T extends Key<infer L> ? (L extends readonly (infer Name)[] ? Name : string) | number : number | string
  : never;
/** Setup values by name: the params' typed, other names (state that starts from the setup) as the build checks them. */
export type SetupValues<I, Extra = never> = { readonly [K in keyof I as I[K] extends number ? never : K]?: SetupInput<I[K]> }
  & { readonly [name: string]: number | string | boolean | Extra | undefined };
type SetupGameParams<M> = {
  [K in keyof M]: M[K] extends { readonly timelineEvent: unknown; readonly request: unknown } & GameTyping<infer I> ? NonNullable<I> : never
}[keyof M];
type SetupClassTyping<C> = C extends { readonly [classTypingBrand]?: infer T } ? NonNullable<T> : never;
/** A colour and marking: a card's persistent page, or a device's own (docs/devices.md#colour-and-marking). */
export interface SetupMarker { readonly colour: number; readonly marking: number }
/** The link calls of every class: by a colour (0 to 255), a marking (0 to 65535), or both. */
export interface MarkerLinks<I> {
  /** Every device or card of this colour, 0 to 255, that no earlier link takes. */
  linkByColour(colour: number, values?: SetupValues<I>): void;
  /** Every device or card of this marking, 0 to 65535, that no earlier link takes. */
  linkByMarking(marking: number, values?: SetupValues<I>): void;
  /** Every device or card of this colour and marking that no earlier link takes. */
  linkByMarker(marker: SetupMarker, values?: SetupValues<I>): void;
}
/** A device class in a setup (`setup.materialize`): the devices that play it, with their values. */
export interface MaterializedDevice<I> extends MarkerLinks<I> {
  /** The device given this persistent name (docs/devices.md): 1 to 12 letters, digits, `-` or `_`. */
  linkByName(name: string, values?: SetupValues<I>): void;
  /**
   * The class expects devices that the organizer links to it by hand on the admin page, `min` (1 without it) to `max`
   * (any number without it) of them, which take these values. The admin page warns of too few or too many.
   */
  linkManually(counts?: { readonly min?: number; readonly max?: number }, values?: SetupValues<I>): void;
  /** The device with this MAC, 12 hexadecimal digits: a fallback, for a device with no name, colour or marking. */
  linkByMac(mac: string, values?: SetupValues<I>): void;
}
/** A guest class in a setup (`setup.materialize`): the cards that play it, with their values. */
export interface MaterializedGuest<I> extends MarkerLinks<I> {
  /** The card with this number: 12 hexadecimal digits, without the `04` at its start. */
  linkByUid(uid: string, values?: SetupValues<I>): void;
}
export type Materialized<C> = SetupClassTyping<C> extends { guest: infer G; params: infer I }
  ? [G] extends [true] ? MaterializedGuest<I> : MaterializedDevice<I> : never;
/** What `createSetup` takes besides the game. */
export interface SetupOptions {
  /** 1 to 65535: devices know the setup by it. */
  readonly number: number;
  /** Shown on the admin page; the file's name without it. */
  readonly name?: string;
}
/** A setup of the game (`createSetup`), which its file exports. */
export interface Setup<M> {
  /**
   * The game's values, the lists of names of `setup.names` and the links of `setup.graph`:
   * `setup.setParams({ rounds: 3, teamNames: ["Foxes", "Owls"] })`.
   */
  setParams(values: SetupValues<[SetupGameParams<M>] extends [never] ? Record<never, never> : SetupGameParams<M>, readonly string[]>): void;
  /** A class of the game, to link devices or cards to it: `const player = setup.materialize(rules.player)`. */
  materialize<C extends { readonly [classTypingBrand]?: unknown }>(cls: C): Materialized<C>;
  readonly [setupDefinitionBrand]: true;
}
/**
 * A setup of the game whose module is `rules`: `import * as rules from "./game.js"`, then
 * `const setup = createSetup(rules, { number: 1 })`, its values, `setup.setParams({ rounds: 3 })`, and its links,
 * `setup.materialize(rules.player).linkByName("A", { team: "Foxes" })`; the file ends `export default setup`. The build
 * checks it against the game and writes it to `.tet/setups/<number>.json`, for the admin page (docs/setups.md).
 */
export declare function createSetup<M>(rules: M, options: SetupOptions): Setup<M>;
