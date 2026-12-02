import ts from "typescript";
import type { Expr, SemanticModel, StateTransition, VerificationOptions, VerificationResult } from "../verification/model.js";
import { verify } from "../verification/verifier.js";
import { operationPredicates, type Action, type NativeGame, type Operation } from "./native-model.js";

/** These results describe the bounded native IR, not arbitrary TypeScript or reachable game states. */
export interface ScopedOperationVerification {
  readonly scope: "bounded-native-scalar-state";
  deviceClass: string;
  operation: string;
  predicateMonotonicity: VerificationResult;
  invariantPreservation: VerificationResult;
  preconditionStability: VerificationResult;
  commutativity: VerificationResult;
  invariantConfluence: VerificationResult;
  guaranteedEffectPreservation: VerificationResult;
  predicateAlwaysTrue: VerificationResult;
  /** Broader domain needed by direct Game APIs, whose input state may violate declared bounds. */
  predicateTrueForAllU32Inputs: VerificationResult;
  predicateElided: boolean;
}

const wordMax = 0xffff_ffff;
const yes: Expr = { kind: "bool", value: true };
const int = (value: number): Expr => ({ kind: "int", value });
const field = (name: string): Expr => ({ kind: "field", name });
const bin = (kind: "add" | "sub" | "eq" | "lt" | "le" | "gt" | "ge", left: Expr, right: Expr): Expr => ({ kind, left, right });
const and = (...items: Expr[]): Expr => {
  const operands = items.filter(item => item !== yes);
  return operands.length === 0 ? yes : operands.length === 1 ? operands[0] : { kind: "and", operands };
};
const choose = (condition: Expr, then: Expr, otherwise: Expr): Expr =>
  then === otherwise ? then : condition === yes ? then : ({ kind: "ite", condition, then, else: otherwise });
const bounded = (value: Expr, min: number, max: number): Expr => and(bin("ge", value, int(min)), bin("le", value, int(max)));
const unknown = (reason: string): VerificationResult => ({ status: "unknown", reason });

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
    if (count > 50_000) throw new Unsupported("Native semantic expression exceeds the analysis complexity budget");
  }
  memo.set(expression, count);
  return count;
}

export function scopedModel(game: NativeGame, operation: Operation) {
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
  const ownCaptures = captures(operation, "a", true);
  // One independent event's capture vector suffices for the nondeterministic concurrent choice.
  const concurrentCaptures = game.operations.map(op => captures(op, "b", false));
  for (const name of Object.keys(fields)) if (name.startsWith("b")) domain.push(bounded(field(name), 0, wordMax));
  fields.choice = "int";
  domain.push(bounded(field("choice"), 0, Math.max(0, game.operations.length - 1)));

  function operand(item: Pick<Action, "value" | "valueField" | "capture" | "element">, state: Expr[], values: Map<string, Expr>): Expr {
    if (item.capture) {
      const value = values.get(`${item.capture}:${item.element ?? 0}`);
      if (!value) throw new Unsupported("Unknown native capture operand");
      return value;
    }
    if (item.valueField) {
      const value = state[item.valueField - 1];
      if (!value) throw new Unsupported("Unknown native field operand");
      return value;
    }
    return int(item.value);
  }
  function actions(items: readonly Action[], values: Map<string, Expr>) {
    const state = [...initial];
    const valid: Expr[] = [];
    for (const item of items) {
      const index = item.code - 1;
      if (!state[index] || game.fields[index].section === "info") throw new Unsupported("Unknown or immutable native action target");
      const value = operand(item, state, values);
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
        default: throw new Unsupported("Unsupported native action kind");
      }
      boundedExpression(state[index]);
    }
    for (const [index, item] of game.fields.entries()) {
      if (state[index] !== initial[index]) valid.push(bounded(state[index], item.min ?? 0, item.max ?? wordMax));
    }
    return { state, valid: and(...valid) };
  }
  function semantics(op: Operation, values: Map<string, Expr>) {
    // The optional list extends the legacy single-index form without changing its meaning.
    const guard = and(...operationPredicates(game, op).map(predicate => {
      if (predicate?.source === "time") {
        const time = values.get("time");
        if (!time) throw new Unsupported("A timer on an event that records no game time");
        return bin("ge", time, int(predicate.value));
      }
      if (predicate?.source === "due") {
        // A pending due time lives in a mutable scalar field, so this guard is as stable as that field.
        const time = values.get("time");
        const pending = initial[predicate.code - 1];
        if (!time || !pending) throw new Unsupported("A due guard without a recorded game time or due field");
        return and(bin("ge", pending, int(1)), bin("ge", time, pending));
      }
      if (!predicate || predicate.source !== "field" || !initial[predicate.code - 1]) throw new Unsupported("Ledger authorization is not scalar state");
      return bin("ge", initial[predicate.code - 1], operand(predicate, initial, values));
    }));
    const apply = actions(op.apply, values);
    const reconcile = actions(op.reconcile, values);
    const enabled = and(guard, apply.valid);
    const replay = initial.map((original, index) => choose(enabled, apply.state[index], choose(reconcile.valid, reconcile.state[index], original)));
    return { guard, enabled, replay, apply: apply.state };
  }
  const own = semantics(operation, ownCaptures.map);
  let concurrent = [...initial];
  for (let index = game.operations.length - 1; index >= 0; --index) {
    const other = semantics(game.operations[index], concurrentCaptures[index].map);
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
    const immutable = index < 0 || game.fields[index].section === "info";
    return bin(immutable ? "eq" : "le", { kind: "field", name, scope: "left" }, { kind: "field", name, scope: "right" });
  }));
  const model: SemanticModel = { fields, invariant, order, transitions };
  let complexity = 0;
  const memo = new Map<Expr, number>();
  for (const expression of [invariant, order, own.guard, ...Object.values(transitions).flatMap(t => [t.precondition ?? yes, ...Object.values(t.assignments)])]) {
    complexity += boundedExpression(expression, memo);
    if (complexity > 20_000) throw new Unsupported("Native semantic model exceeds the analysis complexity budget");
  }
  const elisionInvariant = and(
    ...initial.map(value => bounded(value, 0, wordMax)),
    ...domain.slice(game.fields.length),
  );
  return { model, guard: own.guard, elisionInvariant };
}

export async function verifyScopedGame(game: NativeGame, options: VerificationOptions = {}): Promise<ScopedOperationVerification[]> {
  const results: ScopedOperationVerification[] = [];
  options = { ...options, timeoutMs: options.timeoutMs ?? 100 };
  for (const operation of game.operations) {
    const unavailable = unknown("The native model does not establish this property");
    const result: ScopedOperationVerification = {
      scope: "bounded-native-scalar-state",
      deviceClass: game.classInfo?.name ?? "game", operation: operation.name,
      predicateMonotonicity: unavailable, invariantPreservation: unavailable,
      preconditionStability: unavailable, commutativity: unavailable,
      invariantConfluence: unknown("Ordered replay has no modeled binary state merge or joint-reachability proof"),
      guaranteedEffectPreservation: unknown("Scalar state has no declared irreversible effect; authorization is a separate property"),
      predicateAlwaysTrue: unavailable, predicateTrueForAllU32Inputs: unavailable, predicateElided: false,
    };
    try {
      if (operation.contribution) {
        result.guaranteedEffectPreservation = unknown("Stable ledger retention is enforced by construction, outside the scalar SMT model");
      }
      const { model, guard, elisionInvariant } = scopedModel(game, operation);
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
    } catch (error) {
      const failed = unknown(error instanceof Error ? error.message : String(error));
      result.predicateMonotonicity = result.invariantPreservation = result.preconditionStability = result.commutativity = result.predicateAlwaysTrue = result.predicateTrueForAllU32Inputs = failed;
    }
    // Random capture values are overapproximated independently; not every solver valuation need be seed-reachable.
    const random = game.operations.some(op => op.captures?.some(c => !c.payloadWord));
    if (random) {
      for (const key of ["predicateMonotonicity", "invariantPreservation", "preconditionStability", "commutativity", "predicateAlwaysTrue", "predicateTrueForAllU32Inputs"] as const) {
        const proof = result[key];
        if (proof.status === "disproven") result[key] = {
          status: "unknown", reason: "Counterexample uses an overapproximation of seeded random draws; seed reachability is unverified",
          candidateCounterexample: proof.counterexample,
        };
      }
    }
    results.push(result);
  }
  return results;
}

/** Only eliminate a universally true predicate. Never promote authorization or scalar effects to a ledger contribution. */
export function applyScopedVerification(game: NativeGame, results: ScopedOperationVerification[], diagnostics: ts.Diagnostic[]): void {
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
    if (!node || operation.contribution || result.preconditionStability.status === "proven") continue;
    const proof = result.preconditionStability;
    diagnostics.push({
      file: node.getSourceFile(), start: node.getStart(), length: node.getWidth(), source: "GAME",
      category: ts.DiagnosticCategory.Warning, code: proof.status === "disproven" ? 1001 : 1003,
      messageText: `${operation.name} -> ${operation.name}Dependency: ${proof.status === "disproven"
        ? `A concurrent operation can invalidate the effective precondition in the bounded native model. Counterexample: ${JSON.stringify(proof.counterexample)}`
        : `Precondition stability is unverified. ${proof.reason}`}`,
    });
  }
}
