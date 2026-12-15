import ts from "typescript";
import {
  callbackEffects, callbackWrites, located, operationPredicates, ruleArms, type Action, type Field, type GameModel, type Operand, type Predicate,
} from "./game-model.js";

/**
 * A guard on a counter that only grows (or only shrinks) stops its own rule after so many firings: a warning, an
 * information from `quietFirings` on, which a session rarely reaches.
 */
export const ruleLifetimeCode = 1034;

/** From this many firings on, a rule's end is told as an information: few sessions see it. */
export const quietFirings = 10_000;

/** Which way every write of a field moves it: `up` (only `add`s), `down` (only `subtract`s). */
export type Direction = "up" | "down";

/** One rule as it runs: an event or an arm of one, a request rule's arm, a reaction's arm. */
export interface Rule {
  role: "event" | "request" | "reaction";
  name: string;
  node?: ts.Node;
  predicates: readonly Predicate[];
  apply: readonly Action[];
  /** An event's arm that has arms after it, tried when its guard does not hold. */
  arms: "none" | "later" | "last";
  /** A tick: made by the runtime every period. */
  tick?: boolean;
  /** The root class's event made for a step of the game's schedule or for the organizer's change of a runtime param. */
  made?: boolean;
}

/**
 * A guard that stops its rule: counter `field` (index in `GameModel.fields`) moves only `direction`, the rule moves it
 * by `step` each time, and its guard tests it against `limit`; so the rule runs at most `firings` times in a session.
 */
export interface Lifetime {
  field: number;
  direction: Direction;
  limit: number;
  step: number;
  /** What the counter starts at: its literal, or the bound it starts nearest the limit when a setup or a draw gives it. */
  start: number;
  firings: number;
  /** The limit is the counter's last value its step does not carry past its bound: the guard only kept writes in bounds. */
  boundsOnly: boolean;
}

/** The rules of a class, in the order `verifyScopedPackage` takes its inputs: its events, request rules and reactions. */
export function rulesOf(game: GameModel): Rule[] {
  return [
    ...game.operations.map((operation): Rule => ({
      role: "event", name: operation.name, node: operation.armNode ?? operation.sourceNode,
      predicates: operationPredicates(game, operation), apply: operation.apply,
      // An encounter's arms share their rule's place; the runtime chains an event's.
      arms: operation.arm === undefined ? "none" : game.operations.some(other => (operation.encounter ? other.encounter &&
        other.sourceNode === operation.sourceNode : other.event === operation.event) && (other.arm ?? 0) > operation.arm!) ? "later" : "last",
      made: !!operation.spends || operation.schedule !== undefined || !!operation.param, tick: !!operation.tick,
    })),
    ...(game.requests ?? []).flatMap(request => ruleArms(request).map((arm): Rule => ({
      role: "request", name: request.name, node: request.sourceNode,
      predicates: arm.predicates.map(index => game.predicates[index - 1]), apply: arm.apply, arms: "none",
    }))),
    ...(game.reactions ?? []).flatMap(reaction => ruleArms(reaction).map((arm): Rule => ({
      role: "reaction", name: `on ${reaction.timelineEvent}`, node: reaction.sourceNode,
      predicates: arm.predicates.map(index => game.predicates[index - 1]), apply: arm.apply, arms: "none",
    }))),
  ];
}

/** Every action list that may write the class's fields: rules, merges, transaction rules. */
function writers(game: GameModel): (readonly Action[])[] {
  return [
    ...game.operations.flatMap(operation => [operation.apply, operation.reconcile, operation.merge?.apply ?? []]),
    ...(game.requests ?? []).flatMap(request => ruleArms(request).map(arm => arm.apply)),
    ...(game.reactions ?? []).flatMap(reaction => ruleArms(reaction).map(arm => arm.apply)),
    ...(game.transactions ?? []).flatMap(part => [
      ...part.respond ? ruleArms(part.respond).map(arm => arm.apply) : [],
      ...part.settled ? ruleArms({ predicates: [], ...part.settled }).map(arm => arm.apply) : [],
    ]),
  ];
}

/** A number the build knows: a literal, not a field, an input or a computed one. */
const literal = (item: Operand) => item.capture === undefined && item.valueField === undefined && !item.arith &&
  !item.self && !item.counterpart && item.container === undefined && !item.holds ? item.value : undefined;

/**
 * The class's own number fields that every write moves one way only: `up` when each is an `add` (every operand is at
 * least 0, but a computed one may be negative), `down` when each is a `subtract`. A field a JS callback may write, a
 * field of the game (others change it) or one never written is neither.
 */
export function monotoneFields(game: GameModel): Map<number, Direction> {
  const lists = writers(game);
  const out = new Map<number, Direction>();
  for (const [index, field] of game.fields.entries()) {
    if (field.section !== "state" || (field.scope !== "local" && field.scope !== "neighborhood") ||
      (field.codecKind ?? "number") !== "number" || field.name.includes("__")) continue;
    if (lists.some(items => callbackWrites(game, items, field.scope) ||
      callbackEffects(game, items).some(effect => effect.kind === "schedule" && effect.code === index + 1))) continue;
    const kinds = new Set(lists.flat().filter(item => item.code === index + 1 &&
      ["add", "addClamped", "subtract", "subtractClamped", "set", "schedule"].includes(item.kind))
      .map(item => item.arith ? "computed" : item.kind));
    if (!kinds.size) continue;
    if ([...kinds].every(kind => kind === "add" || kind === "addClamped")) out.set(index, "up");
    else if ([...kinds].every(kind => kind === "subtract" || kind === "subtractClamped")) out.set(index, "down");
  }
  return out;
}

/** Where counter `field` starts: its literal, else the end of its range that gives its rule the most firings. */
function startOf(field: Field, direction: Direction): number {
  const literalStart = field.initializer === undefined || field.initializer.kind === "literal";
  if (literalStart) return field.initializer?.kind === "literal" ? field.initializer.value : field.value;
  return direction === "up" ? field.min ?? 0 : field.max ?? 0xffff_ffff;
}

/**
 * The guards that stop `rule`: each guard on a counter that moves one way only, which the rule itself moves that way
 * by a literal step, against a literal limit (`atMost` of a growing one, `atLeast` of a shrinking one). Least firings
 * first.
 */
export function lifetimes(game: GameModel, rule: Rule, monotone = monotoneFields(game)): Lifetime[] {
  const out: Lifetime[] = [];
  for (const predicate of rule.predicates) {
    const direction = predicate.source === "atMost" ? "up" : predicate.source === "field" ? "down" : undefined;
    const index = predicate.code - 1;
    const limit = literal(predicate);
    if (!direction || monotone.get(index) !== direction || limit === undefined) continue;
    const steps = rule.apply.filter(item => item.code === index + 1 &&
      (direction === "up" ? item.kind === "add" || item.kind === "addClamped" : item.kind === "subtract" || item.kind === "subtractClamped"))
      .map(item => literal(item) ?? 0);
    const step = steps.reduce((sum, item) => sum + item, 0);
    if (!step) continue;
    const field = game.fields[index];
    const min = field.min ?? 0, max = field.max ?? 0xffff_ffff;
    const start = startOf(field, direction);
    const room = direction === "up" ? limit - start : start - limit;
    const firings = room < 0 ? 0 : Math.floor(room / step) + 1;
    // A limit at or past the bound holds always (GAME1033); one the step would carry past the bound only kept writes in it.
    if (direction === "up" ? limit >= max : limit <= min) continue;
    out.push({ field: index, direction, limit, step, start, firings, boundsOnly: direction === "up" ? limit + step >= max : limit - step <= min });
  }
  return out.sort((a, b) => a.firings - b.firings);
}

/**
 * Each rule that a bounds-only guard on a growing counter stops after so many firings (GAME1034), at its rule or arm:
 * once the counter is past the limit, the whole rule is refused, not clamped. Writes clamp at the bounds by themselves
 * (docs/rules.md#what), so such a guard is better dropped. A limit below the bound is the game's own (the first three
 * arrivals), and a shrinking counter's floor is usually its point (lives, ammunition): neither is reported.
 */
export function ruleLifetimeDiagnostics(game: GameModel): ts.Diagnostic[] {
  const monotone = monotoneFields(game);
  const out: ts.Diagnostic[] = [];
  for (const rule of rulesOf(game)) {
    if (!rule.node || rule.made) continue;
    const [first] = lifetimes(game, rule, monotone).filter(item => item.direction === "up" && item.boundsOnly);
    if (!first) continue;
    const field = game.fields[first.field];
    const what = rule.role === "reaction" ? "This reaction" : rule.role === "request" ? "This request rule"
      : rule.arms !== "none" ? "This arm" : rule.tick ? "This tick" : `Event "${rule.name}"`;
    const then = rule.arms === "later" ? "the arms after it are tried instead" : rule.arms === "last" ? "no arm runs"
      : rule.role === "event" && !rule.tick ? "the whole event is refused" : "it does nothing";
    const runs = first.firings === 0 ? `never runs: ${field.name} starts at ${first.start}, past ${first.limit}, and only grows ` +
        "(organizer corrections aside)"
      : `runs at most ${first.firings} ${first.firings === 1 ? "time" : "times"} in a session: it adds ${first.step} to ` +
        `${field.name}, which starts at ${first.start} and only grows (organizer corrections aside), and its guard needs ` +
        `${field.name} at most ${first.limit}. After that ${then}`;
    out.push({
      file: rule.node.getSourceFile(), start: rule.node.getStart(), length: rule.node.getWidth(), source: "GAME",
      code: ruleLifetimeCode,
      category: first.firings >= quietFirings ? ts.DiagnosticCategory.Message : ts.DiagnosticCategory.Warning,
      messageText: `${what} ${runs}. A write stops at its field's bounds by itself, so the guard is not needed: drop it, ` +
        `and ${field.name} stops at ${field.max}.`,
    });
  }
  return out;
}

/**
 * The most times the root may push timeline event `code` in a session, by the counters that stop the root's rules
 * that push it (`lifetimes`), with each such rule's bound as messages show it; undefined when a rule that pushes it has
 * none, or a JS callback may push it.
 */
export function pushBound(root: GameModel, code: number): { count: number; rules: string[] } | undefined {
  const monotone = monotoneFields(root);
  let count = 0;
  const rules: string[] = [];
  // A step of the game's schedule runs once, and its bytes count apart (`scheduleBytes`).
  for (const rule of rulesOf(root).filter(item => item.role !== "reaction" && !item.made)) {
    if (callbackEffects(root, rule.apply).some(effect => effect.kind === "push" && effect.code === code)) return undefined;
    const pushes = rule.apply.filter(item => item.kind === "push" && item.code === code).length;
    if (!pushes) continue;
    const [first] = lifetimes(root, rule, monotone);
    if (!first) return undefined;
    count += pushes * first.firings;
    const field = root.fields[first.field].name;
    rules.push(`${located({ name: rule.name, sourceNode: rule.node })} runs at most ${first.firings} times, as its guard needs ` +
      `${field} at ${first.direction === "up" ? "most" : "least"} ${first.limit}`);
  }
  return { count, rules };
}

/** Whether only the organizer's inputs on the root push timeline event `code`: the root class's own events. */
export function organizerPushes(root: GameModel, code: number): boolean {
  const pushing = rulesOf(root).filter(rule => rule.role !== "reaction" && (rule.apply.some(item => item.kind === "push" && item.code === code) ||
    callbackEffects(root, rule.apply).some(effect => effect.kind === "push" && effect.code === code)));
  return pushing.length > 0 && pushing.every(rule => rule.role === "event" && !rule.made);
}
