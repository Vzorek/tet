import ts from "typescript";
import { verify } from "../verification/verifier.js";
import type { Expr as Term, StateTransition } from "../verification/model.js";
import {
  ruleArms, type Action, type CallbackPart, type Capture, type DeclaredInvariant, type GameModel, type InvariantAggregate, type InvariantField,
  type Operand, type Predicate, type RuleArm, type SharedValue, type TransactionRole,
} from "./game-model.js";
import type { BuiltSetup } from "./setup-file.js";

// What the build proves of a game's declared invariants against its rules (docs/rules.md#invariants), and the flow of
// its numbers for the build printout: which rules raise each field, which lower it, and which trades keep a total.

/**
 * GAME1035: a rule or the start breaks a declared invariant (a warning: invariants are advisory, the root reports what
 * breaks them), or the invariant never holds (an error: the declaration itself is wrong).
 */
export const invariantRulesCode = 1035;

/** A problem at a rule, or at the invariant itself (`node` undefined). */
export interface InvariantProblem {
  node?: ts.Node;
  /** The invariant's declaration, shown beside a problem at a rule. */
  declaration: ts.Node;
  message: string;
  /** The build could not tell, as the rule does what it does not model: "May break". */
  unsure?: boolean;
  /** An error: the invariant can never hold, whatever the devices hold. Every other problem is a warning. */
  malformed?: boolean;
}

type Game = GameModel;
type Interval = [lo: number, hi: number];

const u32 = 0xffffffff;
const idMax = 2 ** 48 - 1;
const literal = (value: number): Term => ({ kind: "int", value });
const add = (left: Term, right: Term): Term => ({ kind: "add", left, right });
const sub = (left: Term, right: Term): Term => ({ kind: "sub", left, right });
const and = (...operands: Term[]): Term => operands.length === 1 ? operands[0] : { kind: "and", operands };
const not = (operand: Term): Term => ({ kind: "not", operand });
const compare = (kind: "eq" | "le" | "ge" | "lt", left: Term, right: Term): Term => ({ kind, left, right });
const sum = (terms: Term[]): Term => terms.length ? terms.reduce(add) : literal(0);

/**
 * The symbolic state of one query: its variables, each with the range it may take, and whether a value had to be
 * left unknown (a JS callback, a container, a division), which makes a found break a "may break".
 */
class Query {
  readonly vars = new Map<string, Interval>();
  unknown = false;
  private opaque = 0;

  variable(name: string, [lo, hi]: Interval): Term {
    if (!this.vars.has(name)) this.vars.set(name, [lo, hi]);
    return { kind: "field", name };
  }

  /** A value the build does not model. */
  unmodelled(range: Interval = [-(2 ** 53), 2 ** 53]): Term {
    this.unknown = true;
    return this.variable(`?${++this.opaque}`, range);
  }

  range(term: Term): Interval {
    switch (term.kind) {
      case "int": return [Number(term.value), Number(term.value)];
      case "field": return this.vars.get(term.name) ?? [-(2 ** 53), 2 ** 53];
      case "add": case "sub": {
        const [a, b] = [this.range(term.left), this.range(term.right)];
        return term.kind === "add" ? [a[0] + b[0], a[1] + b[1]] : [a[0] - b[1], a[1] - b[0]];
      }
      case "ite": {
        const [a, b] = [this.range(term.then), this.range(term.else)];
        const { condition } = term;
        // least and most: the lesser or greater of the two at each end.
        if ((condition.kind === "le" || condition.kind === "ge") && condition.left === term.then && condition.right === term.else) {
          const pick = condition.kind === "le" ? Math.min : Math.max;
          return [pick(a[0], b[0]), pick(a[1], b[1])];
        }
        return [Math.min(a[0], b[0]), Math.max(a[1], b[1])];
      }
      default: return [0, 1];
    }
  }

  /** The lesser, decided by ranges where they decide it. */
  least(a: Term, b: Term): Term {
    const [ra, rb] = [this.range(a), this.range(b)];
    if (ra[1] <= rb[0]) return a;
    if (rb[1] <= ra[0]) return b;
    return { kind: "ite", condition: compare("le", a, b), then: a, else: b };
  }

  most(a: Term, b: Term): Term {
    const [ra, rb] = [this.range(a), this.range(b)];
    if (ra[0] >= rb[1]) return a;
    if (rb[0] >= ra[1]) return b;
    return { kind: "ite", condition: compare("ge", a, b), then: a, else: b };
  }

  clamp(x: Term, lo: Term, hi: Term): Term { return this.most(lo, this.least(x, hi)); }
}

/** One device in a query: its class, the values of its fields as the rule leaves them, and what its event recorded. */
class Device {
  readonly state = new Map<number, Term>();
  readonly captures = new Map<number, Term>();
  readonly conditions: Term[] = [];
  /** The fields its actions wrote. */
  readonly written = new Set<number>();

  constructor(readonly query: Query, readonly game: Game, readonly name: string, readonly shared: readonly SharedValue[]) {}

  /** Field `index` (1-based), or the game's shared value `-slot`, as it is now. */
  read(index: number): Term {
    const found = this.state.get(index);
    if (found) return found;
    const term = this.query.variable(this.label(index), this.domain(index));
    this.state.set(index, term);
    return term;
  }

  label(index: number): string {
    return index < 0 ? `game.${this.shared[-index - 1]?.name ?? -index}` : `${this.name}.${this.game.fields[index - 1]?.name ?? index}`;
  }

  domain(index: number): Interval {
    if (index < 0) {
      const value = this.shared[-index - 1];
      return [value?.min ?? 0, value?.max ?? u32];
    }
    const field = this.game.fields[index - 1];
    if (field?.codecKind === "device") return [0, idMax];
    if (field?.codecKind === "flag") return [0, 1];
    return [field?.min ?? 0, field?.max ?? u32];
  }

  record(captures: readonly Capture[] | undefined): void {
    for (const capture of captures ?? []) {
      if (this.captures.has(capture.code)) continue;
      this.captures.set(capture.code, capture.count > 1 || capture.list ? this.query.unmodelled()
        : this.query.variable(`${this.name}#${capture.name}`, capture.id ? [0, idMax] : [capture.min, capture.max]));
    }
  }

  operand(item: Operand): Term {
    const query = this.query;
    if (item.arith) {
      const [a, b, c] = item.arith.args.map(arg => this.operand(arg));
      switch (item.arith.op) {
        case "plus": return add(a, b);
        case "minus": return sub(a, b);
        case "least": return query.least(a, b);
        case "most": return query.most(a, b);
        case "clamp": return query.clamp(a, b, c);
        case "times": {
          const [ra, rb] = [query.range(a), query.range(b)];
          const k = ra[0] === ra[1] ? ra[0] : rb[0] === rb[1] ? rb[0] : undefined;
          const x = k === ra[0] && ra[0] === ra[1] ? b : a;
          if (k !== undefined && Math.abs(k) <= 16) {
            const terms = Array.from({ length: Math.abs(k) }, () => x);
            return k < 0 ? sub(literal(0), sum(terms)) : sum(terms);
          }
          return query.unmodelled();
        }
        default: return query.unmodelled();
      }
    }
    if (item.container || item.part) return query.unmodelled();
    if (item.valueField) return this.read(item.valueField);
    if (item.capture) return item.element ? query.unmodelled() : this.captures.get(item.capture) ?? query.unmodelled();
    if (item.self) return query.variable(`${this.name}.id`, [1, idMax]);
    if (item.counterpart) return query.variable(`${this.name}.other`, [1, idMax]);
    if (item.holds) {
      const tests = item.holds.map(index => this.test(this.game.predicates[index - 1]));
      return tests.every(test => test) ? { kind: "ite", condition: and(...tests as Term[]), then: literal(1), else: literal(0) }
        : query.unmodelled([0, 1]);
    }
    return literal(item.value);
  }

  /** A test as a term, or undefined for one the build does not model (time, shared values, JS): it is left out. */
  test(predicate: Predicate | undefined): Term | undefined {
    if (!predicate) return;
    const value = () => this.operand(predicate);
    switch (predicate.source) {
      case "field":
        if (predicate.test && predicate.test !== "atLeast") return;
        return compare("ge", this.read(predicate.code), value());
      case "atMost": return compare("le", this.read(predicate.code), value());
      case "capture": return this.captures.has(predicate.code) ? compare("ge", this.captures.get(predicate.code)!, value()) : undefined;
      case "captureAtMost": return this.captures.has(predicate.code) ? compare("le", this.captures.get(predicate.code)!, value()) : undefined;
      case "absent": return this.captures.has(predicate.code) ? compare("eq", this.captures.get(predicate.code)!, literal(0)) : undefined;
      case "equal": return compare("eq", this.read(predicate.code), value());
      case "differs": return not(compare("eq", this.read(predicate.code), value()));
      case "due": return compare("ge", this.read(predicate.code), literal(1));
      default: return;
    }
  }

  assume(predicates: readonly number[]): void {
    for (const index of predicates) {
      const term = this.test(this.game.predicates[index - 1]);
      if (term) this.conditions.push(term);
    }
  }

  /**
   * Makes the actions in turn. In a transaction's half a number's change is exact, and one past a field's limit refuses
   * the trade, so the query assumes it within; elsewhere, and for the clamped kinds, a change stops at the limits.
   */
  apply(actions: readonly Action[], trade: boolean): void {
    const query = this.query;
    for (const action of actions) {
      switch (action.kind) {
        case "set": case "add": case "subtract": case "addClamped": case "subtractClamped": case "share": {
          const index = action.kind === "share" ? -action.code : action.code;
          if (action.kind === "share" && action.slot) {
            this.unknownWrites([]);
            continue;
          }
          const old = this.read(index);
          const amount = this.operand(action);
          const raw = action.kind === "set" ? amount
            : action.kind === "subtract" || action.kind === "subtractClamped" || (action.kind === "share" && action.subtract)
              ? sub(old, amount) : add(old, amount);
          const [lo, hi] = this.domain(index);
          const exact = trade && action.kind !== "addClamped" && action.kind !== "subtractClamped" && action.kind !== "share";
          if (exact) this.conditions.push(compare("ge", raw, literal(lo)), compare("le", raw, literal(hi)));
          this.state.set(index, exact ? raw : query.clamp(raw, literal(lo), literal(hi)));
          this.written.add(index);
          break;
        }
        case "schedule":
          this.state.set(action.code, query.unmodelled(this.domain(action.code)));
          break;
        case "callback": {
          const parts = this.game.callbacks?.[action.code - 1]?.parts ?? [];
          this.unknownWrites(parts);
          break;
        }
        default: break;
      }
    }
  }

  /** A JS callback that names a part of the state may write each number in it. */
  private unknownWrites(parts: readonly string[]): void {
    this.game.fields.forEach((field, i) => {
      if ((field.section ?? "state") === "state" && (!parts.length || parts.includes(field.scope ?? "local"))) {
        this.state.set(i + 1, this.query.unmodelled(this.domain(i + 1)));
      }
    });
  }
}

/** Whether an action may change field `index` (1-based; `-slot` a shared value) of its class. */
function writes(game: Game, action: Action, index: number): boolean {
  if (action.kind === "share") return index === -action.code || (index < 0 && !!action.slot);
  if (action.kind === "callback") {
    const field = index > 0 ? game.fields[index - 1] : undefined;
    return !!field && (field.section ?? "state") === "state" &&
      !!game.callbacks?.[action.code - 1]?.parts.includes((field.scope ?? "local") as CallbackPart);
  }
  return ["set", "add", "subtract", "addClamped", "subtractClamped", "schedule"].includes(action.kind) && action.code === index;
}
/** A rule's short name: its event's, or an encounter's or tick's, `enter(truck)` and `every(1 s)`, without its guard. */
/** A rule's short name: its event's, or an encounter's `enter(truck)` without its guard. */
function ruleName(op: { name: string; event?: string }): string {
  const name = op.event ?? op.name;
  return /^(enter|leave|every)\(/.test(name) ? name.replace(/,.*$/s, ")") : name;
}

/** A rule of one device: an event's (or an arm's), a merge, a reaction, a request's rule. */
interface Rule {
  cls: number; label: string; node?: ts.Node; predicates: number[]; apply: Action[]; captures?: Capture[];
}

function rulesOf(games: readonly Game[]): Rule[] {
  const notes = games[0]?.package?.timelineEvents ?? [];
  return games.flatMap((game, cls): Rule[] => [
    ...game.operations.flatMap(op => {
      const predicates = op.predicates ?? (op.predicate ? [op.predicate] : []);
      const label = ruleName(op);
      return [
        { cls, label, node: op.armNode ?? op.sourceNode, predicates, apply: op.apply, captures: op.captures },
        ...op.merge ? [{ cls, label: `the merge of ${label}`, node: op.sourceNode, predicates: [], apply: op.merge.apply, captures: op.captures }] : [],
      ];
    }),
    ...(game.reactions ?? []).flatMap(reaction => ruleArms(reaction).map(arm => ({
      cls, label: `the reaction to ${notes.find(note => note.code === reaction.timelineEvent)?.name ?? "a timeline event"}`,
      node: reaction.sourceNode, predicates: arm.predicates, apply: arm.apply,
      captures: [...notes.find(note => note.code === reaction.timelineEvent)?.data ?? [], ...reaction.physical ?? []],
    }))),
    ...(game.requests ?? []).flatMap(request => ruleArms(request).map(arm => ({
      cls, label: `the request ${request.name}`, node: request.sourceNode, predicates: arm.predicates, apply: arm.apply,
      captures: request.captures,
    }))),
  ]);
}

/** A transaction's two halves as one rule over two devices: each way its arms can go. */
interface Trade {
  name: string; node?: ts.Node; initiator: number; responder: number;
  start: { predicates: number[]; args: Operand[]; captures?: Capture[] }[];
  roles: [TransactionRole, TransactionRole];
}

function tradesOf(games: readonly Game[]): Trade[] {
  const trades: Trade[] = [];
  games.forEach((game, initiator) => {
    for (const role of game.transactions ?? []) {
      if (role.role !== "initiator") continue;
      const responder = role.counterpart;
      const other = games[responder]?.transactions?.find(item => item.code === role.code && item.role === "responder");
      if (!other) continue;
      const start = game.operations.filter(op => op.start?.code === role.code).map(op => ({
        predicates: op.predicates ?? (op.predicate ? [op.predicate] : []), args: op.start!.args, captures: op.captures,
      }));
      trades.push({ name: role.name, node: role.sourceNode ?? other.sourceNode, initiator, responder, start, roles: [role, other] });
    }
  });
  return trades;
}

/** One way a trade settles: both devices, after both halves. */
interface Settled { query: Query; devices: [Device, Device]; conditions: Term[] }

function settle(games: readonly Game[], shared: readonly SharedValue[], trade: Trade, path: {
  start: Trade["start"][number] | undefined; settled: RuleArm | undefined; respond: RuleArm | undefined;
}): Settled {
  const query = new Query();
  const [role, other] = trade.roles;
  const name = (cls: number) => games[cls].classInfo?.name ?? "game";
  const first = new Device(query, games[trade.initiator], name(trade.initiator), shared);
  const second = new Device(query, games[trade.responder],
    trade.initiator === trade.responder ? `${name(trade.responder)}'` : name(trade.responder), shared);
  // The messages: the data and the offer the initiator makes, the answer the responder makes, each entry stopping at
  // its declared min and max. Both read the fields as they are before the trade's writes, which are held back.
  // The start's guard is left out: its event's own writes come between it and the trade.
  first.record(path.start?.captures);
  const entries = new Map<number, Term>();
  const message = (capture: Capture, value: Term | undefined) => entries.set(capture.code, value === undefined
    ? query.unmodelled([capture.min, capture.max]) : query.clamp(value, literal(capture.min), literal(capture.max)));
  [...role.data, ...role.offer].forEach((capture, i) =>
    message(capture, path.start?.args[i] ? first.operand(path.start.args[i]) : undefined));
  // The answer is made from the offer; from here on, a capture is an entry of the messages.
  for (const [code, term] of entries) second.captures.set(code, term);
  role.answer.forEach((capture, i) => message(capture, other.reply?.[i] ? second.operand(other.reply[i]) : undefined));
  first.captures.clear();
  for (const device of [first, second]) for (const [code, term] of entries) device.captures.set(code, term);
  second.record(other.respond?.physical);
  second.assume(path.respond?.predicates ?? []);
  first.assume(role.check?.predicates ?? []);
  first.assume(path.settled?.predicates ?? []);
  // Each half writes its own device, at the settle.
  first.apply(path.settled?.apply ?? [], true);
  second.apply(path.respond?.apply ?? [], true);
  return { query, devices: [first, second], conditions: [...first.conditions, ...second.conditions] };
}

function pathsOf(trade: Trade) {
  const [role, other] = trade.roles;
  const settled = role.settled ? ruleArms({ predicates: [], ...role.settled }) : [undefined];
  const respond = other.respond ? ruleArms(other.respond) : [undefined];
  const starts = trade.start.length ? trade.start : [undefined];
  return starts.flatMap(start => settled.flatMap(s => respond.map(r => ({ start, settled: s, respond: r }))));
}

/** A field of an invariant as a device's index: the field's, or minus the shared value's slot. */
const indexOf = (field: InvariantField) => field.shared ? -field.shared : field.field!;

/**
 * Asks Z3 whether a quantity can differ after a rule from before it (`before` and `after`, terms over the state before),
 * assuming the ranges of the query's variables, `conditions` and `assumed`. Undefined: it cannot; else a witness made
 * by `shown` of the state before, or "unknown".
 */
async function canChange(query: Query, conditions: Term[], before: Term, after: Term, assumed: Term[], resourceLimit: number | undefined,
  shown: (values: Record<string, string | boolean>) => string = () => ""): Promise<string | undefined> {
  // As an invariant's preservation: `#m`, the measure, is `#k` before; the rule sets it to the measure after.
  const fields: Record<string, "int"> = { "#m": "int", "#k": "int" };
  for (const name of query.vars.keys()) fields[name] = "int";
  const ranges = [...query.vars].flatMap(([name, [lo, hi]]) => [
    compare("ge", { kind: "field", name }, literal(lo)), compare("le", { kind: "field", name }, literal(hi))]);
  const measure: Term = { kind: "field", name: "#m" };
  const transition: StateTransition = {
    precondition: and(...ranges, ...conditions, ...assumed, compare("eq", measure, before)),
    assignments: { "#m": after },
  };
  const result = await verify({
    model: { fields, invariant: compare("eq", measure, { kind: "field", name: "#k" }), transitions: { rule: transition } },
    property: "invariant-preservation", operation: "rule",
  }, { resourceLimit });
  if (result.status === "proven") return;
  if (result.status === "unknown") return "unknown";
  return shown(result.counterexample.states.before ?? {});
}

/**
 * Checks the declared invariants against the rules and the setups (docs/rules.md#invariants). `resourceLimit` 0 skips
 * what needs the solver: the checks of the rules.
 */
export async function invariantProblems(games: readonly Game[], setups: readonly BuiltSetup[], resourceLimit?: number):
  Promise<InvariantProblem[]> {
  const declared = games[0]?.package?.declaredInvariants ?? [];
  const shared = games[0]?.package?.shared ?? [];
  const problems: InvariantProblem[] = [];
  for (const invariant of declared) {
    if (invariant.kind === "compare") problems.push(...neverHolds(games, invariant));
    if (invariant.kind === "exactlyOne") problems.push(...startHolders(games, invariant, setups));
    if (resourceLimit === 0 || (invariant.kind !== "conserved" && invariant.kind !== "exactlyOne")) continue;
    problems.push(...await ruleProblems(games, shared, invariant, resourceLimit));
  }
  return problems;
}

/** What an aggregate can be, over any number of devices, each field in its range. */
function aggregateRange(games: readonly Game[], aggregate: InvariantAggregate): Interval {
  const fieldRange = (field: InvariantField): Interval => {
    if (field.shared) {
      const value = games[0]?.package?.shared?.[field.shared - 1];
      return [value?.min ?? 0, value?.max ?? u32];
    }
    const found = games[field.cls]?.fields[field.field! - 1];
    return [found?.min ?? 0, found?.codecKind === "device" ? idMax : found?.max ?? u32];
  };
  switch (aggregate.kind) {
    case "literal": return [aggregate.value, aggregate.value];
    case "count": return [0, Infinity];
    case "total": return [0, aggregate.fields.some(field => fieldRange(field)[1] > 0) ? Infinity : 0];
    default: {
      // 0 with no device.
      const [lo, hi] = fieldRange(aggregate.field);
      return [Math.min(0, lo), Math.max(0, hi)];
    }
  }
}

function neverHolds(games: readonly Game[], invariant: Extract<DeclaredInvariant, { kind: "compare" }>): InvariantProblem[] {
  const [left, right] = [aggregateRange(games, invariant.left), aggregateRange(games, invariant.right)];
  const can = invariant.op === "atMost" ? left[0] <= right[1] : invariant.op === "atLeast" ? left[1] >= right[0]
    : left[0] <= right[1] && right[0] <= left[1];
  if (can) return [];
  const span = ([lo, hi]: Interval) => lo === hi ? `${lo}` : hi === Infinity ? `at least ${lo}` : `${lo} to ${hi}`;
  return [{ declaration: invariant.node, malformed: true, message: `Invariant "${invariant.name}" never holds: its left side is ` +
    `${span(left)} and its right side ${span(right)}, whatever the devices hold.` }];
}

/**
 * Whether exactly one device can hold the field at the start: no device does when every device starts at 0; with
 * setups, how many of their devices start with a value other than 0.
 */
function startHolders(games: readonly Game[], invariant: Extract<DeclaredInvariant, { kind: "exactlyOne" }>,
  setups: readonly BuiltSetup[]): InvariantProblem[] {
  const { field } = invariant;
  if (field.shared) return [];
  const game = games[field.cls];
  const found = game?.fields[field.field! - 1];
  const init = found?.initializer;
  const className = game?.classInfo?.name ?? "game";
  if (!found || !init || init.kind === "random") return [];
  if (init.kind === "literal" && init.value === 0) {
    return [{ declaration: invariant.node, message: `Invariant "${invariant.name}" does not hold at the start: ` +
      `${field.label} starts at 0 on every device, so none holds it. Give one device a start other than 0 in the setup.` }];
  }
  const problems: InvariantProblem[] = [];
  for (const setup of setups) {
    let [lo, hi] = [0, 0];
    for (const line of setup.devices.split("\n").filter(Boolean)) {
      const words = line.split(" ");
      const at = words.findIndex(word => !/^(name|colour|marking|manual|uid)(=|$)/.test(word) && !/^[0-9a-f]{12}$/.test(word));
      if (words[at] !== className) continue;
      const head = words.slice(0, at);
      const manual = head.find(word => word.startsWith("manual"));
      const [rowLo, rowHi] = manual ? (() => {
        const [min, max] = manual === "manual" ? ["1", ""] : manual.slice("manual=".length).split("-");
        return [Number(min), max === "" ? Infinity : Number(max)];
      })() : head.some(word => word.startsWith("name=") || /^[0-9a-f]{12}$/.test(word)) ? [1, 1] : [0, Infinity];
      const value = init.kind === "literal" ? String(init.value)
        : [...words.slice(at + 1), ...setup.values.split(" ")].find(word => word.startsWith(`${init.name}=`))?.slice(init.name.length + 1);
      if (value === undefined) {
        hi += rowHi;
      } else if (value !== "0") {
        lo += rowLo;
        hi += rowHi;
      }
    }
    if (lo <= 1 && 1 <= hi) continue;
    problems.push({ declaration: invariant.node, message: `Invariant "${invariant.name}" does not hold at the start of setup ` +
      `${setup.number} (${setup.name}): ${lo === 0 ? "none" : lo === hi ? lo : `at least ${lo}`} of its devices of ` +
      `class ${className} start with ${field.label} other than 0.` });
  }
  return problems;
}

/** Each rule and trade that changes the invariant's fields, against it. */
async function ruleProblems(games: readonly Game[], shared: readonly SharedValue[],
  invariant: Extract<DeclaredInvariant, { kind: "conserved" | "exactlyOne" }>, resourceLimit?: number): Promise<InvariantProblem[]> {
  const fields = invariant.kind === "conserved" ? invariant.fields : [invariant.field];
  const what = invariant.kind === "conserved" ? `the total of ${fields.map(item => item.label).join(", ")}` : `who holds ${fields[0].label}`;
  const mine = (cls: number) => fields.filter(field => field.shared || field.cls === cls).map(indexOf);
  const measure = (device: Device, after: boolean): Term[] => mine(games.indexOf(device.game)).map(index => {
    const value = after ? device.read(index) : device.query.variable(device.label(index), device.domain(index));
    return invariant.kind === "conserved" ? value
      : { kind: "ite", condition: compare("eq", value, literal(0)), then: literal(0), else: literal(1) };
  });
  const witness = (labels: string[]) => (values: Record<string, string | boolean>) => {
    const shown = labels.filter(label => label in values).map(label => `${label} = ${values[label]}`);
    return shown.length ? ` For example from ${shown.join(", ")}.` : "";
  };
  const problems: InvariantProblem[] = [];
  const report = (node: ts.Node | undefined, found: string, unknown: boolean, text: string) => {
    const unsure = unknown || found === "unknown";
    problems.push({ node, declaration: invariant.node, unsure, message: `${unsure ? "May break" : "Breaks"} invariant ` +
      `"${invariant.name}": ${text}${found === "unknown" ? " The solver could not tell." : found}` });
  };

  for (const rule of rulesOf(games)) {
    const indexes = mine(rule.cls);
    if (!rule.apply.some(action => indexes.some(index => writes(games[rule.cls], action, index)))) continue;
    const query = new Query();
    const device = new Device(query, games[rule.cls], games[rule.cls].classInfo?.name ?? "game", shared);
    device.record(rule.captures);
    device.assume(rule.predicates);
    const before = measure(device, false);
    device.apply(rule.apply, false);
    const after = measure(device, true);
    const found = await canChange(query, device.conditions, sum(before), sum(after), [], resourceLimit,
      witness(indexes.map(index => device.label(index))));
    if (found === undefined) continue;
    report(rule.node, found, query.unknown, `${rule.label} changes ${what} on one device alone. ` +
      (invariant.kind === "conserved" ? "Move what it gives or takes in a transaction, whose other half takes or gives as much."
        : "Pass it in a transaction, whose other half takes it from the holder or gives it to the other."));
  }

  for (const trade of tradesOf(games)) {
    const [role, other] = trade.roles;
    const touched = (cls: number, actions: readonly Action[]) =>
      actions.some(action => mine(cls).some(index => writes(games[cls], action, index)));
    const settledActions = [...role.settled?.apply ?? [], ...(role.settled?.arms ?? []).flatMap(arm => arm.apply)];
    const respondActions = [...other.respond?.apply ?? [], ...(other.respond?.arms ?? []).flatMap(arm => arm.apply)];
    if (!touched(trade.initiator, settledActions) && !touched(trade.responder, respondActions)) continue;
    for (const path of pathsOf(trade)) {
      const settled = settle(games, shared, trade, path);
      const { query, devices } = settled;
      // Before the halves write: the measure over both devices.
      const pre = devices.flatMap(device => mine(games.indexOf(device.game)).map(index =>
        query.variable(device.label(index), device.domain(index))));
      const before = invariant.kind === "conserved" ? pre
        : pre.map((value): Term => ({ kind: "ite", condition: compare("eq", value, literal(0)), then: literal(0), else: literal(1) }));
      const after = devices.flatMap(device => measure(device, true));
      // exactlyOne: at most one of the two holds it before, as the invariant held.
      const holds = invariant.kind === "exactlyOne" ? [compare("le", sum(before), literal(1))] : [];
      const found = await canChange(query, settled.conditions, sum(before), sum(after), holds, resourceLimit,
        witness(devices.flatMap(device => mine(games.indexOf(device.game)).map(index => device.label(index)))));
      if (found === undefined) continue;
      const clamps = [...role.data, ...role.offer, ...role.answer].length
        ? " A message entry stops at its min and max, and what it leaves out is made or lost." : "";
      report(trade.node, found, query.unknown, `transaction ${trade.name}, settled, changes ${what}.` +
        (invariant.kind === "conserved" ? ` Let one half take what the other gives.${clamps}` : ""));
      break;
    }
  }
  return problems;
}

/**
 * The build printout's flow of numbers (docs/compiler.md): for each class's number fields, the rules that raise them,
 * lower them and set them; for each transaction, the totals its halves keep, which the solver proved.
 */
export async function flowSummary(games: readonly Game[], resourceLimit?: number): Promise<string> {
  const shared = games[0]?.package?.shared ?? [];
  const lines: string[] = [];
  const notes = games[0]?.package?.timelineEvents ?? [];
  for (const [cls, game] of games.entries()) {
    const name = game.classInfo?.name ?? "game";
    const flows = new Map<number, { up: Set<string>; down: Set<string>; set: Set<string> }>();
    const note = (actions: readonly Action[], label: string, device: Device) => {
      for (const action of actions) {
        if (!["set", "add", "subtract", "addClamped", "subtractClamped"].includes(action.kind)) continue;
        const field = game.fields[action.code - 1];
        if (!field || (field.section ?? "state") !== "state" || field.codecKind === "device") continue;
        const flow = flows.get(action.code) ?? { up: new Set(), down: new Set(), set: new Set() };
        flows.set(action.code, flow);
        if (action.kind === "set") {
          flow.set.add(label);
          continue;
        }
        const [lo, hi] = device.query.range(device.operand(action));
        const sign = action.kind.startsWith("subtract") ? -1 : 1;
        if (hi > 0) (sign > 0 ? flow.up : flow.down).add(label);
        if (lo < 0) (sign > 0 ? flow.down : flow.up).add(label);
      }
    };
    const fresh = (captures: readonly Capture[] = []) => {
      const device = new Device(new Query(), game, name, shared);
      device.record(captures);
      return device;
    };
    for (const op of game.operations) note(op.apply, ruleName(op), fresh(op.captures));
    for (const reaction of game.reactions ?? []) {
      const timelineEvent = notes.find(item => item.code === reaction.timelineEvent);
      for (const arm of ruleArms(reaction)) {
        note(arm.apply, timelineEvent?.name ?? "reaction", fresh([...timelineEvent?.data ?? [], ...reaction.physical ?? []]));
      }
    }
    for (const request of game.requests ?? []) for (const arm of ruleArms(request)) note(arm.apply, request.name, fresh(request.captures));
    for (const role of game.transactions ?? []) {
      const half = role.role === "initiator" ? role.settled : role.respond;
      const entries = [...role.data, ...role.offer, ...role.answer];
      for (const arm of half ? ruleArms({ predicates: [], ...half }) : []) note(arm.apply, `trade ${role.name}`, fresh(entries));
    }
    const described = [...flows].sort(([a], [b]) => a - b).map(([index, { up, down, set }]) => {
      const list = (word: string, names: Set<string>) => names.size ? [`${word} by ${[...names].join(", ")}`] : [];
      const only = set.size ? "" : !up.size ? ", never raised" : !down.size ? ", never lowered" : "";
      return `  ${game.fields[index - 1].name}: ${[...list("raised", up), ...list("lowered", down), ...list("set", set)].join("; ")}${only}`;
    });
    if (described.length) lines.push(`flow ${name}`, ...described);
  }
  for (const trade of tradesOf(games)) {
    const kept = await keptTotals(games, shared, trade, resourceLimit);
    if (kept.length) lines.push(`trade ${trade.name} keeps ${kept.join("; ")}`);
  }
  return lines.join("\n");
}

/**
 * The totals a trade keeps whichever way it settles: the smallest sets of number fields that both halves write, at
 * least one each, whose sum the halves' changes leave as it was, as linear sums of the same terms (found without the
 * solver), then proven by it. Proofs off: found, not proven.
 */
async function keptTotals(games: readonly Game[], shared: readonly SharedValue[], trade: Trade, resourceLimit?: number): Promise<string[]> {
  const paths = pathsOf(trade);
  let common: string[][] | undefined;
  const all: { settled: Settled; candidates: { device: Device; index: number; label: string }[] }[] = [];
  for (const path of paths) {
    const settled = settle(games, shared, trade, path);
    const candidates = settled.devices.flatMap(device => [...device.written].filter(index => {
      const field = index > 0 ? device.game.fields[index - 1] : undefined;
      return field && field.codecKind !== "device" && (field.section ?? "state") === "state";
    }).map(index => ({ device, index, label: device.label(index) })));
    const changes = candidates.map(({ device, index, label }) =>
      linear(sub(device.read(index), device.query.variable(label, device.domain(index)))));
    const found: string[][] = [];
    const sides = (set: number[]) => new Set(set.map(i => candidates[i].device)).size === 2;
    for (let size = 2; size <= Math.min(4, candidates.length); size++) {
      for (const set of subsets(candidates.length, size)) {
        if (!sides(set) || found.some(group => group.every(label => set.some(i => candidates[i].label === label)))) continue;
        if (set.some(i => isZero(changes[i]))) continue;
        if (isZero(set.map(i => changes[i]).reduce(plusLinear))) found.push(set.map(i => candidates[i].label));
      }
    }
    common = common ? common.filter(group => found.some(other => other.join() === group.join())) : found;
    all.push({ settled, candidates });
  }
  const kept: string[] = [];
  for (const group of common ?? []) {
    let proven = resourceLimit !== 0;
    for (const { settled, candidates } of proven ? all : []) {
      const members = candidates.filter(item => group.includes(item.label));
      const before = members.map(item => settled.query.variable(item.label, item.device.domain(item.index)));
      const after = members.map(item => item.device.read(item.index));
      const found = await canChange(settled.query, settled.conditions, sum(before), sum(after), [], resourceLimit);
      if (found !== undefined || settled.query.unknown) proven = false;
    }
    kept.push(`${group.join(" + ")}${proven ? " (proven)" : " (not proven)"}`);
  }
  return kept;
}

function* subsets(n: number, size: number, from = 0): Generator<number[]> {
  if (size === 0) {
    yield [];
    return;
  }
  for (let i = from; i <= n - size; i++) for (const rest of subsets(n, size - 1, i + 1)) yield [i, ...rest];
}

/** A term as a sum of terms the build does not take apart, each with its factor, and a constant (key ""). */
type Linear = Map<string, number>;

function linear(term: Term): Linear {
  const out: Linear = new Map();
  const put = (key: string, factor: number) => {
    const value = (out.get(key) ?? 0) + factor;
    if (value) out.set(key, value);
    else out.delete(key);
  };
  const walk = (item: Term, factor: number) => {
    if (item.kind === "int") put("", factor * Number(item.value));
    else if (item.kind === "add") {
      walk(item.left, factor);
      walk(item.right, factor);
    } else if (item.kind === "sub") {
      walk(item.left, factor);
      walk(item.right, -factor);
    } else put(JSON.stringify(item), factor);
  };
  walk(term, 1);
  return out;
}

function plusLinear(a: Linear, b: Linear): Linear {
  const out = new Map(a);
  for (const [key, factor] of b) {
    const value = (out.get(key) ?? 0) + factor;
    if (value) out.set(key, value);
    else out.delete(key);
  }
  return out;
}

const isZero = (value: Linear) => value.size === 0;
