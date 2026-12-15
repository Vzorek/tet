import type ts from "typescript";
import type { Expr, FieldSort } from "../verification/model.js";
import { verify } from "../verification/verifier.js";
import { located, type Capture, type GameModel, type Operand, type Operation, type Predicate, type RecordPart, type SetupKey } from "./game-model.js";

/**
 * Warning: an arm of a `guards` or `match` that can never run, as the arms before it hold whenever it does
 * (docs/rules.md).
 */
export const unreachableArmCode = 1020;

/** One branched event's arms (an encounter's binding, or an event's or tick's guards and match), by key, in order. */
export type ArmBinding = { className: string; keys: string[] };

/**
 * Arm `arm` of `binding` may never run, as the search found no state where it does: the names of the earlier arms it
 * found can hold with it. `confirm` asks Z3: the names of the earlier arms that can hold with it when it never runs,
 * undefined when Z3 does not prove that it never runs.
 */
export type UnreachableArm = {
  binding: ArmBinding; arm: number; covering: string[]; confirm: () => Promise<string[] | undefined>;
};

/**
 * The arms the author wrote that never run, of one event's `ways` through its branches, each the arms it takes, outer
 * before inner; `dead` tells the ways that never run. An arm never runs when no way that takes it does: one of two
 * `guards` side by side may well run though a pair of their arms never does. Of arms one in the other only the cause is
 * given: the outer one, with which those in it never run, unless it has no way but through the tests in it.
 */
export function neverTaken<T extends { id: object; last: boolean }>(ways: readonly (readonly T[])[], dead: (way: number) => boolean): T[] {
  const taking = new Map<object, { choice: T; ways: number[] }>();
  ways.forEach((way, index) => way.forEach(choice => {
    if (!taking.has(choice.id)) taking.set(choice.id, { choice, ways: [] });
    taking.get(choice.id)!.ways.push(index);
  }));
  const never = [...taking.values()].filter(item => item.ways.every(dead));
  const after = (way: number, id: object) => ways[way].slice(ways[way].findIndex(choice => choice.id === id) + 1);
  const causes = never.filter(item => item.ways.some(way => after(way, item.choice.id).every(choice => choice.last)));
  return causes.filter(item => !causes.some(outer => outer !== item &&
    item.ways.every(way => after(way, outer.choice.id).some(choice => choice.id === item.choice.id)
      && ways[way].some(choice => choice.id === outer.choice.id)))).map(item => item.choice);
}

type Variable = { key: string; label: string; min: number; max: number; labels?: SetupKey["labels"]; mask?: boolean };
type Term = { variable: string } | { value: number };
type Constraint =
  | { kind: "compare"; left: string; op: "ge" | "le" | "gt" | "lt" | "eq" | "ne"; right: Term }
  | { kind: "bit"; index: string; mask: Term; set: boolean }
  | { kind: "any"; of: Constraint[] };

const maxU32 = 0xffffffff;
/** Assignments the search tries before it gives up and says nothing: far above what a game's few fields need. */
const maxSteps = 200_000;
/** Stand-ins for device ids the build does not know: this device's own and a transaction's other side. */
const selfId = maxU32 + 1, counterpartId = maxU32 + 2;
const negated = { ge: "lt", le: "gt", gt: "le", lt: "ge", eq: "ne", ne: "eq" } as const;

/**
 * The arms of each binding that never run: arm k runs when its guard holds and no earlier arm's does, so it never runs
 * when its guard and the negation of every earlier guard cannot hold together over the declared bounds of what they
 * read. Setup values are unknown, so a param ranges over its declared bounds too. A guard reading what the build
 * cannot bound (timers, LVars, heard times, `has`) is taken as satisfiable, and an earlier arm with one as not
 * covering anything; if the search gives up, nothing is reported. The search tries bounds, constants ±1 and labels
 * only, so it finds most arms that run quickly; an arm it finds no state for is a candidate, which `confirm` proves with
 * Z3 over every value in the bounds. Each one names the earlier arms that can hold with it.
 */
export function unreachableArms(games: readonly GameModel[], bindings: readonly ArmBinding[], keys: readonly SetupKey[]):
  UnreachableArm[] {
  const out: UnreachableArm[] = [];

  for (const binding of bindings) {
    const game = games.find(item => item.classInfo?.name === binding.className);
    if (!game || binding.keys.length < 2) continue;
    const operations = binding.keys.map(key => game.operations.find(item => (item.key ?? item.name) === key)!);

    for (let k = 1; k < operations.length; ++k) {
      const arm = problem(games, game, keys, operations[k], operations.slice(0, k));
      if (solve(arm) !== "disjoint") continue;
      const earlier = operations.slice(0, k);
      const pairs = earlier.map(item => problem(games, game, keys, operations[k], [], item));
      const covering = earlier.filter((_, index) => solve(pairs[index]) !== "disjoint");
      // The search tries some values only; Z3 decides over every value in the bounds.
      const confirm = async () => {
        if (await exact(arm) !== "disjoint") return undefined;
        const found: string[] = [];
        for (const [index, item] of earlier.entries()) {
          if (await exact(pairs[index]) !== "disjoint") found.push(located(item));
        }
        return found;
      };
      out.push({ binding, arm: k, covering: covering.map(located), confirm });
    }
  }

  return out;
}

/** Whether `arm` and every one of `also` can hold while none of `earlier` does: the variables and constraints. */
type Problem = { variables: Variable[]; constraints: Constraint[] } | "disjoint";

function problem(games: readonly GameModel[], game: GameModel, keys: readonly SetupKey[], arm: Operation,
  earlier: readonly Operation[], ...also: Operation[]): Problem {
  const variables = new Map<string, Variable>();

  const variable = (item: Variable) => {
    if (!variables.has(item.key)) variables.set(item.key, item);
    return item.key;
  };

  const fieldName = (code: number) => {
    const owner = games[(code >>> 16) - 1];
    const field = owner?.fields.find(item => item.fieldCode === (code & 0xffff));
    return owner && field ? `${owner.classInfo!.name}.${field.name}` : `field ${code}`;
  };

  const labelsOf = (index: number, owner = game) => {
    const initializer = owner.fields[index]?.initializer;
    return initializer?.kind === "bundle" ? keys.find(key => key.name === initializer.name)?.labels : undefined;
  };

  const neighborLabels = (code: number) => {
    const owner = games[(code >>> 16) - 1];
    const index = owner?.fields.findIndex(item => item.fieldCode === (code & 0xffff)) ?? -1;
    return owner && index >= 0 ? labelsOf(index, owner) : undefined;
  };

  const field = (code: number) => {
    const item = game.fields[code - 1];
    const device = item.codecKind === "device";
    return variable({ key: `field:${code}`, label: item.name, min: device ? 0 : item.min ?? 0,
      max: device ? counterpartId : item.max ?? maxU32, labels: labelsOf(code - 1) });
  };

  const capture = (descriptors: readonly Capture[], code: number) => {
    const item = descriptors.find(capture => capture.code === code)!;
    const observe = item.observe;
    // A bound neighbor's value is the same in every arm: they bind the same neighbor.
    if (observe?.kind === "neighborValue") {
      return variable({ key: `neighbor:${observe.code}`, label: fieldName(observe.code), min: item.min, max: item.max,
        labels: neighborLabels(observe.code) });
    }
    if (observe?.kind === "neighbor") return variable({ key: "neighbor", label: "neighbor", min: 0, max: maxU32 });
    return variable({ key: `capture:${item.name}`, label: item.name, min: item.min, max: item.max });
  };

  /** A rule's guard as constraints that all hold; undefined if it reads what the build cannot bound. */
  const guard = (rule: Operation): Constraint[] | undefined => {
    const constraints: Constraint[] = [];
    let bounded = true;
    const descriptors = rule.captures ?? [];
    const term = (operand: Operand): Term => {
      // A computed number is not bounded here: the guard is unknown.
      if (operand.arith) {
        bounded = false;
        return { value: 0 };
      }
      if (operand.self) return { value: selfId };
      if (operand.counterpart) return { value: counterpartId };
      if (operand.capture !== undefined) return { variable: capture(descriptors, operand.capture) };
      if (operand.valueField !== undefined) return { variable: field(operand.valueField) };
      if (operand.container !== undefined) return { variable: container(operand.container, operand.position, operand.part) };
      return { value: operand.value };
    };
    const container = (code: number, position?: number, part?: RecordPart) => {
      const item = game.containers![code - 1];
      const size = variable({ key: `size:${code}`, label: `${item.name}.size()`, min: 0, max: item.capacity });
      if (position === undefined) return size;
      // An element past the size makes the guard false: the element exists only if the size reaches it.
      constraints.push({ kind: "compare", left: size, op: "ge", right: { value: position < 0 ? 1 : position + 1 } });
      const label = `${position < 0 ? `${item.name}.last()` : `${item.name}.at(${position})`}${part ? `.${part.name}` : ""}`;
      return variable({ key: `element:${code}:${position}${part ? `:${part.name}` : ""}`, label, min: part ? 0 : item.min,
        max: part ? part.max : item.max });
    };

    const codes = rule.predicates ?? (rule.predicate ? [rule.predicate] : []);
    for (const predicate of codes.map(code => game.predicates[code - 1])) {
      const add = (left: string, op: "ge" | "le" | "eq" | "ne", operand: Predicate) =>
        constraints.push({ kind: "compare", left, op, right: term(operand) });

      switch (predicate.source) {
        case "field": add(field(predicate.code), "ge", predicate); break;
        case "atMost": add(field(predicate.code), "le", predicate); break;
        case "capture": add(capture(descriptors, predicate.code), "ge", predicate); break;
        case "captureAtMost": add(capture(descriptors, predicate.code), "le", predicate); break;
        case "absent":
          constraints.push({ kind: "compare", left: capture(descriptors, predicate.code), op: "eq", right: { value: 0 } });
          break;
        case "equal": add(field(predicate.code), "eq", predicate); break;
        case "differs": add(field(predicate.code), "ne", predicate); break;
        case "container": {
          if (predicate.test === "has") {
            bounded = false;
            break;
          }
          const subject = container(predicate.code, predicate.index, predicate.part);
          if (predicate.test === "inBits" || predicate.test === "notInBits") {
            const mask = term(predicate);
            if ("variable" in mask) variables.get(mask.variable)!.mask = true;
            constraints.push({ kind: "bit", index: subject, mask, set: predicate.test === "inBits" });
          } else {
            const op = predicate.test === "atLeast" ? "ge" : predicate.test === "atMost" ? "le"
              : predicate.test === "is" ? "eq" : "ne";
            add(subject, op, predicate);
          }
          break;
        }
        default: bounded = false; // Timers, due times, LVars, shared values, heard times.
      }
    }
    return bounded ? constraints : undefined;
  };

  const negate = (constraint: Constraint): Constraint => {
    switch (constraint.kind) {
      case "compare": return { ...constraint, op: negated[constraint.op] };
      case "bit": return { ...constraint, set: !constraint.set };
      case "any": throw new Error("only a guard's own constraints are negated");
    }
  };

  // Unbounded parts of a guard are taken as satisfiable; an earlier arm with one may not hold, so it covers nothing.
  const constraints = [arm, ...also].flatMap(rule => guard(rule) ?? []);
  for (const before of earlier) {
    const all = guard(before);
    if (!all) continue;
    // An earlier arm with no condition always holds.
    if (!all.length) return "disjoint";
    constraints.push({ kind: "any", of: all.map(negate) });
  }

  return { variables: [...variables.values()], constraints };
}

/** How much Z3 may do for one arm: far more than the few fields of a guard need. */
const resourceLimit = 400_000;

/**
 * Whether `problem` has a solution, decided by Z3 over every value in the bounds: a mask variable is the sum of its 32
 * bits. "unknown" when Z3 reaches its limit.
 */
async function exact(problem: Problem): Promise<"disjoint" | "satisfiable" | "unknown"> {
  if (problem === "disjoint") return "disjoint";
  const fields: Record<string, FieldSort> = { holds: "bool" };
  const names = new Map(problem.variables.map((item, index) => [item.key, `v${index}`]));
  const domain: Expr[] = [];
  const int = (value: number): Expr => ({ kind: "int", value });
  const variable = (key: string): Expr => ({ kind: "field", name: names.get(key)! });
  const bits = new Map<string, Expr[]>();
  for (const item of problem.variables) {
    fields[names.get(item.key)!] = "int";
    const value = variable(item.key);
    domain.push({ kind: "ge", left: value, right: int(item.min) }, { kind: "le", left: value, right: int(item.max) });
    if (!item.mask) continue;
    const own = Array.from({ length: 32 }, (_, bit): Expr => {
      fields[`${names.get(item.key)}b${bit}`] = "bool";
      return { kind: "field", name: `${names.get(item.key)}b${bit}` };
    });
    bits.set(item.key, own);
    const sum = own.reduce<Expr>((total, bit, index) =>
      ({ kind: "add", left: total, right: { kind: "ite", condition: bit, then: int(2 ** index), else: int(0) } }), int(0));
    domain.push({ kind: "eq", left: value, right: sum });
  }
  const term = (item: Term): Expr => "value" in item ? int(item.value) : variable(item.variable);
  const encode = (constraint: Constraint): Expr => {
    if (constraint.kind === "any") return { kind: "or", operands: constraint.of.map(encode) };
    if (constraint.kind === "bit") {
      const index = variable(constraint.index);
      const at = (bit: number): Expr => ({ kind: "eq", left: index, right: int(bit) });
      const mask = constraint.mask;
      const set: Expr = { kind: "or", operands: Array.from({ length: 32 }, (_, bit): Expr[] => "value" in mask
        ? Math.floor(mask.value / 2 ** bit) % 2 === 1 ? [at(bit)] : []
        : [{ kind: "and", operands: [at(bit), bits.get(mask.variable)![bit]] }]).flat() };
      return constraint.set ? set : { kind: "not", operand: set };
    }
    const left = variable(constraint.left), right = term(constraint.right);
    return constraint.op === "ne" ? { kind: "not", operand: { kind: "eq", left, right } } : { kind: constraint.op, left, right };
  };
  // Proving the marker false after a step from any state where they hold proves that none does.
  const result = await verify({
    model: {
      fields, invariant: { kind: "field", name: "holds" },
      transitions: { test: {
        precondition: { kind: "and", operands: [...domain, ...problem.constraints.map(encode)] },
        assignments: { holds: { kind: "bool", value: false } },
      } },
    },
    property: "invariant-preservation", operation: "test",
  }, { resourceLimit });
  return result.status === "proven" ? "disjoint" : result.status === "disproven" ? "satisfiable" : "unknown";
}

/** A backtracking search over each variable's candidate values: its bounds, the constants near them, small values. */
function solve(problem: Problem): "disjoint" | "unknown" | Map<string, number> {
  if (problem === "disjoint") return problem;
  const { variables, constraints } = problem;
  const constants = new Set<number>([0, 1, 2]);
  const collect = (constraint: Constraint): void => {
    if (constraint.kind === "any") return constraint.of.forEach(collect);
    const right = constraint.kind === "compare" ? constraint.right : constraint.mask;
    if ("value" in right) for (const value of [right.value - 1, right.value, right.value + 1]) constants.add(value);
  };
  constraints.forEach(collect);

  const candidates = new Map(variables.map(item => {
    const values = new Set([item.min, item.max, ...constants, ...item.labels?.map(label => label.value) ?? []]);
    for (const other of variables) values.add(other.min).add(other.max);
    // A mask needs each bit an index may name, alone or with the others.
    if (item.mask) for (let bit = 0; bit < 32; ++bit) values.add(2 ** bit);
    if (item.mask) values.add(maxU32);
    const own = [...values].filter(value => value >= item.min && value <= item.max ||
      (item.max >= selfId - 1 && value >= selfId));
    return [item.key, own.sort((a, b) => a - b)];
  }));

  const value = (assignment: Map<string, number>, term: Term) =>
    "value" in term ? term.value : assignment.get(term.variable);

  const holds = (assignment: Map<string, number>, constraint: Constraint): boolean => {
    if (constraint.kind === "any") return constraint.of.some(item => holds(assignment, item));
    if (constraint.kind === "bit") {
      const index = assignment.get(constraint.index), mask = value(assignment, constraint.mask);
      if (index === undefined || mask === undefined) return true;
      const bit = index < 32 ? Math.floor(mask / 2 ** index) % 2 === 1 : false;
      return bit === constraint.set;
    }
    const left = assignment.get(constraint.left), right = value(assignment, constraint.right);
    if (left === undefined || right === undefined) return true;
    switch (constraint.op) {
      case "ge": return left >= right;
      case "le": return left <= right;
      case "gt": return left > right;
      case "lt": return left < right;
      case "eq": return left === right;
      case "ne": return left !== right;
    }
  };

  let steps = 0;
  const assignment = new Map<string, number>();
  const search = (index: number): boolean | "unknown" => {
    if (index === variables.length) return true;
    const item = variables[index];
    for (const candidate of candidates.get(item.key)!) {
      if (++steps > maxSteps) return "unknown";
      assignment.set(item.key, candidate);
      if (constraints.every(constraint => holds(assignment, constraint))) {
        const result = search(index + 1);
        if (result !== false) return result;
      }
    }
    assignment.delete(item.key);
    return false;
  };

  const result = search(0);
  return result === "unknown" ? "unknown" : result ? assignment : "disjoint";
}

/** GAME1020 warnings that wait for Z3 to prove that their arms never run: what each says once it does. */
const pending = new WeakMap<ts.Diagnostic, () => Promise<string | undefined>>();

/** Hold `diagnostic` until `settleArmWarnings`: `proof` gives its message once its arms are proven never to run. */
export function pendArmWarning(diagnostic: ts.Diagnostic, proof: () => Promise<string | undefined>): void {
  pending.set(diagnostic, proof);
}

/**
 * Proves each held GAME1020 warning of `diagnostics` with Z3 (`pendArmWarning`): one proven gets its message, one not
 * proven is taken out, as its arm may run after all.
 */
export async function settleArmWarnings(diagnostics: ts.Diagnostic[]): Promise<void> {
  for (let index = diagnostics.length - 1; index >= 0; --index) {
    const proof = pending.get(diagnostics[index]);
    if (!proof) continue;
    pending.delete(diagnostics[index]);
    const message = await proof();
    if (message === undefined) diagnostics.splice(index, 1);
    else diagnostics[index].messageText = message;
  }
}
