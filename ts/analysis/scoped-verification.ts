import ts from "typescript";
import type { Expr, FieldSort, SemanticModel, StateTransition, VerificationOptions, VerificationResult } from "../verification/model.js";
import { verify, VerificationTimeout } from "../verification/verifier.js";
import {
  callbackEffects,
  callbackWrites,
  located, operationPredicates, ruleArms, type RuleArm, type Action, type Capture, type GameModel, type Operand, type Operation, type Predicate,
  type RootTimelineEvent, type RootRequest, type Target,
} from "./game-model.js";

/**
 * What runs an operation: a device event, the root class's own event (an organizer input), a root request rule, or a
 * device class's reaction to a timeline event (tet/docs/partial-root-games.md#what-the-verifier-proves).
 */
export type ScopedRole = "event" | "root-event" | "request" | "reaction";

/** These results describe the bounded game model, not arbitrary TypeScript or reachable game states. */
export interface ScopedOperationVerification {
  readonly scope: "bounded-scalar-state";
  deviceClass: string;
  operation: string;
  role: ScopedRole;
  /**
   * Whether a concurrent replay exists: device events of a game with a full root, against every operation of the class
   * (the root may send any of them down into the device's history). Games with a partial root and the root class's
   * single-writer inputs have none, so their stability and commutativity are not checked.
   */
  replayed: boolean;
  predicateMonotonicity: VerificationResult;
  invariantPreservation: VerificationResult;
  preconditionStability: VerificationResult;
  commutativity: VerificationResult;
  invariantConfluence: VerificationResult;
  guaranteedEffectPreservation: VerificationResult;
  predicateAlwaysTrue: VerificationResult;
  /** Broader domain needed by direct Game APIs, whose input state may violate declared bounds. */
  predicateTrueForAllU32Inputs: VerificationResult;
  /**
   * Whether what the operation sends stays in its declared ranges: `Max.max(v)` within the Max's range, request and
   * timeline event data within their declared inputs. Where this is not proven for every sender, readers of that value
   * (recorded reads and root reads of the Max, the request rule, the reactions) take it over the whole u32 range.
   */
  outputBounds: VerificationResult;
  predicateElided: boolean;
}

/**
 * Whether the root emits a timeline event at most once in a run: required of one declared `once`, and the timeline
 * budget's bound for every other (tet/docs/distribution.md#the-timeline).
 */
export interface ScopedTimelineEventVerification {
  timelineEvent: string;
  /** Declared `once`: unproven is an error, or by JS callbacks alone a warning (GAME1012); otherwise a timeline warning (GAME1015). */
  declaredOnce: boolean;
  /** The root events and request rules that emit it. */
  emitters: string[];
  once: VerificationResult;
  /** The root inputs whose JS callbacks alone keep it from being proven. */
  callbacks?: string[];
}

/** A root field's properties over every root input, for the author's information. */
export interface ScopedRootFieldReport {
  field: string;
  /** No root event or request rule lowers it. */
  neverDecreases: VerificationResult;
  /** Its value changes at most once in a run. */
  writtenOnce: VerificationResult;
}

export interface ScopedRootVerification {
  deviceClass: string;
  timelineEvents: ScopedTimelineEventVerification[];
  fields: ScopedRootFieldReport[];
}

export interface ScopedPackageVerification {
  /** Per class, in the order given: its operations first (matching `game.operations`), then request rules, then reactions. */
  classes: ScopedOperationVerification[][];
  root?: ScopedRootVerification;
}

/** A `once` timeline event the verifier did not prove. */
export const onceCode = 1012;

const wordMax = 0xffff_ffff;
const yes: Expr = { kind: "bool", value: true };
const no: Expr = { kind: "bool", value: false };
const int = (value: number): Expr => ({ kind: "int", value });
const field = (name: string): Expr => ({ kind: "field", name });
const bin = (kind: "add" | "sub" | "eq" | "lt" | "le" | "gt" | "ge", left: Expr, right: Expr): Expr => ({ kind, left, right });
const and = (...items: Expr[]): Expr => {
  const operands = items.filter(item => item !== yes);
  return operands.some(item => item === no) ? no
    : operands.length === 0 ? yes : operands.length === 1 ? operands[0] : { kind: "and", operands };
};
const or = (...items: Expr[]): Expr => {
  const operands = items.filter(item => item !== no);
  return operands.some(item => item === yes) ? yes
    : operands.length === 0 ? no : operands.length === 1 ? operands[0] : { kind: "or", operands };
};
const not = (operand: Expr): Expr => operand === yes ? no : operand === no ? yes : { kind: "not", operand };
const choose = (condition: Expr, then: Expr, otherwise: Expr): Expr =>
  then === otherwise ? then : condition === yes ? then : ({ kind: "ite", condition, then, else: otherwise });
const bounded = (value: Expr, min: number, max: number): Expr => and(bin("ge", value, int(min)), bin("le", value, int(max)));
const unknown = (reason: string): VerificationResult => ({ status: "unknown", reason });
const proven: VerificationResult = { status: "proven" };

class Unsupported extends Error {}

function scope(expression: Expr, side: "left" | "right"): Expr {
  switch (expression.kind) {
    case "field": return { ...expression, scope: side };
    case "int": case "bool": return expression;
    case "not": return { ...expression, operand: scope(expression.operand, side) };
    case "and": case "or": return { ...expression, operands: expression.operands.map(item => scope(item, side)) };
    case "ite": return { ...expression, condition: scope(expression.condition, side), then: scope(expression.then, side), else: scope(expression.else, side) };
    default: return { ...expression, left: scope(expression.left, side), right: scope(expression.right, side) };
  }
}

/** Cap expanded expression work before asking Z3 to translate a shared expression DAG. */
function boundedExpression(expression: Expr, memo = new Map<Expr, number>()): number {
  const known = memo.get(expression);
  if (known !== undefined) return known;
  let children: Expr[] = [];
  switch (expression.kind) {
    case "and": case "or": children = [...expression.operands]; break;
    case "not": children = [expression.operand]; break;
    case "ite": children = [expression.condition, expression.then, expression.else]; break;
    case "int": case "bool": case "field": break;
    default: children = [expression.left, expression.right];
  }
  let count = 1;
  for (const child of children) {
    count += boundedExpression(child, memo);
    if (count > 50_000) throw new Unsupported("Semantic expression exceeds the analysis complexity budget");
  }
  memo.set(expression, count);
  return count;
}

function withinBudget(expressions: readonly Expr[]): void {
  let complexity = 0;
  const memo = new Map<Expr, number>();
  for (const expression of expressions) {
    complexity += boundedExpression(expression, memo);
    if (complexity > 20_000) throw new Unsupported("Semantic model exceeds the analysis complexity budget");
  }
}

/**
 * What a package declares across its classes, and which senders' outputs are not proven within their declared ranges.
 * `widened` keys: `max:<id>` for a Max LVar, `request:<code>`, `push:<code>`; "all" before those proofs exist.
 */
interface Catalog {
  requests: Map<number, RootRequest>;
  timelineEvents: Map<number, RootTimelineEvent>;
  widened: Set<string> | "all";
}
const isWidened = (catalog: Catalog, key: string) => catalog.widened === "all" || catalog.widened.has(key);
const targetId = (target: Target) => (target.ownerClass ?? 0) * 0x1_0000 + (target.fieldCode ?? 0);
const maxKey = (target: Target) => `max:${targetId(target)}`;

/** One input of a class: an operation, a request rule or a reaction, with the data it reads. */
interface Input {
  role: ScopedRole;
  name: string;
  /** Its name with where its source is, as messages show it. */
  located: string;
  predicates: (Predicate | undefined)[];
  apply: readonly Action[];
  /** The merge of a game with a full root, which its replay may run instead. */
  reconcile?: readonly (readonly Action[])[];
  captures: readonly Capture[];
  timed: boolean;
  /** The sender key whose proof bounds these captures: request data or timeline event data. */
  consumes?: string;
  operation?: Operation;
}

function isRootClass(game: GameModel): boolean {
  return !!game.classInfo?.singleton && !!(game.requests?.length || game.package?.timelineEvents?.length);
}

/** The ways an event's merge runs, in order. */
const merges = (operation: Operation): RuleArm[] => operation.reconcileArms ?? [{ predicates: [], apply: operation.reconcile }];

function inputsOf(game: GameModel, catalog: Catalog): Input[] {
  const root = isRootClass(game);
  return [
    ...game.operations.map((operation): Input => ({
      role: root ? "root-event" : "event", name: operation.name, located: located(operation), predicates: operationPredicates(game, operation),
      apply: operation.apply, reconcile: merges(operation).map(arm => arm.apply), captures: operation.captures ?? [], timed: !!operation.timed, operation,
    })),
    ...(game.requests ?? []).flatMap(request => ruleArms(request).map((arm): Input => ({
      role: "request", name: request.name, located: located(request), predicates: arm.predicates.map(index => game.predicates[index - 1]),
      apply: arm.apply, captures: request.captures, timed: false, consumes: `request:${request.code}`,
    }))),
    ...(game.reactions ?? []).flatMap(reaction => ruleArms(reaction).map((arm): Input => {
      const note = catalog.timelineEvents.get(reaction.timelineEvent);
      const name = `on ${note?.name ?? reaction.timelineEvent}`;
      return {
        role: "reaction", name, located: located({ ...reaction, name }),
        predicates: arm.predicates.map(index => game.predicates[index - 1]), apply: arm.apply,
        captures: [...note?.data ?? [], ...reaction.physical ?? []], timed: !!reaction.timed,
        consumes: `push:${reaction.timelineEvent}`,
      };
    })),
  ];
}

/** The variables of one query: their sorts, declared domain, the wider domain guard elision needs, and growth. */
class Space {
  readonly fields: Record<string, FieldSort> = {};
  readonly domain: Expr[] = [];
  readonly elision: Expr[] = [];
  /** Variables that grow in the monotonicity order; every other one is held fixed but the free ones. */
  readonly growing = new Set<string>();
  /** What a JS callback does: unconstrained, in the order too, since it may read any state. */
  readonly free = new Set<string>();
  private havocs = 0;

  int(name: string, min: number, max: number, elision: readonly [number, number], growing = false): Expr {
    if (this.fields[name]) throw new Unsupported(`Duplicate model variable ${name}`);
    this.fields[name] = "int";
    const value = field(name);
    this.domain.push(bounded(value, min, max));
    this.elision.push(bounded(value, elision[0], elision[1]));
    if (growing) this.growing.add(name);
    return value;
  }

  /**
   * A fresh value a JS callback chooses (tet/docs/callback-handlers.md#what-a-callback-gives-up); `fixed`: from what the
   * event recorded alone, so the same whatever the state.
   */
  havoc(sort: FieldSort, fixed = false): Expr {
    const name = `h${this.havocs++}`;
    this.fields[name] = sort;
    if (!fixed) this.free.add(name);
    return field(name);
  }
}

/** Whether an input runs a JS callback, as an action or a guard. */
const runsCallback = (input: Input) => input.apply.some(item => item.kind === "callback") ||
  (input.reconcile ?? []).flat().some(item => item.kind === "callback") || input.predicates.some(item => item?.source === "callback");
/** A counterexample through a callback's chosen values need not be one the callback can produce. */
function callbackSafe(result: VerificationResult, callback: boolean): VerificationResult {
  return callback && result.status === "disproven" ? {
    status: "unknown", reason: "A JS callback is not verified: a counterexample may use values it never produces",
    candidateCounterexample: result.counterexample,
  } : result;
}

/** A param that stays as it is for the whole run. */
const isConstant = (field: GameModel["fields"][number]) => field.section === "params" && !field.runtime;

/** The class's scalar state; params are immutable, so they never grow. */
function stateVars(game: GameModel, space: Space, prefix = "s"): Expr[] {
  return game.fields.map((item, index) =>
    space.int(`${prefix}${index}`, item.min ?? 0, item.max ?? wordMax, [0, wordMax], !isConstant(item)));
}

/**
 * What the class's open transactions may reserve in its fields (tet/docs/neighborhood-interactions.md#the-transaction-protocol):
 * by field, a variable for the units reserved to give (`out`, a field a leg gives from) and for the room reserved for
 * units to come (`in`, a field an initiator's leg receives into), held fixed while an input runs. An input whose result
 * would spend the one or fill the other fails; clamps stop at the declared bounds only, and guards and operands read
 * the whole value. Reservations only make an input fail more often. Empty for a class without
 * transactions.
 */
type Reserve = { out: (Expr | undefined)[]; in: (Expr | undefined)[] };

function reserveVars(game: GameModel, space: Space, state: readonly Expr[]): Reserve {
  const reserve: Reserve = { out: [], in: [] };
  for (const part of game.transactions ?? []) {
    const hold = (kind: "in" | "out", field: number): void => {
      if (reserve[kind][field]) return;
      const item = game.fields[field];
      const min = item.min ?? 0, max = item.max ?? wordMax;
      const value = space.int(`r${kind}${field}`, 0, max - min, [0, wordMax]);
      space.domain.push(kind === "out" ? bin("ge", state[field], bin("add", int(min), value))
        : bin("le", bin("add", state[field], value), int(max)));
      reserve[kind][field] = value;
    };
    for (const leg of part.legs) {
      if (leg.gives) hold("out", leg.field);
      else if (part.role === "initiator") hold("in", leg.field);
    }
    // What a request changes, and a response beside a move that takes from its side.
    const held = part.role === "initiator" ? part.settled : part.legs.some(leg => leg.gives) ? part.respond : undefined;
    for (const action of (held ? ruleArms({ predicates: [], ...held }) : []).flatMap(arm => arm.apply)) {
      const changed = action.kind === "callback" ? game.fields.flatMap((item, index) => item.section === "state" && item.codecKind === "number" &&
          callbackWrites(game, [action], item.scope) ? [index] : [])
        : ["add", "addClamped", "subtract", "subtractClamped", "set"].includes(action.kind) ? [action.code - 1] : [];
      for (const field of changed) {
        if (!action.kind.startsWith("subtract")) hold("in", field);
        if (!action.kind.startsWith("add")) hold("out", field);
      }
    }
  }
  return reserve;
}

/**
 * One input's recorded values: inputs over their declared ranges, recorded reads over the read field's declared range
 * (never a value assumed from the field itself), and the recorded game time over u32. All are fixed for the input.
 */
function captureVars(game: GameModel, input: Input, space: Space, prefix: string, catalog: Catalog): Map<string, Expr> {
  const values = new Map<string, Expr>();
  const widened = input.consumes !== undefined && isWidened(catalog, input.consumes);
  let index = 0;
  for (const descriptor of input.captures) {
    let min = descriptor.min;
    let max = descriptor.max;
    let elision: [number, number] = [min, max];
    if (descriptor.observe) {
      // A recorded read is whatever the device heard; only the declared range bounds it, and never for elision.
      elision = [0, wordMax];
      if (descriptor.observe.kind === "environment") {
        const target = game.targets.find(item => targetId(item) === descriptor.observe!.code);
        if (!target) throw new Unsupported("A recorded read of an unknown LVar");
        if (target.kind === "max" && isWidened(catalog, maxKey(target))) max = wordMax;
      }
    } else if (widened) {
      min = 0;
      max = wordMax;
      elision = [0, wordMax];
    }
    for (let element = 0; element < descriptor.count; ++element) {
      values.set(`${descriptor.code}:${element}`, space.int(`${prefix}${index++}`, min, max, elision));
    }
  }
  if (input.timed) values.set("time", space.int(`${prefix}${index}`, 0, wordMax, [0, wordMax]));
  // Device ids that are not recorded, fixed for the input: any id, compared only for equality, so a word models it.
  const operands = [...input.predicates, ...input.apply, ...(input.reconcile ?? []).flat()];
  for (const key of ["self", "counterpart"] as const) {
    if (operands.some(item => item?.[key])) values.set(key, space.int(`${prefix}${key}`, 0, wordMax, [0, wordMax]));
  }
  return values;
}

/**
 * The LVar values one input reads: a variable per LVar (per slot for a KeyedCounter) over its range, growing in the
 * monotonicity order. A Max reads within its range only once every `.max(v)` is proven within it.
 */
class Lvars {
  private readonly vars = new Map<string, { value: Expr; low: number; high: number }>();
  constructor(private readonly space: Space, private readonly prefix: string, private readonly game: GameModel,
    private readonly catalog: Catalog) {}

  private variable(key: string, low: number, high: number): Expr {
    let entry = this.vars.get(key);
    if (!entry) {
      entry = { value: this.space.int(`${this.prefix}${key}`, low, high, [0, wordMax], true), low, high };
      this.vars.set(key, entry);
    }
    return entry.value;
  }

  read(code: number, slot: Expr | undefined): Expr {
    const target = this.game.targets[code - 1];
    if (!target || target.scope !== "environment") throw new Unsupported("An LVar read of a field that is not an environment field");
    const id = targetId(target);
    const low = target.kind === "max" ? target.min ?? 0 : 0;
    const high = target.kind === "flag" ? 1
      : target.kind === "max" && !isWidened(this.catalog, maxKey(target)) ? target.max ?? wordMax : wordMax;
    if (target.kind !== "keyed") return this.variable(`${id}`, low, high);
    if (!slot || target.min === undefined || target.max === undefined) throw new Unsupported("A KeyedCounter read without a slot");
    // Out of the key's range (which the build refuses) the read is some value of its own.
    let value = this.variable(`${id}_x`, low, high);
    for (let item = target.max; item >= target.min; --item) {
      value = choose(bin("eq", slot, int(item)), this.variable(`${id}_${item}`, low, high), value);
    }
    return value;
  }

  /** This set holds later values of `earlier`'s LVars: each is at least the earlier one. */
  grows(earlier: Lvars): Expr {
    return and(...[...this.vars].map(([key, entry]) => bin("ge", entry.value, earlier.variable(key, entry.low, entry.high))));
  }

}

function operand(item: Operand, state: readonly Expr[], values: Map<string, Expr>): Expr {
  // Containers are not modeled: a rule that reads one, or tests one in its guard, is unknown (tet/docs/state-layout.md#containers).
  if (item.container) throw new Unsupported("A container element is not modeled");
  if (item.capture) {
    const value = values.get(`${item.capture}:${item.element ?? 0}`);
    if (!value) throw new Unsupported("Unknown capture operand");
    return value;
  }
  if (item.valueField) {
    const value = state[item.valueField - 1];
    if (!value) throw new Unsupported("Unknown field operand");
    return value;
  }
  if (item.self || item.counterpart) {
    const value = values.get(item.self ? "self" : "counterpart");
    if (!value) throw new Unsupported("A device id operand the input does not read");
    return value;
  }
  return int(item.value);
}

/**
 * An input's guard over `state`. A recorded read compares its fixed value; an LVar threshold reads the LVar's
 * variable with `atLeast` only, since only a lower bound on a growing value stays true. Without `lvars` (a replayed device event
 * of a game with a full root) an LVar threshold is unsupported.
 */
function guardOf(game: GameModel, predicates: readonly (Predicate | undefined)[], values: Map<string, Expr>,
  state: readonly Expr[], lvars?: Lvars, space?: Space): Expr {
  return and(...predicates.map(predicate => {
    // A callback guard is any truth value; without a space for it (a replayed event's model) it is unsupported.
    if (predicate?.source === "callback") {
      if (!space) throw new Unsupported("A JS callback guard is not verified");
      const { parts } = game.callbacks![predicate.code - 1];
      return space.havoc("bool", parts.every(part => ["inputs", "neighbor", "physical"].includes(part) ||
        part === "params" && !game.fields.some(field => field.runtime)));
    }
    // What a shared value is, only the device that made the event knows.
    if (predicate?.source === "shared") {
      if (!space) throw new Unsupported("A shared value's guard is not verified");
      return space.havoc("bool", false);
    }
    if (predicate?.source === "time") {
      const time = values.get("time");
      if (!time) throw new Unsupported("A timer on an event that records no game time");
      return bin("ge", time, int(predicate.value));
    }
    if (predicate?.source === "due") {
      // A pending due time lives in a mutable scalar field, so this guard is as stable as that field.
      const time = values.get("time");
      const pending = state[predicate.code - 1];
      if (!time || !pending) throw new Unsupported("A due guard without a recorded game time or due field");
      return and(bin("ge", pending, int(1)), bin("ge", time, pending));
    }
    if (predicate?.source === "capture") {
      const read = values.get(`${predicate.code}:0`);
      if (!read) throw new Unsupported("A recorded-read guard on an unknown capture");
      return bin("ge", read, operand(predicate, state, values));
    }
    if (predicate?.source === "captureAtMost") {
      // A physical value is fixed in the record like any recorded word, so an upper bound is as stable as a lower one.
      const read = values.get(`${predicate.code}:0`);
      if (!read) throw new Unsupported("A recorded-read guard on an unknown capture");
      return bin("le", read, operand(predicate, state, values));
    }
    if (predicate?.source === "absent") {
      const owner = values.get(`${predicate.code}:0`);
      if (!owner) throw new Unsupported("An absent guard on an unknown neighbor binding");
      return bin("eq", owner, int(0));
    }
    if (predicate?.source === "heard") {
      // Both words are recorded, so the age a guard tests is fixed for the event, like any recorded read.
      const time = values.get("time");
      const heard = values.get(`${predicate.code}:0`);
      if (!time || !heard) throw new Unsupported("A heardWithin guard without a recorded game time or heard time");
      return bin("le", time, bin("add", heard, int(predicate.value)));
    }
    if (predicate?.source === "lvar") {
      if (!lvars) throw new Unsupported("An LVar threshold in a reaction or a replayed full-game event");
      const slot = predicate.slot && operand(predicate.slot, state, values);
      return bin("ge", lvars.read(predicate.code, slot), operand(predicate, state, values));
    }
    if (predicate?.source === "equal" || predicate?.source === "differs") {
      const value = state[predicate.code - 1];
      if (!value) throw new Unsupported("A device id guard on an unknown field");
      const same = bin("eq", value, operand(predicate, state, values));
      return predicate.source === "equal" ? same : not(same);
    }
    if (predicate?.source === "atMost") {
      const value = state[predicate.code - 1];
      if (!value) throw new Unsupported("An atMost guard on an unknown field");
      return bin("le", value, operand(predicate, state, values));
    }
    if (!predicate || predicate.source !== "field" || !state[predicate.code - 1]) throw new Unsupported("Ledger authorization is not scalar state");
    return bin("ge", state[predicate.code - 1], operand(predicate, state, values));
  }));
}

type Output = { key: string; holds: Expr };

/**
 * Sequential actions over `initial`: per-step overflow and final declared bounds make `valid` (all or nothing).
 * Every operand reads `initial`, the state before the event (atomic events); writes apply in order.
 * Contributions, requests and timeline events change no modeled field; what they send is collected in `outputs`.
 */
function actionsOf(game: GameModel, items: readonly Action[], values: Map<string, Expr>, initial: readonly Expr[], catalog: Catalog,
  reserve: Reserve = { out: [], in: [] }, space?: Space) {
  const state = [...initial];
  const valid: Expr[] = [];
  const outputs: Output[] = [];
  const data = (key: string, captures: readonly Capture[], args: readonly Operand[] | undefined) => {
    const ranges = captures.flatMap(item => Array.from({ length: item.count }, () => [item.min, item.max] as const));
    if (!args || args.length !== ranges.length) throw new Unsupported("Request or timeline event arguments do not match its data");
    outputs.push({ key, holds: and(...args.map((arg, index) => bounded(operand(arg, initial, values), ...ranges[index]))) });
  };
  for (const item of items) {
    // A JS callback may set each field of the state it names to any value (the final bounds check keeps it in range);
    // without a space for it (a replayed event's model, where two runs would share the values) it is unsupported
    // (tet/docs/callback-handlers.md#what-a-callback-gives-up).
    if (item.kind === "callback") {
      if (!space) throw new Unsupported("A JS callback is not verified");
      for (const [index, field] of game.fields.entries()) {
        if (field.section !== "params" && !field.name.includes("__") && callbackWrites(game, [item], field.scope)) state[index] = space.havoc("int");
      }
      // Its api sets only the due times it names. What it sends is within its declared bounds by construction.
      for (const effect of callbackEffects(game, [item])) {
        if (effect.kind === "schedule") state[effect.code - 1] = space.havoc("int");
      }
      continue;
    }
    if (item.kind === "contribute") {
      const target = game.targets[item.code - 1];
      if (!target) throw new Unsupported("Unknown contribution target");
      const value = operand(item, initial, values);
      if (item.slot) operand(item.slot, initial, values);
      // LVar components and local monotonic words are not modeled fields; a Max's reads rely on its range.
      if (target.scope === "environment" && target.kind === "max") {
        outputs.push({ key: maxKey(target), holds: bin("le", value, int(target.max ?? wordMax)) });
      }
      continue;
    }
    // A shared value is no field.
    if (item.kind === "share") continue;
    // A container write changes no modeled field; that it may fail only widens what the model lets succeed.
    if (item.kind === "append" || item.kind === "pop" || item.kind === "clear" || item.kind === "put") continue;
    if (item.kind === "send") {
      const request = catalog.requests.get(item.code);
      if (!request) throw new Unsupported("A request this package does not declare");
      data(`request:${item.code}`, request.captures, item.args);
      continue;
    }
    if (item.kind === "push") {
      const note = catalog.timelineEvents.get(item.code);
      if (!note) throw new Unsupported("A timeline event this package does not declare");
      data(`push:${item.code}`, note.data, item.args);
      continue;
    }
    const index = item.code - 1;
    if (!state[index] || isConstant(game.fields[index])) throw new Unsupported("Unknown or immutable action target");
    const value = operand(item, initial, values);
    const before = state[index];
    switch (item.kind) {
      case "set": state[index] = value; break;
      case "schedule": {
        // The due time is the event's recorded game time plus the delay; past u32 the action fails.
        const time = values.get("time");
        if (!time) throw new Unsupported("A schedule on an event that records no game time");
        state[index] = bin("add", time, value);
        valid.push(bin("le", state[index], int(wordMax)));
        break;
      }
      case "add":
        state[index] = bin("add", before, value);
        valid.push(bin("le", state[index], int(wordMax)));
        break;
      case "subtract":
        valid.push(bin("ge", before, value));
        state[index] = bin("sub", before, value);
        break;
      case "subtractClamped": {
        const min = int(game.fields[index].min ?? 0);
        const subtracted = bin("sub", before, value);
        state[index] = choose(bin("le", subtracted, min), min, subtracted);
        break;
      }
      case "addClamped": {
        const max = int(game.fields[index].max ?? wordMax);
        const added = bin("add", before, value);
        state[index] = choose(bin("ge", added, max), max, added);
        break;
      }
      default: throw new Unsupported("Unsupported action kind");
    }
    boundedExpression(state[index]);
  }
  for (const [index, item] of game.fields.entries()) {
    if (state[index] === initial[index]) continue;
    valid.push(bounded(state[index], item.min ?? 0, item.max ?? wordMax));
    if (reserve.out[index]) valid.push(bin("ge", state[index], bin("add", int(item.min ?? 0), reserve.out[index]!)));
    if (reserve.in[index]) valid.push(bin("le", bin("add", state[index], reserve.in[index]!), int(item.max ?? wordMax)));
  }
  return { state, valid: and(...valid), outputs };
}

/** The keys an action list sends to, read without modeling it. */
function outputKeys(game: GameModel, items: readonly Action[]): string[] {
  return [...new Set(items.flatMap(item => {
    if (item.kind === "send") return [`request:${item.code}`];
    if (item.kind === "push") return [`push:${item.code}`];
    const target = item.kind === "contribute" ? game.targets[item.code - 1] : undefined;
    return target?.scope === "environment" && target.kind === "max" ? [maxKey(target)] : [];
  }))];
}

/** Prove `premise ⇒ conclusion` over every value of `space`'s variables (a fresh marker carries the conclusion). */
async function implies(space: Space, premise: Expr, conclusion: Expr, options: VerificationOptions): Promise<VerificationResult> {
  withinBudget([premise, conclusion]);
  const marker = "holds";
  const model: SemanticModel = {
    fields: { ...space.fields, [marker]: "bool" }, invariant: field(marker),
    transitions: { test: { precondition: premise, assignments: { [marker]: conclusion } } },
  };
  return verify({ model, property: "invariant-preservation", operation: "test" }, options);
}

const label = (result: VerificationResult, check: string): VerificationResult =>
  result.status === "disproven" ? { status: "disproven", counterexample: { ...result.counterexample, check } } : result;

/** All proven is proven; else the first disproof, else the first unknown. */
function combine(results: readonly VerificationResult[]): VerificationResult {
  return results.find(item => item.status === "disproven") ?? results.find(item => item.status === "unknown") ?? proven;
}

/** Seeded random draws are overapproximated independently; a counterexample may not be seed-reachable. */
function seedSafe(result: VerificationResult, random: boolean): VerificationResult {
  return random && result.status === "disproven" ? {
    status: "unknown", reason: "Counterexample uses an overapproximation of seeded random draws; seed reachability is unverified",
    candidateCounterexample: result.counterexample,
  } : result;
}
const usesRandom = (inputs: readonly Input[]) => inputs.some(input => input.captures.some(capture => !capture.payloadWord));

export function scopedModel(game: GameModel, operation: Operation, catalog: Catalog = catalogOf([game])) {
  const fields: Record<string, "int" | "bool"> = {};
  const domain: Expr[] = [];
  const initial = game.fields.map((item, index) => {
    const name = `s${index}`;
    fields[name] = "int";
    domain.push(bounded(field(name), item.min ?? 0, item.max ?? wordMax));
    return field(name);
  });
  const captures = (op: Operation, prefix: string, exactDomain: boolean) => {
    const map = new Map<string, Expr>();
    const limits: Expr[] = [];
    let index = 0;
    for (const descriptor of op.captures ?? []) {
      for (let element = 0; element < descriptor.count; ++element) {
        const name = `${prefix}${index++}`;
        fields[name] = "int";
        const value = field(name);
        map.set(`${descriptor.code}:${element}`, value);
        limits.push(bounded(value, descriptor.min, descriptor.max));
      }
    }
    // The recorded game time is fixed per event like a recorded input: replay never reads a live clock.
    if (op.timed) {
      const name = `${prefix}${index++}`;
      fields[name] = "int";
      map.set("time", field(name));
      limits.push(bounded(field(name), 0, wordMax));
    }
    if (exactDomain) domain.push(...limits);
    return { map, limits: and(...limits) };
  };
  // In a game with a full root, reactions are operations of the same histories, so the concurrent choice includes them. A reaction
  // tests its guard inside its action (step 8); the model over-approximates it: each may apply its action or not.
  const reactions = (game.reactions ?? []).flatMap(reaction => ruleArms(reaction).map((arm): Operation => ({
    name: `on ${reaction.timelineEvent}`, predicate: 0, predicates: arm.predicates, apply: arm.apply, reconcile: [],
    captures: [...catalog.timelineEvents.get(reaction.timelineEvent)?.data ?? [], ...reaction.physical ?? []],
    timed: !!reaction.timed,
  })));
  const concurrentOperations = [...game.operations, ...reactions];
  const ownCaptures = captures(operation, "a", true);
  // One independent event's capture vector suffices for the nondeterministic concurrent choice.
  const concurrentCaptures = concurrentOperations.map(op => captures(op, "b", false));
  for (const name of Object.keys(fields)) if (name.startsWith("b")) domain.push(bounded(field(name), 0, wordMax));
  fields.choice = "int";
  domain.push(bounded(field("choice"), 0, Math.max(0, concurrentOperations.length - 1)));

  function semantics(op: Operation, values: Map<string, Expr>) {
    const reaction = reactions.indexOf(op);
    // The optional list extends the legacy single-index form without changing its meaning.
    const guard = reaction >= 0 ? yes : guardOf(game, operationPredicates(game, op), values, initial);
    const apply = actionsOf(game, op.apply, values, initial, catalog);
    if (reaction >= 0) {
      const pick = `p${reaction}`;
      fields[pick] = "bool";
      const replay = initial.map((original, index) => choose(and(field(pick), apply.valid), apply.state[index], original));
      return { guard, enabled: apply.valid, replay, apply: apply.state };
    }
    const merged = merges(op).reduceRight<readonly Expr[]>((otherwise, arm) => {
      const merge = actionsOf(game, arm.apply, values, initial, catalog);
      const holds = guardOf(game, arm.predicates.map(code => game.predicates[code - 1]), values, initial);
      return initial.map((original, index) => choose(holds, choose(merge.valid, merge.state[index], original), otherwise[index]));
    }, initial);
    const enabled = and(guard, apply.valid);
    const replay = initial.map((_, index) => choose(enabled, apply.state[index], merged[index]));
    return { guard, enabled, replay, apply: apply.state };
  }
  const own = semantics(operation, ownCaptures.map);
  let concurrent = [...initial];
  for (let index = concurrentOperations.length - 1; index >= 0; --index) {
    const other = semantics(concurrentOperations[index], concurrentCaptures[index].map);
    const selected = and(bin("eq", field("choice"), int(index)), concurrentCaptures[index].limits);
    concurrent = concurrent.map((otherwise, item) => choose(selected, other.replay[item], otherwise));
  }
  const assignments = (state: Expr[]) => Object.fromEntries(state.flatMap((value, index) => value === initial[index] ? [] : [[`s${index}`, value]]));
  const invariant = and(...domain);
  const transitions: Record<string, StateTransition> = {
    operation: { precondition: own.enabled, assignments: assignments(own.apply) },
    replay: { assignments: assignments(own.replay) },
    concurrent: { assignments: assignments(concurrent) },
  };
  const order = and(scope(invariant, "left"), scope(invariant, "right"), ...Object.keys(fields).map(name => {
    const index = name.startsWith("s") ? Number(name.slice(1)) : -1;
    const immutable = index < 0 || isConstant(game.fields[index]);
    return bin(immutable ? "eq" : "le", { kind: "field", name, scope: "left" }, { kind: "field", name, scope: "right" });
  }));
  const model: SemanticModel = { fields, invariant, order, transitions };
  withinBudget([invariant, order, own.guard, ...Object.values(transitions).flatMap(t => [t.precondition ?? yes, ...Object.values(t.assignments)])]);
  const elisionInvariant = and(
    ...initial.map(value => bounded(value, 0, wordMax)),
    ...domain.slice(game.fields.length),
  );
  return { model, guard: own.guard, elisionInvariant };
}

function catalogOf(classes: readonly GameModel[], widened: Catalog["widened"] = "all"): Catalog {
  const requests = new Map(classes.flatMap(game => game.requests ?? []).map(request => [request.code, request]));
  const timelineEvents = new Map((classes.find(game => game.package?.timelineEvents)?.package?.timelineEvents ?? [])
    .map(note => [note.code, note]));
  return { requests, timelineEvents, widened };
}

function emptyResult(game: GameModel, input: Input, replayed: boolean): ScopedOperationVerification {
  const unavailable = unknown("The game model does not establish this property");
  return {
    scope: "bounded-scalar-state",
    deviceClass: game.classInfo?.name ?? "game", operation: input.name, role: input.role, replayed,
    predicateMonotonicity: unavailable, invariantPreservation: unavailable,
    preconditionStability: unavailable, commutativity: unavailable,
    invariantConfluence: unknown("Ordered replay has no modeled binary state merge or joint-reachability proof"),
    guaranteedEffectPreservation: unknown("Scalar state has no declared irreversible effect; authorization is a separate property"),
    predicateAlwaysTrue: unavailable, predicateTrueForAllU32Inputs: unavailable, outputBounds: proven, predicateElided: false,
  };
}

/** A device event of a game with a full root: replayed against concurrent operations, as before games with a partial root. */
async function verifyReplayed(game: GameModel, operation: Operation, result: ScopedOperationVerification,
  catalog: Catalog, options: VerificationOptions): Promise<void> {
  const { model, guard, elisionInvariant } = scopedModel(game, operation, catalog);
  result.predicateMonotonicity = await verify({ model, property: "predicate-monotonicity", predicate: guard }, options);
  result.invariantPreservation = await verify({ model, property: "invariant-preservation", operation: "replay" }, options);
  result.preconditionStability = await verify({ model, property: "precondition-stability", operation: "operation", concurrentOperation: "concurrent" }, options);
  result.commutativity = await verify({ model, property: "commutativity", operation: "replay", concurrentOperation: "concurrent" }, options);
  // Prove a guard tautology using a fresh marker, not a stability implication (which can be vacuous).
  const marker = "guardHolds";
  const tautology: SemanticModel = {
    ...model, fields: { ...model.fields, [marker]: "bool" },
    invariant: and(model.invariant!, field(marker)),
    transitions: { test: { assignments: { [marker]: guard } } },
  };
  result.predicateAlwaysTrue = await verify({ model: tautology, property: "invariant-preservation", operation: "test" }, options);
  // Direct Game::check/admit callers may provide a state outside declared
  // bounds. An action can repair that state before the final bounds check,
  // so bounds-specific truth alone cannot justify deleting its guard.
  result.predicateTrueForAllU32Inputs = result.predicateAlwaysTrue.status === "proven"
    ? await verify({ model: { ...tautology, invariant: and(elisionInvariant, field(marker)) },
      property: "invariant-preservation", operation: "test" }, options)
    : result.predicateAlwaysTrue;
}

/**
 * An input with one writer and no concurrent replay: a device event or reaction of a game with a partial root, or the root class's
 * event or request rule. Bounds, overflow and all-or-nothing execution as for replayed events; LVar reads are
 * variables over their ranges; recorded reads are fixed inputs over the read field's range.
 */
async function verifySingleWriter(game: GameModel, input: Input, result: ScopedOperationVerification,
  catalog: Catalog, options: VerificationOptions): Promise<void> {
  const space = new Space();
  const state = stateVars(game, space);
  const reserve = reserveVars(game, space, state);
  // A reaction's guard reads no LVar: a timeline event's replay records no read, so one is unsupported.
  const lvars = input.role === "reaction" ? undefined : new Lvars(space, "l", game, catalog);
  const values = captureVars(game, input, space, "a", catalog);
  const guard = guardOf(game, input.predicates, values, state, lvars, space);
  const apply = actionsOf(game, input.apply, values, state, catalog, reserve, space);

  const domain = and(...space.domain);
  const after = and(...game.fields.map((item, index) => bounded(apply.state[index], item.min ?? 0, item.max ?? wordMax)));
  withinBudget([domain, guard, apply.valid, after]);
  const order = and(scope(domain, "left"), scope(domain, "right"), ...Object.keys(space.fields).filter(name => !space.free.has(name))
    .map(name => bin(space.growing.has(name) ? "le" : "eq", { kind: "field", name, scope: "left" }, { kind: "field", name, scope: "right" })));
  result.predicateMonotonicity = await verify({ model: { fields: space.fields, invariant: domain, order, transitions: {} },
    property: "predicate-monotonicity", predicate: guard }, options);
  result.invariantPreservation = await implies(space, and(domain, guard, apply.valid), after, options);
  result.predicateAlwaysTrue = await implies(space, domain, guard, options);
  result.predicateTrueForAllU32Inputs = result.predicateAlwaysTrue.status === "proven"
    ? await implies(space, and(...space.elision), guard, options) : result.predicateAlwaysTrue;
  // What a callback chose is any value, so a counterexample through it is not one (tet/docs/callback-handlers.md).
  const callback = runsCallback(input);
  for (const key of ["predicateMonotonicity", "invariantPreservation", "predicateAlwaysTrue", "predicateTrueForAllU32Inputs"] as const) {
    result[key] = callbackSafe(result[key], callback);
  }
}

/**
 * Whether each input's outputs stay in their declared ranges, reading the catalog's widened keys over u32. In a game with a full root, an
 * event may also send from its merge, which runs when its guard fails.
 */
async function verifyOutputs(game: GameModel, input: Input, replayed: boolean, catalog: Catalog,
  options: VerificationOptions): Promise<Map<string, VerificationResult>> {
  const paths = [input.apply, ...replayed ? input.reconcile ?? [] : []];
  const keys = [...new Set(paths.flatMap(items => outputKeys(game, items)))];
  const results = new Map<string, VerificationResult>();
  if (!keys.length) return results;
  try {
    for (const [index, items] of paths.entries()) {
      const space = new Space();
      const state = stateVars(game, space);
      const reserve = replayed ? undefined : reserveVars(game, space, state);
      const values = captureVars(game, input, space, "a", catalog);
      const lvars = replayed || input.role === "reaction" ? undefined : new Lvars(space, "l", game, catalog);
      // A merge runs without the guard; dropping the guard there only widens the premise.
      const guard = index === 0 ? guardOf(game, input.predicates, values, state, lvars, space) : yes;
      const actions = actionsOf(game, items, values, state, catalog, reserve, space);
      for (const key of keys) {
        const holds = actions.outputs.filter(item => item.key === key).map(item => item.holds);
        if (!holds.length) continue;
        const proved = await implies(space, and(...space.domain, guard, actions.valid), and(...holds), options);
        const result = label(callbackSafe(proved, runsCallback(input)),
          `${input.located} sends ${key} outside its declared range`);
        if (results.get(key)?.status !== "disproven") results.set(key, combine([results.get(key) ?? proven, result]));
      }
    }
  } catch (error) {
    if (error instanceof VerificationTimeout) throw error;
    const failed = unknown(error instanceof Error ? error.message : String(error));
    for (const key of keys) results.set(key, failed);
  }
  return results;
}

/**
 * How much Z3 may do for one query. Every proof of the repo's games takes less (at most 252,000); more would slow the
 * largest builds, as it goes to counterexamples never found (measured 2026-12-11).
 */
const scopedResourceLimit = 400_000;

/**
 * Verify every class of one package. First, in rounds, what each input sends is proven within its declared ranges
 * (reading every value whose senders are not yet proven over u32); then each input is verified with the proven
 * values narrowed to their ranges. Then the root class's `once` timeline events and field reports.
 */
export async function verifyScopedPackage(classes: readonly GameModel[], options: VerificationOptions = {}): Promise<ScopedPackageVerification> {
  options = { ...options, resourceLimit: options.resourceLimit ?? scopedResourceLimit };
  const open = catalogOf(classes);
  const plans = classes.map(game => {
    const partial = game.package?.kind === "partial";
    const root = isRootClass(game);
    const device = !partial && !root;
    // Under remoteReconciliation "never" a full root never re-judges a device's local part: local fields have one
    // writer, as under a partial root, and only the merge action of a dropped global part runs later
    // (neighborhood-interactions.md#remote-reconciliation).
    // A game without package metadata is a single-object game, replayed whole.
    const final = game.package !== undefined && (game.package.remoteReconciliation ?? "never") === "never";
    return { game, inputs: inputsOf(game, open).map(input => ({ input,
      merged: device && input.role === "event",
      replayed: device && !final && input.role !== "root-event" && input.role !== "request" })) };
  });
  // Rounds: a key is narrowed once every sender is proven to keep it in range, reading only keys narrowed in earlier
  // rounds, so no proof relies on itself. Keys never proven stay widened.
  const senders = plans.flatMap(({ game, inputs }) => inputs.map(({ input, merged }) =>
    ({ game, input, merge: merged, results: new Map<string, VerificationResult>() })));
  const produced = new Set(senders.flatMap(({ game, input, merge }) =>
    [input.apply, ...merge ? input.reconcile ?? [] : []].flatMap(items => outputKeys(game, items))));
  const narrowed = new Set<string>();
  const unproven = () => new Set([...produced].filter(key => !narrowed.has(key)));
  for (;;) {
    const round = catalogOf(classes, unproven());
    for (const sender of senders) {
      if ([...sender.results.values()].every(item => item.status === "proven") && sender.results.size) continue;
      sender.results = await verifyOutputs(sender.game, sender.input, sender.merge, round, options);
    }
    const proved = [...unproven()].filter(key => senders.every(sender =>
      sender.results.get(key)?.status !== "disproven" && sender.results.get(key)?.status !== "unknown"));
    if (!proved.length) break;
    for (const key of proved) narrowed.add(key);
  }
  const widened = unproven();
  const outputs = new Map(senders.map(({ input, results }) =>
    [input, seedSafe(combine([...results.values()]), usesRandom([input]))]));
  const catalog = catalogOf(classes, widened);

  const verified: ScopedOperationVerification[][] = [];
  for (const { game, inputs } of plans) {
    const random = usesRandom(inputs.flatMap(item => item.input.operation ? [item.input] : []));
    const results: ScopedOperationVerification[] = [];
    for (const { input, replayed } of inputs) {
      const result = emptyResult(game, input, replayed);
      result.outputBounds = outputs.get(input)!;
      try {
        if (input.operation?.contribution) {
          result.guaranteedEffectPreservation = unknown("Stable ledger retention is enforced by construction, outside the scalar SMT model");
        }
        if (replayed && input.role === "event") {
          await verifyReplayed(game, input.operation!, result, catalog, options);
        } else {
          await verifySingleWriter(game, input, result, catalog, options);
          if (replayed) {
            result.preconditionStability = result.commutativity = unknown("A reaction in a game with a full root is a history operation applied once per timeline event, its guard inside its action; its stability is not checked (tet/docs/partial-root-games.md#open-questions)");
          }
        }
      } catch (error) {
        if (error instanceof VerificationTimeout) throw error;
        const failed = unknown(error instanceof Error ? error.message : String(error));
        result.predicateMonotonicity = result.invariantPreservation = result.preconditionStability = result.commutativity = result.predicateAlwaysTrue = result.predicateTrueForAllU32Inputs = failed;
      }
      // Random capture values are overapproximated independently; not every solver valuation need be seed-reachable.
      for (const key of ["predicateMonotonicity", "invariantPreservation", "preconditionStability", "commutativity", "predicateAlwaysTrue", "predicateTrueForAllU32Inputs"] as const) {
        result[key] = seedSafe(result[key], random || usesRandom([input]));
      }
      results.push(result);
    }
    verified.push(results);
  }
  const rootPlan = plans.find(plan => isRootClass(plan.game));
  const root = rootPlan && await verifyRoot(rootPlan.game, rootPlan.inputs.map(item => item.input), catalog, options);
  return { classes: verified, ...(root ? { root } : {}) };
}

export async function verifyScopedGame(game: GameModel, options: VerificationOptions = {}): Promise<ScopedOperationVerification[]> {
  return (await verifyScopedPackage([game], options)).classes[0];
}

/** Whether input `index` fires a property's event (emits a timeline event, changes a field) given its lowering. */
type Fires = (index: number, lowered: { guard: Expr; valid: Expr; state: readonly Expr[] }, before: readonly Expr[]) => Expr;

/**
 * That `fires` holds at most once in a run, over the root's inputs in arrival order. C(s): no candidate fires for
 * any data and any later LVar values. (1) After a candidate fires, C holds: with fresh data and grown LVars no
 * candidate fires on its result. (2) Every root input keeps C: from a state where candidate j does not fire for some
 * data and LVars, no input that leaves its own event unfired makes j fire for the same data and LVars. The universal
 * C is instantiated at the conclusion's data, which only weakens the premise.
 */
async function atMostOnce(game: GameModel, inputs: readonly Input[], candidates: readonly number[], fires: Fires,
  catalog: Catalog, options: VerificationOptions, what: string): Promise<VerificationResult> {
  const results: VerificationResult[] = [];
  const lower = (space: Space, index: number, values: Map<string, Expr>, state: readonly Expr[], lvars: Lvars) => {
    const guard = guardOf(game, inputs[index].predicates, values, state, lvars, space);
    const actions = actionsOf(game, inputs[index].apply, values, state, catalog, undefined, space);
    return { guard, valid: actions.valid, state: actions.state };
  };
  try {
    for (const first of candidates) {
      const space = new Space();
      const state = stateVars(game, space);
      const now = new Lvars(space, "l", game, catalog);
      const fired = lower(space, first, captureVars(game, inputs[first], space, "a", catalog), state, now);
      const later = new Lvars(space, "m", game, catalog);
      const again = candidates.map(next =>
        fires(next, lower(space, next, captureVars(game, inputs[next], space, `b${next}_`, catalog), fired.state, later), fired.state));
      const premise = and(fires(first, fired, state), later.grows(now));
      const result = await implies(space, and(...space.domain, premise), not(or(...again)), options).then(item => callbackSafe(item, candidates.some(next => runsCallback(inputs[next]))));
      results.push(label(result, `after ${inputs[first].located} ${what}, a later root input can ${what} again`));
      if (result.status !== "proven") return combine(results);
    }
    for (const [index, input] of inputs.entries()) {
      const space = new Space();
      const state = stateVars(game, space);
      const now = new Lvars(space, "l", game, catalog);
      const step = lower(space, index, captureVars(game, input, space, "a", catalog), state, now);
      const later = new Lvars(space, "m", game, catalog);
      const reopened = candidates.map(next => {
        const values = captureVars(game, inputs[next], space, `b${next}_`, catalog);
        return and(not(fires(next, lower(space, next, values, state, later), state)),
          fires(next, lower(space, next, values, step.state, later), step.state));
      });
      const quiet = candidates.includes(index) ? not(fires(index, step, state)) : yes;
      const premise = and(step.guard, step.valid, quiet, later.grows(now));
      const result = await implies(space, and(...space.domain, premise), not(or(...reopened)), options)
        .then(item => callbackSafe(item, [index, ...candidates].some(next => runsCallback(inputs[next]))));
      results.push(label(result, `${input.located} can make a root input ${what} again after it no longer could`));
      if (result.status !== "proven") return combine(results);
    }
  } catch (error) {
    if (error instanceof VerificationTimeout) throw error;
    return unknown(error instanceof Error ? error.message : String(error));
  }
  return combine(results);
}

/** Whether each timeline event is emitted at most once, and per-field reports, over the root's events and request rules. */
async function verifyRoot(game: GameModel, all: readonly Input[], catalog: Catalog, options: VerificationOptions): Promise<ScopedRootVerification> {
  const inputs = all.filter(input => input.role === "root-event" || input.role === "request");
  const random = usesRandom(inputs);
  const timelineEvents: ScopedTimelineEventVerification[] = [];
  for (const note of catalog.timelineEvents.values()) {
    const emitters = inputs.flatMap((input, index) =>
      input.apply.some(item => item.kind === "push" && item.code === note.code) ||
      callbackEffects(game, input.apply).some(effect => effect.kind === "push" && effect.code === note.code) ? [index] : []);
    const once = emitters.length === 0 ? proven : await atMostOnce(game, inputs, emitters,
      (_, lowered) => and(lowered.guard, lowered.valid), catalog, options, `emit "${note.name}"`);
    // A callback may be all that is in the way; the other inputs may still break it by themselves.
    const callbacks = once.status === "unknown" ? inputs.filter(runsCallback) : [];
    const rest = inputs.filter(input => !callbacks.includes(input));
    const without = callbacks.length ? await atMostOnce(game, rest, emitters.flatMap(index => rest.includes(inputs[index]) ? [rest.indexOf(inputs[index])] : []),
      (_, lowered) => and(lowered.guard, lowered.valid), catalog, options, `emit "${note.name}"`) : once;
    timelineEvents.push({ timelineEvent: note.name, declaredOnce: note.once, emitters: emitters.map(index => inputs[index].name),
      once: seedSafe(without.status === "disproven" ? without : once, random),
      ...(callbacks.length && without.status === "proven" ? { callbacks: callbacks.map(input => input.name) } : {}) });
  }
  const fields: ScopedRootFieldReport[] = [];
  for (const [code, item] of game.fields.entries()) {
    // Params are immutable; a scheduled event's hidden due time is the build's, not the author's.
    if (item.section !== "state" || item.name.includes("__")) continue;
    // A JS callback may write any field of the state it names.
    const writers = inputs.flatMap((input, index) => callbackWrites(game, input.apply, item.scope) || input.apply.some(action =>
      action.code === code + 1 && ["set", "add", "subtract", "subtractClamped", "addClamped", "schedule"].includes(action.kind))
      ? [index] : []);
    let neverDecreases: VerificationResult = proven;
    try {
      for (const index of writers) {
        const space = new Space();
        const state = stateVars(game, space);
        const values = captureVars(game, inputs[index], space, "a", catalog);
        const guard = guardOf(game, inputs[index].predicates, values, state, new Lvars(space, "l", game, catalog), space);
        const actions = actionsOf(game, inputs[index].apply, values, state, catalog, undefined, space);
        const result = callbackSafe(await implies(space, and(...space.domain, guard, actions.valid),
          bin("ge", actions.state[code], state[code]), options), runsCallback(inputs[index]));
        neverDecreases = label(result, `${inputs[index].located} lowers ${item.name}`);
        if (result.status !== "proven") break;
      }
    } catch (error) {
      if (error instanceof VerificationTimeout) throw error;
      neverDecreases = unknown(error instanceof Error ? error.message : String(error));
    }
    const writtenOnce = writers.length === 0 ? proven : await atMostOnce(game, inputs, writers,
      (_, lowered, before) => and(lowered.guard, lowered.valid, not(bin("eq", lowered.state[code], before[code]))),
      catalog, options, `change ${item.name}`);
    fields.push({ field: item.name, neverDecreases: seedSafe(neverDecreases, random), writtenOnce: seedSafe(writtenOnce, random) });
  }
  return { deviceClass: game.classInfo?.name ?? "game", timelineEvents, fields };
}

/** Only eliminate a universally true predicate. Never promote authorization or scalar effects to a ledger contribution. */
export function applyScopedVerification(game: GameModel, results: ScopedOperationVerification[], diagnostics: ts.Diagnostic[]): void {
  for (const [index, operation] of game.operations.entries()) {
    const result = results[index];
    const node = operation.sourceNode;
    // Evaluating a seeded capture also validates context.id.sequence != 0.
    // The scalar SMT model assumes a captured value exists; proving its numeric
    // comparison tautological does not prove that the caller supplied a seed.
    const needsSeed = operationPredicates(game, operation).some(predicate =>
      predicate.capture && operation.captures?.some(capture =>
        capture.code === predicate.capture && !capture.payloadWord));
    if (operation.predicate && !needsSeed && result.predicateTrueForAllU32Inputs.status === "proven") {
      operation.predicate = 0;
      operation.predicates = [];
      result.predicateElided = true;
    }
    // Stability matters only where a concurrent replay exists.
    if (!node || operation.contribution || !result.replayed || result.preconditionStability.status === "proven") continue;
    const proof = result.preconditionStability;
    diagnostics.push({
      file: node.getSourceFile(), start: node.getStart(), length: node.getWidth(), source: "GAME",
      category: ts.DiagnosticCategory.Warning, code: proof.status === "disproven" ? 1001 : 1003,
      messageText: `${operation.name} -> ${operation.name}Dependency: ${proof.status === "disproven"
        ? `A concurrent operation can invalidate the effective precondition in the bounded game model. Counterexample: ${JSON.stringify(proof.counterexample)}`
        : `Precondition stability is unverified. ${proof.reason}`}`,
    });
  }
}

/** A `once` timeline event the verifier did not prove is an error at its declaration, or by JS callbacks alone a warning (GAME1012). */
export function applyRootVerification(game: GameModel, root: ScopedRootVerification | undefined, diagnostics: ts.Diagnostic[]): void {
  for (const result of root?.timelineEvents ?? []) {
    if (!result.declaredOnce || result.once.status === "proven") continue;
    const node = game.package?.timelineEvents?.find(item => item.name === result.timelineEvent)?.sourceNode;
    const detail = result.once.status === "disproven"
      ? `it is disproven: ${result.once.counterexample.check}. Counterexample: ${JSON.stringify(result.once.counterexample.states)}`
      : result.callbacks ? `that is not verified: the root class's JS callbacks (${result.callbacks.join(", ")}) may push it any number of times, ` +
        "or change what its guard reads" : `it is unverified: ${result.once.reason}`;
    diagnostics.push({
      file: node?.getSourceFile(), start: node?.getStart(), length: node?.getWidth(), source: "GAME",
      category: result.callbacks ? ts.DiagnosticCategory.Warning : ts.DiagnosticCategory.Error, code: onceCode,
      messageText: `Timeline event "${result.timelineEvent}" is declared once, but ${detail}`,
    });
  }
}
