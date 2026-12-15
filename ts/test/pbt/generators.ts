import fc from "fast-check";
import type { Act, ArithOp, Body, Class, Field, Game, GameClass, Input, Invariant, Operand, Param, Pred, Rule, Scope, Test, TimelineEvent, Request, Transaction, WriteOp } from "./game-ir.js";

// Random games that build (docs/development.md#property-based-tests-of-the-compiler): well typed, and valid by the rules
// of docs/rules.md, from few classes and rules to more. `differential` keeps to what the reference interpreter
// (reference.ts) knows: rules of one device on its own state.

type G = fc.GeneratorValue;

export interface GameOptions {
  /** Only what `reference.ts` interprets: no neighbors, transactions, timeline events or requests, no game rules. */
  differential?: boolean;
  /** At most this many classes. */
  maxClasses?: number;
  /** At most this many rules a class. */
  maxRules?: number;
}

const ranges: readonly [number, number][] = [[0, 1], [0, 5], [0, 10], [1, 10], [0, 100], [5, 50], [0, 255], [0, 1000], [10, 65535], [0, 1_000_000]];
const writeOps: readonly WriteOp[] = ["set", "add", "subtract", "addClamped", "subtractClamped"];
const tests: readonly Test[] = ["atLeast", "atMost", "is", "isNot"];
const arithOps: readonly ArithOp[] = ["plus", "minus", "times", "div", "mod", "least", "most", "clamp"];

class Names {
  private counts = new Map<string, number>();
  next(prefix: string): string {
    const n = this.counts.get(prefix) ?? 0;
    this.counts.set(prefix, n + 1);
    return `${prefix}${n}`;
  }
}

// Every draw is of one arbitrary, fc.nat() made once: fast-check's gen() keeps each arbitrary it is asked for by its
// arguments, in a list it searches on every draw, so drawing from fc.integer({ min, max }) of each range (or
// fc.constantFrom of whole fields and classes) made the list grow with every game, and generation slower, to a stop.
// fc.nat() leans to small numbers, which would make every `chance` hold and every game as large as it may be, so a
// draw is mixed to spread evenly over its range; 0, where shrinking goes, stays the range's minimum.
const nat = () => fc.nat();
const mix = (n: number): number => {
  let x = Math.imul(n ^ (n >>> 16), 0x45d9f3b);
  x = Math.imul(x ^ (x >>> 16), 0x45d9f3b);
  return (x ^ (x >>> 16)) >>> 0;
};
const int = (g: G, min: number, max: number): number => {
  const size = max - min + 1;
  const n = size <= 0x100000000 ? mix(g(nat)) : mix(g(nat)) * 0x100000000 + mix(g(nat));
  return min + n % size;
};
const pick = <T>(g: G, items: readonly T[]): T => items[int(g, 0, items.length - 1)];
const chance = (g: G, percent: number): boolean => int(g, 1, 100) <= percent;

/** A number in a range, biased to its ends and to small numbers. */
function within(g: G, min: number, max: number): number {
  switch (int(g, 0, 5)) {
    case 0: return min;
    case 1: return max;
    case 2: return Math.min(max, min + 1);
    case 3: return Math.max(min, max - 1);
    case 4: return Math.min(max, min + int(g, 0, 3));
    default: return int(g, min, max);
  }
}

/** What a rule may read: its class's fields and params, its input's values. */
interface Scope_ {
  cls: Class | GameClass;
  /** Number fields (and Sums) a computed number or a test may read. */
  numbers: Field[];
  params: Param[];
  input?: Input;
  timers: string[];
  differential: boolean;
}

function literal(g: G, scope: Scope_): number {
  const numbers = scope.numbers.filter(f => f.kind === "number") as Extract<Field, { kind: "number" }>[];
  const near = numbers.length && chance(g, 50) ? pick(g, numbers) : undefined;
  if (near) return within(g, near.min, near.max);
  return pick(g, [0, 1, 2, 3, 5, 7, 10, 100, 255, 256, 1000, 65535, 65536, 1_000_000, 4294967295]);
}

/** A plain amount: a literal, a field, a param or an input value. */
function plain(g: G, scope: Scope_): Operand {
  const choices: (() => Operand)[] = [() => ({ k: "lit", v: literal(g, scope) })];
  if (scope.numbers.length) choices.push(() => ({ k: "field", field: pick(g, scope.numbers).name }));
  if (scope.params.length) choices.push(() => ({ k: "param", param: pick(g, scope.params).name }));
  if (scope.input) {
    const input = scope.input;
    choices.push(() => ({ k: "input", input: input.name, value: pick(g, input.values).name }));
  }
  return choices[int(g, 0, choices.length - 1)]();
}

/** A computed number: plus, minus, …, of plain amounts and the fields' declared min and max. */
function computed(g: G, scope: Scope_, depth: number): Operand {
  if (depth <= 0 || chance(g, 35)) {
    const numbers = scope.numbers.filter(f => f.kind === "number");
    if (numbers.length && chance(g, 15)) return { k: "bound", field: pick(g, numbers).name, which: pick(g, ["min", "max"] as const) };
    return plain(g, scope);
  }
  const op = pick(g, arithOps);
  const args = Array.from({ length: op === "clamp" ? 3 : 2 }, () => computed(g, scope, depth - 1));
  return { k: "op", op, args };
}

function pred(g: G, scope: Scope_, depth = 1): Pred {
  const roll = int(g, 1, 100);
  if (depth > 0 && roll <= 15) return { k: "all", items: Array.from({ length: int(g, 2, 3) }, () => pred(g, scope, depth - 1)) };
  if (roll <= 20) return { k: "elapsed", ms: pick(g, [0, 1000, 3000, 10_000, 60_000]) };
  const askable = scope.params.filter(p => p.kind !== "literal");
  if (roll <= 27 && askable.length) return { k: "paramCmp", param: pick(g, askable).name, test: pick(g, tests), rhs: plain(g, scope) };
  const fields = scope.cls.fields;
  const field = pick(g, fields);
  if (field.kind === "oneOf") return { k: "key", field: field.name, test: pick(g, ["is", "isNot"] as const), value: int(g, 0, field.names.length - 1) };
  if (field.kind === "flag") return { k: "cmp", field: field.name, test: pick(g, tests), rhs: { k: "lit", v: int(g, 0, 1) } };
  if (field.kind === "sum") return { k: "cmp", field: field.name, test: pick(g, tests), rhs: plain(g, scope) };
  return { k: "cmp", field: field.name, test: pick(g, tests), rhs: chance(g, 40) ? computed(g, scope, 2) : plain(g, scope) };
}

function act(g: G, scope: Scope_, depth: number): Act {
  const fields = scope.cls.fields;
  const roll = int(g, 1, 100);
  if (depth > 0 && roll <= 6) return { k: "branch", body: body(g, scope, depth - 1) };
  if (scope.timers.length && roll <= 16) {
    const timer = pick(g, scope.timers);
    return chance(g, 80) ? { k: "start", timer, ms: pick(g, [1000, 2000, 3000, 5000, 10_000]) } : { k: "cancel", timer };
  }
  const field = pick(g, fields);
  if (field.kind === "oneOf") return { k: "setKey", field: field.name, value: int(g, 0, field.names.length - 1) };
  if (field.kind === "flag") return { k: "raise", field: field.name };
  if (field.kind === "sum") return { k: "sumAdd", field: field.name, amount: plain(g, scope) };
  return { k: "write", op: pick(g, writeOps), field: field.name, amount: chance(g, 45) ? computed(g, scope, 2) : plain(g, scope) };
}

function acts(g: G, scope: Scope_, depth: number): Act[] {
  return Array.from({ length: int(g, 1, 3) }, () => act(g, scope, depth));
}

function body(g: G, scope: Scope_, depth = 1): Body {
  const roll = int(g, 1, 100);
  if (roll <= 60) return { k: "acts", acts: acts(g, scope, depth) };
  const numbers = scope.cls.fields.filter(f => f.kind === "number" || f.kind === "oneOf") as Extract<Field, { kind: "number" | "oneOf" }>[];
  const otherwise = chance(g, 50) ? acts(g, scope, depth) : undefined;
  if (roll <= 85 || !numbers.length) {
    const arms = Array.from({ length: int(g, 1, 3) }, () => ({ when: pred(g, scope), acts: acts(g, scope, depth) }));
    return { k: "guards", arms, ...otherwise ? { otherwise } : {} };
  }
  const subject = pick(g, numbers);
  const [low, high] = subject.kind === "oneOf" ? [0, subject.names.length - 1] : [subject.min, subject.max];
  const arms = Array.from({ length: int(g, 1, 3) }, () => ({ value: within(g, low, high), acts: acts(g, scope, depth) }));
  return { k: "match", field: subject.name, arms, ...otherwise ? { otherwise } : {} };
}

function param(g: G, names: Names): Param {
  const [min, max] = pick(g, ranges);
  const kind = pick(g, ["setup", "runtime", "literal"] as const);
  return { name: names.next("p"), kind, min, max, value: within(g, min, max) };
}

function field(g: G, names: Names, scopes: readonly Scope[]): Field {
  const scope = scopes[0] === "local" && chance(g, 75) ? "local" : pick(g, scopes);
  const [min, max] = pick(g, ranges);
  return { kind: "number", name: names.next("f"), scope, min, max, init: within(g, min, max), ...chance(g, 15) ? { setup: true } : {} };
}

function input(g: G, names: Names, differential: boolean): Input {
  const values = Array.from({ length: int(g, 1, 2) }, () => {
    const [min, max] = pick(g, ranges);
    return { name: names.next("v"), min, max };
  });
  // A press out of range is refused on the device: the differential test checks that too.
  const presses = Array.from({ length: int(g, 1, 3) }, () => values.map(v => differential && chance(g, 10) ? v.max + 1 : within(g, v.min, v.max)));
  const unique = [...new Map(presses.map(press => [press.join("_"), press])).values()];
  return { name: names.next("in"), values, presses: unique };
}

/** A rule's body and condition on its class. */
function rule(g: G, scope: Scope_, trigger: Rule["trigger"]): Rule {
  return { trigger, ...chance(g, 35) ? { pre: pred(g, scope) } : {}, body: body(g, scope) };
}

function deviceClass(g: G, names: Names, index: number, root: Game["root"], options: GameOptions): Class {
  const params = Array.from({ length: int(g, 0, 2) }, () => param(g, names));
  const scopes: Scope[] = root === "full" ? ["local", "neighborhood", "global"] : ["local", "neighborhood"];
  const fields: Field[] = Array.from({ length: int(g, 1, 4) }, () => field(g, names, scopes));
  if (chance(g, 25)) fields.push({ kind: "flag", name: names.next("f"), scope: "local" });
  if (chance(g, 20)) fields.push({ kind: "sum", name: names.next("f"), scope: "local", init: int(g, 0, 3) });
  if (chance(g, 20)) {
    const keys = ["up", "right", "down", "left"].slice(0, int(g, 2, 4));
    fields.push({ kind: "oneOf", name: names.next("f"), scope: chance(g, 70) ? "local" : "neighborhood", names: keys, init: int(g, 0, keys.length - 1) });
  }
  const differential = options.differential ?? false;
  const inputs = Array.from({ length: int(g, 0, 2) }, () => input(g, names, differential));
  const timers = Array.from({ length: int(g, 0, 2) }, () => names.next("t"));
  const cls: Class = { name: `c${index}`, params, fields, inputs, timers, rules: [], shows: [] };
  const numbers = fields.filter(f => f.kind === "number" || f.kind === "sum");
  const scope = (input?: Input): Scope_ => ({ cls, numbers, params, input, timers, differential });
  const maxRules = options.maxRules ?? 5;
  const buttons = int(g, 1, Math.max(1, maxRules - inputs.length - timers.length));
  for (let i = 0; i < buttons; i++) cls.rules.push(rule(g, scope(), { k: "button", name: names.next("e") }));
  for (const item of inputs) cls.rules.push(rule(g, scope(item), { k: "input", input: item.name }));
  for (const timer of timers) {
    // A timer's rule refused when it falls due stays pending, and runs once its condition holds (F1 of the report): the
    // reference does not model when, so in a differential game a timer's rule always applies.
    if (!differential) { cls.rules.push(rule(g, scope(), { k: "timer", timer })); continue; }
    const list = acts(g, scope(), 1);
    if (list.length === 1 && list[0].k === "branch") list.push(act(g, { ...scope(), timers: [] }, 0));
    cls.rules.push({ trigger: { k: "timer", timer }, body: { k: "acts", acts: list } });
  }
  const ticks = int(g, 0, chance(g, 50) ? 0 : 2);
  // A tick that starts a timer would have it fall due on a tick's time, which the reference cannot order.
  for (let i = 0; i < ticks; i++) {
    cls.rules.push(rule(g, { ...scope(), timers: differential ? [] : timers }, { k: "every", ms: pick(g, [1000, 2000, 3000, 5000]) }));
  }
  // Every timer is started somewhere: one that nothing starts is refused.
  for (const timer of timers) {
    if (!cls.rules.some(r => startsTimer(r.body, timer))) {
      cls.rules.push({ trigger: { k: "button", name: names.next("e") }, body: { k: "acts", acts: [{ k: "start", timer, ms: pick(g, [1000, 2000, 5000]) }] } });
    }
  }
  // The device adapter shows each field: nothing is unread (GAME1031 is information, but the render's reads are tested too).
  cls.shows = fields.filter(() => chance(g, 70)).map(f => f.name);
  return cls;
}

export function startsTimer(body: Body, timer: string): boolean {
  const inActs = (list: Act[]): boolean => list.some(a => (a.k === "start" && a.timer === timer) || (a.k === "branch" && startsTimer(a.body, timer)));
  if (body.k === "acts") return inActs(body.acts);
  return body.arms.some(arm => inActs(arm.acts)) || (body.otherwise ? inActs(body.otherwise) : false);
}

/** A transaction between two classes: the request writes the initiator, the response the other, each reading the other's message. */
function trade(g: G, names: Names, from: Class, to: Class): Rule | undefined {
  const num = (cls: Class) => cls.fields.filter(f => f.kind === "number" && f.scope !== "global") as Extract<Field, { kind: "number" }>[];
  const mine = num(from), theirs = num(to);
  if (!mine.length || !theirs.length) return undefined;
  const name = names.next("x");
  const offer: Transaction["offer"] = {}, answer: Transaction["answer"] = {};
  if (mine.length && chance(g, 60)) offer.o = { field: pick(g, mine).name };
  if (theirs.length && chance(g, 60)) {
    const f = pick(g, theirs);
    answer.a = chance(g, 50) ? { field: f.name } : { min: 0, max: f.max, value: { k: "field", field: f.name } };
  }
  const request: Act[] = [{ k: "write", op: pick(g, ["add", "subtract", "set"] as const), field: pick(g, mine).name,
    amount: answer.a ? { k: "raw", text: `${name}.answer.a` } : { k: "lit", v: int(g, 0, 5) } }];
  const response: Act[] = [{ k: "write", op: pick(g, ["add", "subtract"] as const), field: pick(g, theirs).name,
    amount: offer.o ? { k: "raw", text: `${name}.offer.o` } : { k: "lit", v: int(g, 0, 5) } }];
  const x: Transaction = { onPart: pick(g, ["assumeFailed", "assumeSucceeded"] as const), offer, answer, request, response };
  if (chance(g, 40)) x.requestTest = { k: "cmp", field: pick(g, mine).name, test: "atLeast", rhs: { k: "lit", v: int(g, 0, 3) } };
  return { trigger: { k: "transaction", name, other: to.name }, pre: { k: "near", cls: to.name }, body: { k: "acts", acts: [] }, transaction: x };
}

/** A game: classes and their rules, and with `differential` off sometimes a game class, timeline events, requests, trades and invariants. */
export function gameArbitrary(options: GameOptions = {}): fc.Arbitrary<Game> {
  return fc.gen().map(g => {
    const names = new Names();
    const differential = options.differential ?? false;
    const root = pick(g, ["partial", "full"] as const);
    const classes = Array.from({ length: int(g, 1, options.maxClasses ?? 3) }, (_, i) => deviceClass(g, names, i, root, options));
    const game: Game = { root, classes, timeline: [], requests: [], invariants: [], setup: chance(g, 30), extra: [], setupExtra: [] };
    if (game.setup) for (const cls of classes) if (chance(g, 30)) cls.linkBy = pick(g, ["colour", "manually"] as const);
    if (differential) return fitEvents(game);

    if (chance(g, 40)) {
      const gc: GameClass = { params: [], fields: [], sums: [], inputs: [], timers: [], rules: [] };
      gc.params = Array.from({ length: int(g, 0, 1) }, () => ({ ...param(g, names), kind: pick(g, ["setup", "runtime"] as const) }));
      gc.fields = Array.from({ length: int(g, 1, 2) }, () => field(g, names, ["local"]));
      gc.sums = Array.from({ length: int(g, 0, 1) }, () => ({ name: names.next("s"), init: 0 }));
      gc.keyed = Array.from({ length: int(g, 0, 1) }, () => ({ name: names.next("k"), names: ["red", "blue", "green"].slice(0, int(g, 1, 3)) }));
      gc.bounded = root === "full" ? Array.from({ length: int(g, 0, 1) }, () => {
        const [min, max] = pick(g, ranges.filter(([low, high]) => high > low + 1));
        return { name: names.next("b"), min, max, init: within(g, min, max) };
      }) : [];
      game.game = gc;
      // Classes add to the game's entries and test them; with a full root they change its Bounded values.
      for (const k of gc.keyed) {
        const adder = pick(g, classes);
        const entry = pick(g, k.names);
        adder.rules.push({ trigger: { k: "button", name: names.next("e") }, body: { k: "acts", acts: [{ k: "keyedAdd", keyed: k.name, entry, amount: int(g, 1, 5) }] },
          ...chance(g, 50) ? { pre: { k: "keyed", keyed: k.name, entry: pick(g, k.names), test: root === "full" ? pick(g, ["atLeast", "atMost"] as const) : "atLeast", v: int(g, 0, 20) } } : {} });
      }
      for (const b of gc.bounded) {
        const changer = pick(g, classes);
        changer.rules.push({ trigger: { k: "button", name: names.next("e") }, body: { k: "acts", acts: [{ k: "bounded", field: b.name, op: pick(g, ["add", "subtract"] as const), amount: int(g, 1, 5) }] } });
      }
      const timeline: TimelineEvent[] = Array.from({ length: int(g, 0, 2) }, () => ({
        name: names.next("tl"), data: [{ name: "d", min: 0, max: pick(g, [1, 9, 100]) }],
      }));
      const requests: Request[] = Array.from({ length: int(g, 0, 1) }, () => ({ name: names.next("rq"), data: [{ name: "d", min: 0, max: 50 }] }));
      game.timeline = timeline;
      game.requests = requests;
      const gameScope: Scope_ = { cls: gc, numbers: gc.fields, params: gc.params, timers: [], differential };
      // The root sends each timeline event from a button; each class may react to it.
      for (const event of timeline) {
        gc.rules.push({ trigger: { k: "button", name: names.next("e") }, body: { k: "acts", acts: [{ k: "send", event: event.name, data: { d: { k: "lit", v: int(g, 0, event.data[0].max) } } }] } });
        const reactor = pick(g, classes);
        const numbers = reactor.fields.filter(f => f.kind === "number") as Extract<Field, { kind: "number" }>[];
        if (numbers.length) {
          reactor.rules.push({ trigger: { k: "timeline", event: event.name }, body: { k: "acts", acts: [{ k: "write", op: pick(g, writeOps), field: pick(g, numbers).name, amount: { k: "timeline", event: event.name, value: "d" } }] } });
        }
      }
      if (!timeline.length) gc.rules.push(rule(g, gameScope, { k: "button", name: names.next("e") }));
      for (const request of requests) {
        const sender = pick(g, classes);
        sender.rules.push({ trigger: { k: "button", name: names.next("e") }, body: { k: "acts", acts: [{ k: "request", request: request.name, data: { d: { k: "lit", v: int(g, 0, 50) } } }] } });
        const target = pick(g, gc.fields) as Extract<Field, { kind: "number" }>;
        gc.rules.push({ trigger: { k: "request", request: request.name }, body: { k: "acts", acts: [{ k: "write", op: "add", field: target.name, amount: { k: "raw", text: `${request.name}.data.d` } }] } });
      }
      for (const sum of gc.sums) {
        const adder = pick(g, classes);
        adder.rules.push({ trigger: { k: "button", name: names.next("e") }, body: { k: "acts", acts: [{ k: "gameAdd", field: sum.name, amount: int(g, 1, 3) }] } });
      }
    }
    // A trade between two classes, or two devices of one, under either root.
    if (chance(g, 30)) {
      const from = pick(g, classes), to = pick(g, classes);
      const t = trade(g, names, from, to);
      if (t) from.rules.push(t);
    }
    if (root === "full" && chance(g, 30)) {
      const numbers = classes.flatMap(cls => cls.fields.filter(f => f.kind === "number").map(f => ({ cls: cls.name, field: f.name })));
      if (numbers.length) {
        const invariants: Invariant[] = [];
        invariants.push(chance(g, 50)
          ? { k: "total", fields: [pick(g, numbers)], test: pick(g, ["atMost", "atLeast"] as const), value: pick(g, [0, 10, 1000, 1_000_000]) }
          : { k: "conserved", fields: [pick(g, numbers)] });
        if (chance(g, 30)) {
          const one = pick(g, numbers);
          invariants.push({ k: "classCheck", cls: one.cls, field: one.field, below: pick(g, [10, 1000]) });
        }
        game.invariants = invariants;
      }
    }
    return fitEvents(game);
  });
}

/** A class has at most this many events, each arm of a guards or match one (`maxEntries` of device-class.ts). */
const maxEvents = 32;

/**
 * Keeps each class within the events a class may have, by an upper bound of the build's count: a rule is an event for
 * each way through its branches, two branches side by side multiply, and a branch without `else` counts one more.
 * Over it, the rule with the most ways loses its branches and keeps all their steps, until the class fits. (Not a
 * filter: a filter of fc.gen() draws the same game again, and never ends.)
 */
function fitEvents(game: Game): Game {
  const ways = (acts: readonly Act[]): number => acts.reduce((n, a) => a.k === "branch" ? n * bodyWays(a.body) : n, 1);
  const bodyWays = (body: Body): number => body.k === "acts" ? ways(body.acts)
    : body.arms.reduce((n, arm) => n + ways(arm.acts), 0) + (body.otherwise ? ways(body.otherwise) : 1);
  const steps = (body: Body): Act[] => body.k === "acts" ? body.acts.flatMap(a => a.k === "branch" ? steps(a.body) : [a])
    : [...body.arms, ...body.otherwise ? [{ acts: body.otherwise }] : []].flatMap(arm => steps({ k: "acts", acts: arm.acts }));
  for (const holder of [...game.classes, ...game.game ? [game.game] : []]) {
    const count = () => holder.rules.reduce((n, rule) => n + bodyWays(rule.body), holder.inputs.length + holder.timers.length);
    while (count() > maxEvents) {
      const widest = holder.rules.reduce((a, b) => bodyWays(b.body) > bodyWays(a.body) ? b : a);
      if (bodyWays(widest.body) === 1) break;
      widest.body = { k: "acts", acts: steps(widest.body) };
    }
  }
  return game;
}
