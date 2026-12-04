// Authoring interface. Immediate operations, composition with together, and
// rendering are implemented. derive/after reject registration until durable
// continuations are implemented.
// State is a product of LVars. Handles describe fields, not mutable JS values.
// The runtime implementation should use plain data and functions/simple methods,
// following Bricks/Chronicler conventions, without PImpl or class hierarchies.

declare const thresholdBrand: unique symbol;
declare const operationBrand: unique symbol;
declare const fieldBrand: unique symbol;
declare const outputBrand: unique symbol;

export interface Threshold {
  readonly [thresholdBrand]: true;
}

// Operations are descriptions. Constructing one never modifies state.
export interface Operation {
  readonly [operationBrand]: true;
}

export interface Field {
  readonly [fieldBrand]: true;
}

// Bottom: unraised. Join: logical OR. No reset or toggle.
export interface Flag extends Field {
  raise(): Operation;
  raised(): Threshold;
}

// Bottom: empty set. Join: union. The universe is fixed by the definition,
// so memory is bounded and merging valid states cannot exceed its capacity.
export interface FiniteSet<Member extends string> extends Field {
  include(member: Member): Operation;
  contains(member: Member): Threshold;
  containsAll(members: readonly Member[]): Threshold;
}

// Bottom: min. Join: max. Runtime validates finite integer bounds and operands.
// This is a maximum, not a counter; there is no read/modify/write increment.
export interface Maximum extends Field {
  advanceTo(value: number): Operation;
  atLeast(value: number): Threshold;
}

// One cumulative total per discovered writer identity. add uses this device's
// stable identity; receiving/replaying a contribution never executes add again.
// Runtime rejects negative/fractional additions and per-writer overflow.
export interface GCounter extends Field {
  add(amount: number): Operation;
  atLeast(value: number): Threshold;
}

// Which nodes are connected, by any route. Join: groups that share a node merge.
// The universe is fixed by the definition. Links are not stored, only connectivity.
export interface Network<Node extends string> extends Field {
  connect(a: Node, b: Node): Operation;
  connected(nodes: readonly Node[]): Threshold;
}

// Highest level reached by each device, keyed by its stable identity.
// Join: maximum per device. Devices need no roster; repeats count once.
export interface Levels extends Field {
  reach(level: number): Operation;
  reachedBy(devices: number, level: number): Threshold;
}

export type Fields = Readonly<Record<string, Field>>;

export declare namespace LVar {
  function flag(): Flag;
  function set<const Members extends readonly [string, ...string[]]>(
    members: Members,
  ): FiniteSet<Members[number]>;
  function maximum(bounds: { readonly min: number; readonly max: number }): Maximum;
  // Amounts, per-writer totals and thresholds must be safe JS integers.
  // No writer roster: new identities allocate entries as contributions arrive.
  // Evaluate thresholds without materializing a potentially overflowing sum.
  function counter(options: {
    readonly maxPerWriter: number;
  }): GCounter;
  function network<const Nodes extends readonly [string, ...string[]]>(
    nodes: Nodes,
  ): Network<Nodes[number]>;
  // Levels are safe integers from 1 to max.
  function levels(options: { readonly max: number }): Levels;
  // Records merge field by field. Nested records are also valid fields.
  function record<const F extends Fields>(fields: F): Readonly<F> & Field;
}

// Each declaration belongs to one stable path in one game definition.
// Runtime validation rejects reused handles and foreign-definition references.
export declare function defineState<const F extends Fields>(fields: F): Readonly<F>;

export declare namespace operations {
  // Contributions from one handler, not a distributed atomic transaction.
  function together(...items: readonly Operation[]): Operation;
  // Suspends this continuation until established. Never returns false and
  // never blocks ingress, rendering, or other events. No negative branch.
  function after(threshold: Threshold, contribution: Operation): Operation;
}

export declare function all(...thresholds: readonly Threshold[]): Threshold;

// Game time, in milliseconds. It stands still during pauses.
export declare function seconds(n: number): number;
export declare function minutes(n: number): number;

// Established once the threshold has been established for that long. It is
// measured from the game time of the events that established it, not from when
// they arrived: every device, also one that was off, computes the same. An event
// that arrives late can only make it earlier. Nothing is stored or sent.
export declare function since(threshold: Threshold, duration: number): Threshold;
// Established once the game has been running for that long.
export declare function elapsed(duration: number): Threshold;

// An amount for every full period since a threshold was established; with
// several thresholds, each contributes from its own time on.
export interface Flow {
  readonly every: number;
}
export declare function every(
  period: number, sources?: Threshold | readonly Threshold[], amount?: number): Flow;

// A counter plus flows. It only grows; nothing can be taken out.
export declare function total(counter: GCounter, ...flows: readonly Flow[]): {
  atLeast(value: number): Threshold;
};

// Output expressions are deliberately separate from gameplay operations.
// Pending means "not established in this replica", not globally false.
export interface Output<T> {
  readonly [outputBrand]: T;
}

export declare namespace render {
  function choose<const T>(
    threshold: Threshold,
    established: T,
    pending: T,
  ): Output<T>;
}

export interface Device<Events extends string> {
  // Initial proposal: payload-free events. Event parameter expressions remain
  // for a later design pass.
  on(event: Events, operation: Operation): void;
  // One named subscription on this particular device, not a global executor.
  // Subscription names must be unique on the device within the definition.
  derive(name: string, threshold: Threshold, operation: Operation): void;
  // Reevaluate outputs against the local replica. Output values cannot be
  // used as conditions in handlers or written back into global state.
  render(outputs: Readonly<Record<string, Output<unknown>>>): void;
}

// Registers the class for the current device only. A setup assigns devices to
// classes; loading a class never registers remote devices.
// A derivation runs on each instance assigned this class. A root-only class
// must therefore have exactly one instance in the deployment.
export declare function defineDeviceClass<const Events extends readonly string[]>(
  name: string,
  options: { readonly events: Events },
): Device<Events[number]>;

// Immutable per-device choice from the setup, validated before class registration.
// The build records each class's choices so a root can offer valid values.
// This is not gameplay state and cannot be modified during the game run.
export declare function configuredChoice<const Values extends readonly [string, ...string[]]>(
  name: string,
  allowed: Values,
): Values[number];

// Hardware rendering may use ordinary code, but receives only the projected
// logical outputs, not a raw LVar snapshot or write access to game state.
export declare function defineAdapter<HardwareEvent extends string, ClassEvent extends string,
  LogicalOutput, HardwareOutput>(adapter: {
    readonly inputs: Readonly<Partial<Record<HardwareEvent, ClassEvent>>>;
    // The game itself never sees pauses; a device adapter may show them.
    readonly render: (output: Readonly<LogicalOutput>, game: { readonly paused: boolean }) => HardwareOutput;
  }): void;

// Execution contract for a future implementation:
// - Log concrete modifications in Chronicler before exposing them in RAM.
// - Gossip/push carry modifications; receiving them never reruns input handlers.
// - Concrete replicated modifications are idempotent lattice joins. A local
//   counter add is first lowered to a cumulative writer total (or to its amount
//   in games that discard paused events), then logged and
//   applied serially. Replay applies that total and never re-executes add.
// - Thresholds expose only positive facts, not current values or snapshots.
// - An event's suspended continuation is retained independently of its stack.
// - Checkpoints capture state, pending continuations, completed derivations,
//   modification identity/replication metadata, and the covered log position.
// - Recovery restores a committed checkpoint and replays the log suffix.
//   Replay applies recorded modifications without regenerating input events.
// - A derived execution has a stable identity (game run, device, rule);
//   an event continuation additionally uses the originating event identity.
//   Completion and modifications must recover consistently across power loss.
// - Checkpoints accelerate recovery; they do not authorize deleting the full log.
// - No automatic derivation failover. An unavailable owner delays its derivations.
// - New game runs use separate identities; resets are not in-game operations.
