import type { Act, Body, Class, Field, Game, Operand, Param, Pred, Rule } from "./game-ir.js";

// A small interpreter of the rules of one device on its own state, as docs/rules.md says they behave, for the subset that
// generators.ts makes with `differential`: number fields, Flags and Sums; set, add, subtract and their clamped forms,
// which stop at the field's limits; computed numbers (docs/rules.md#arithmetic) in a wide signed number as C computes,
// division truncating toward zero, `mod` with the sign of its left side, both 0 by 0, saturating at ±2^63; tests;
// preconditions, guards and match, nested; inputs, timers and ticks. It is the oracle the engine's play is compared with.
//
// Every operand reads the state before the event; writes to one field compose in order; an event whose condition fails,
// or whose action is a guards or match where no arm holds and that has no else, is refused and changes nothing. A guards
// with no arm that holds, as a step among others, does nothing, and the other steps still run; as the whole action of an
// arm, that arm does not hold either and the next is tried.

const min64 = -(2n ** 63n), max64 = 2n ** 63n - 1n;
/** Devices compute in a double: whole numbers past this may differ from the exact result (docs/rules.md#arithmetic). */
const exactLimit = 2n ** 53n;
const maxU32 = 4294967295n;

export interface Device {
  cls: Class;
  values: Map<string, bigint>;
  /** Due game time of each running timer. */
  timers: Map<string, number>;
  /** A computed number went past 2^53, where the device's double may round: comparisons after it are not exact. */
  inexact: boolean;
}

export interface Context {
  /** The event's game time, in ms. */
  time: number;
  /** The input's values, by name. */
  inputs?: Record<string, number>;
}

/** Which rule and arm ran, for the checks of what the build claims (properties.ts). */
export interface Firing { rule: number; arms: string[] }

export function newDevice(cls: Class): Device {
  const values = new Map<string, bigint>();
  for (const field of cls.fields) values.set(field.name, BigInt(field.kind === "flag" ? 0 : field.init));
  return { cls, values, timers: new Map(), inexact: false };
}

function fieldOf(cls: Class, name: string): Field {
  const field = cls.fields.find(item => item.name === name);
  if (!field) throw new Error(`reference: no field ${name}`);
  return field;
}

function paramValue(cls: Class, name: string): bigint {
  const param = cls.params.find(item => item.name === name) as Param | undefined;
  if (!param) throw new Error(`reference: no param ${name}`);
  return BigInt(param.value);
}

const saturate = (x: bigint) => x > max64 ? max64 : x < min64 ? min64 : x;

export function evalOperand(device: Device, state: Map<string, bigint>, o: Operand, ctx: Context): bigint {
  const exact = (x: bigint) => {
    if (x > exactLimit || x < -exactLimit) device.inexact = true;
    return x;
  };
  switch (o.k) {
    case "lit": return BigInt(o.v);
    case "field": return state.get(o.field)!;
    case "param": return paramValue(device.cls, o.param);
    case "input": {
      const value = ctx.inputs?.[o.value];
      if (value === undefined) throw new Error(`reference: no input value ${o.value}`);
      return BigInt(value);
    }
    case "bound": {
      const field = fieldOf(device.cls, o.field);
      if (field.kind !== "number") throw new Error("reference: a bound of a field that is not a number");
      return BigInt(o.which === "min" ? field.min : field.max);
    }
    case "op": {
      const [a, b, c] = o.args.map(arg => evalOperand(device, state, arg, ctx));
      switch (o.op) {
        case "plus": return exact(saturate(a + b));
        case "minus": return exact(saturate(a - b));
        case "times": return exact(saturate(a * b));
        // BigInt division truncates toward zero and its remainder takes the sign of the dividend, as C's.
        case "div": return b === 0n ? 0n : exact(saturate(a / b));
        case "mod": return b === 0n ? 0n : a % b;
        case "least": return a < b ? a : b;
        case "most": return a > b ? a : b;
        case "clamp": { const low = c < a ? c : a; return b > low ? b : low; }
      }
    }
    // eslint-disable-next-line no-fallthrough
    case "gameParam": case "timeline": case "raw":
      throw new Error(`reference: operand ${o.k} is not interpreted`);
  }
}

export function evalPred(device: Device, state: Map<string, bigint>, p: Pred, ctx: Context): boolean {
  const compare = (left: bigint, test: string, right: bigint) =>
    test === "atLeast" ? left >= right : test === "atMost" ? left <= right : test === "is" ? left === right : left !== right;
  switch (p.k) {
    case "cmp": return compare(state.get(p.field)!, p.test, evalOperand(device, state, p.rhs, ctx));
    case "paramCmp": return compare(paramValue(device.cls, p.param), p.test, evalOperand(device, state, p.rhs, ctx));
    case "all": return p.items.every(item => evalPred(device, state, item, ctx));
    case "elapsed": return ctx.time >= p.ms;
    case "key": return compare(state.get(p.field)!, p.test, BigInt(p.value));
    case "near": case "raw": case "keyed": throw new Error(`reference: predicate ${p.k} is not interpreted`);
  }
}

interface Effect { field?: string; apply: (state: Map<string, bigint>, device: Device) => void }

/** A write by a field's own rules: it stops at the field's limits; a negative add takes, a negative subtract gives. */
function write(field: Field, op: string, amount: bigint, current: bigint): bigint {
  const [low, high] = field.kind === "number" ? [BigInt(field.min), BigInt(field.max)] : field.kind === "flag" ? [0n, 1n]
    : field.kind === "oneOf" ? [0n, BigInt(field.names.length - 1)] : [0n, maxU32];
  const clamp = (x: bigint) => x < low ? low : x > high ? high : x;
  if (op === "set") return clamp(amount);
  const sign = op === "add" || op === "addClamped" ? 1n : -1n;
  return clamp(current + sign * amount);
}

/** The effects of a list of actions, or null when it is a lone guards or match where no arm holds. */
function actsEffects(device: Device, state: Map<string, bigint>, acts: Act[], ctx: Context, arms: string[], path: string): Effect[] | null {
  if (acts.length === 1 && acts[0].k === "branch") return bodyEffects(device, state, acts[0].body, ctx, arms, `${path}:0`);
  const effects: Effect[] = [];
  acts.forEach((a, i) => {
    if (a.k === "branch") {
      effects.push(...bodyEffects(device, state, a.body, ctx, arms, `${path}:${i}`) ?? []);
      return;
    }
    effects.push(actEffect(device, state, a, ctx));
  });
  return effects;
}

function actEffect(device: Device, state: Map<string, bigint>, a: Act, ctx: Context): Effect {
  switch (a.k) {
    case "write": case "sumAdd": {
      const amount = evalOperand(device, state, a.amount, ctx);
      const field = fieldOf(device.cls, a.field);
      return { field: a.field, apply: s => s.set(a.field, write(field, a.k === "write" ? a.op : "add", amount, s.get(a.field)!)) };
    }
    case "raise": return { field: a.field, apply: s => s.set(a.field, 1n) };
    case "setKey": return { field: a.field, apply: s => s.set(a.field, BigInt(a.value)) };
    case "start": return { apply: (_, d) => d.timers.set(a.timer, ctx.time + a.ms) };
    case "cancel": return { apply: (_, d) => d.timers.delete(a.timer) };
    default: throw new Error(`reference: action ${a.k} is not interpreted`);
  }
}

function bodyEffects(device: Device, state: Map<string, bigint>, body: Body, ctx: Context, arms: string[], path: string): Effect[] | null {
  if (body.k === "acts") return actsEffects(device, state, body.acts, ctx, arms, path);
  for (const [j, arm] of body.arms.entries()) {
    const holds = body.k === "guards" ? evalPred(device, state, (arm as { when: Pred }).when, ctx)
      : state.get(body.field)! === BigInt((arm as { value: number }).value);
    if (!holds) continue;
    const effects = actsEffects(device, state, arm.acts, ctx, arms, `${path}/arm${j}`);
    if (effects) { arms.push(`${path}/arm${j}`); return effects; }
  }
  if (!body.otherwise) return null;
  const effects = actsEffects(device, state, body.otherwise, ctx, arms, `${path}/else`);
  if (effects) arms.push(`${path}/else`);
  return effects;
}

/**
 * Runs a rule on the device at `ctx.time`: whether it applied, and which arms it took (marks as game-ir.ts gives them,
 * relative to the rule). The device's state and timers change only when it applies.
 */
export function fire(device: Device, rule: Rule, ctx: Context): { applied: boolean; arms: string[] } {
  const before = device.values;
  if (rule.pre && !evalPred(device, before, rule.pre, ctx)) return { applied: false, arms: [] };
  const arms: string[] = [];
  const effects = bodyEffects(device, before, rule.body, ctx, arms, "");
  if (!effects) return { applied: false, arms: [] };
  const after = new Map(before);
  for (const effect of effects) effect.apply(after, device);
  device.values = after;
  return { applied: true, arms };
}

/** Whether an input's values are in their declared ranges: the device refuses one that is not. */
export function inputInRange(cls: Class, input: string, values: number[]): boolean {
  const declared = cls.inputs.find(item => item.name === input)!;
  return declared.values.every((v, i) => values[i] >= v.min && values[i] <= v.max);
}

/** What a game's device of `cls` does over a run, event by event, as the oracle sees it. */
export interface Step {
  time: number;
  kind: "tick" | "timer" | "input";
  rule: number;
  applied: boolean;
  arms: string[];
  /** For an input: the button pressed. */
  button?: string;
}

/**
 * Plays a device's events up to `until` (game ms), inclusive: ticks at the multiples of each period, timers when due.
 * Ties among ticks go in the order the rules are declared; a timer that falls due at the same time as another event is
 * ambiguous, and `ambiguous` says so.
 */
export function advance(device: Device, from: number, until: number, steps: Step[]): { ambiguous: boolean } {
  let ambiguous = false;
  const ticks = device.cls.rules.map((rule, index) => ({ rule, index })).filter(item => item.rule.trigger.k === "every");
  let now = from;
  for (;;) {
    // The next tick time after `now`, and the next due timer.
    let next = Infinity;
    for (const { rule } of ticks) {
      const period = (rule.trigger as { ms: number }).ms;
      next = Math.min(next, (Math.floor(now / period) + 1) * period);
    }
    for (const due of device.timers.values()) if (due > now) next = Math.min(next, due);
    if (next > until) break;
    const dueTimers = [...device.timers].filter(([, due]) => due === next).map(([timer]) => timer);
    const dueTicks = ticks.filter(({ rule }) => next % (rule.trigger as { ms: number }).ms === 0);
    if (dueTimers.length > 1 || (dueTimers.length && dueTicks.length)) ambiguous = true;
    for (const { rule, index } of dueTicks) {
      const { applied, arms } = fire(device, rule, { time: next });
      steps.push({ time: next, kind: "tick", rule: index, applied, arms });
    }
    for (const timer of dueTimers) {
      device.timers.delete(timer);
      const index = device.cls.rules.findIndex(rule => rule.trigger.k === "timer" && rule.trigger.timer === timer);
      const { applied, arms } = fire(device, device.cls.rules[index], { time: next });
      steps.push({ time: next, kind: "timer", rule: index, applied, arms });
    }
    now = next;
  }
  return { ambiguous };
}

/** Presses an input's button at `time`: refused when out of range, else the input's rule runs with its values. */
export function press(device: Device, input: string, values: number[], time: number, steps: Step[], button: string): boolean {
  const index = device.cls.rules.findIndex(rule => rule.trigger.k === "input" && rule.trigger.input === input);
  if (!inputInRange(device.cls, input, values)) {
    steps.push({ time, kind: "input", rule: index, applied: false, arms: [], button });
    return false;
  }
  const declared = device.cls.inputs.find(item => item.name === input)!;
  const inputs = Object.fromEntries(declared.values.map((v, i) => [v.name, values[i]]));
  const { applied, arms } = fire(device, device.cls.rules[index], { time, inputs });
  steps.push({ time, kind: "input", rule: index, applied, arms, button });
  return applied;
}

/** Presses an event's button at `time`. */
export function button(device: Device, name: string, time: number, steps: Step[]): boolean {
  const index = device.cls.rules.findIndex(rule => rule.trigger.k === "button" && rule.trigger.name === name);
  const { applied, arms } = fire(device, device.cls.rules[index], { time });
  steps.push({ time, kind: "input", rule: index, applied, arms, button: name });
  return applied;
}

/** The game's classes as the reference sees them; it interprets only games without a game class or other classes' reads. */
export function interpretable(game: Game): boolean {
  return !game.game && !game.timeline.length && !game.requests.length && game.classes.every(cls => cls.rules.every(rule => !rule.transaction));
}
