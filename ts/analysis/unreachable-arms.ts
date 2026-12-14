import { located, type Capture, type GameModel, type Operand, type Operation, type Predicate, type RecordPart, type SetupKey } from "./game-model.js";

/**
 * Warning: an arm of a `guards` or `match` that can never run, as the arms before it hold whenever it does
 * (docs/rules.md).
 */
export const unreachableArmCode = 1020;

/** One branched event's arms (an encounter's binding, or an event's or tick's guards and match), by key, in order. */
export type ArmBinding = { className: string; keys: string[] };

/** Arm `arm` of `binding` never runs: the names of the earlier arms that can hold with it. */
export type UnreachableArm = { binding: ArmBinding; arm: number; covering: string[] };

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
 * only, so "never runs" means it found no state where the arm runs. Each one names the earlier arms that can hold with
 * it.
 */
export function unreachableArms(games: readonly GameModel[], bindings: readonly ArmBinding[], keys: readonly SetupKey[]):
  UnreachableArm[] {
  const out: UnreachableArm[] = [];

  for (const binding of bindings) {
    const game = games.find(item => item.classInfo?.name === binding.className);
    if (!game || binding.keys.length < 2) continue;
    const operations = binding.keys.map(key => game.operations.find(item => (item.key ?? item.name) === key)!);

    for (let k = 1; k < operations.length; ++k) {
      if (search(games, game, keys, operations[k], operations.slice(0, k)) !== "disjoint") continue;
      const covering = operations.slice(0, k).filter(earlier => search(games, game, keys, operations[k], [], earlier) !== "disjoint");
      out.push({ binding, arm: k, covering: covering.map(located) });
    }
  }

  return out;
}

/** Whether `arm` and every one of `also` can hold while none of `earlier` does; a state where they do. */
function search(games: readonly GameModel[], game: GameModel, keys: readonly SetupKey[], arm: Operation,
  earlier: readonly Operation[], ...also: Operation[]): "disjoint" | "unknown" | string[] {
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

  const found = solve([...variables.values()], constraints);
  if (found === "unknown" || found === "disjoint") return found;
  return [...variables.values()].filter(item => !item.key.startsWith("size:") && item.key !== "neighbor")
    .map(item => `${item.label} = ${show(item, found.get(item.key)!)}`);
}

function show(item: Variable, value: number): string {
  if (value === selfId) return "this device";
  if (value === counterpartId) return "another device";
  return item.labels?.find(label => label.value === value)?.label ?? String(value);
}

/** A backtracking search over each variable's candidate values: its bounds, the constants near them, small values. */
function solve(variables: Variable[], constraints: Constraint[]): "disjoint" | "unknown" | Map<string, number> {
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
