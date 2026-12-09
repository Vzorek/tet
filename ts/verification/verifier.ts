import { init, type Arith, type Bool, type Context, type Model } from "z3-solver";
import type {
  CounterexampleState, Expr, StateTransition, VerificationOptions, VerificationQuery, VerificationResult,
} from "./model.js";

type Term = Arith | Bool;
type State = Map<string, Term>;
type Scope = Partial<Record<"state" | "left" | "right", State>>;

interface Check {
  name: string;
  violation: Bool;
  states: Record<string, State>;
}

class UnsupportedModel extends Error {}

let z3: ReturnType<typeof init> | undefined;
// Context lifetime is process-wide. Per-query contexts accumulate WASM memory
// until JS finalization, exhausting the WASM heap during large builds.
// Every query still owns an independent solver and releases its model/solver.
let verificationContext: Context | undefined;

/** Initialize explicitly so browser builds fail if the actual solver cannot load. */
export async function initializeVerification(overrides?: Parameters<typeof init>[0]): Promise<void> {
  try {
    const api = await (z3 ??= init(overrides));
    verificationContext ??= new api.Context("main");
  } catch (error) {
    z3 = undefined;
    throw error;
  }
}

function own<T>(record: Readonly<Record<string, T>>, key: string): T | undefined {
  return Object.hasOwn(record, key) ? record[key] : undefined;
}

function recordEntries<T>(record: Readonly<Record<string, T>> | undefined, label: string): [string, T][] {
  if (
    record == null || typeof record !== "object"
    || (Object.getPrototypeOf(record) !== null && Object.getPrototypeOf(record) !== Object.prototype)
  ) {
    throw new UnsupportedModel(`${label} must be a record`);
  }
  return Object.entries(record);
}

function buildChecks(context: Context, query: VerificationQuery): readonly Check[] {
  const { model, property } = query;
  const fields = recordEntries(model.fields, "Fields");
  const sorts = new Map(fields);
  if (fields.some(([, sort]) => sort !== "int" && sort !== "bool")) {
    throw new UnsupportedModel("Only int and bool fields are supported");
  }

  function fresh(prefix: string): State {
    return new Map(fields.map(([field, sort], index) => {
      const symbol = `${prefix}_${index}`;
      return [field, sort === "int" ? context.Int.const(symbol) : context.Bool.const(symbol)];
    }));
  }

  function asBool(term: Term): Bool {
    if (!context.isBool(term)) throw new UnsupportedModel("Expected a bool expression");
    return term;
  }

  function asInt(term: Term): Arith {
    if (!context.isArith(term) || !context.isInt(term)) throw new UnsupportedModel("Expected an int expression");
    return term;
  }

  function equal(left: Term, right: Term): Bool {
    if (context.isBool(left) !== context.isBool(right)) {
      throw new UnsupportedModel("Expected matching expression sorts");
    }
    return left.eq(right);
  }

  function compile(expression: Expr | undefined, scope: Scope): Term {
    if (expression == null || typeof expression !== "object") {
      throw new UnsupportedModel("Missing or unsupported expression");
    }
    switch (expression.kind) {
      case "int":
        if (typeof expression.value !== "bigint" && !Number.isSafeInteger(expression.value)) {
          throw new UnsupportedModel("Expected a bigint or safe integer literal");
        }
        return context.Int.val(expression.value);
      case "bool":
        if (typeof expression.value !== "boolean") throw new UnsupportedModel("Expected a boolean literal");
        return context.Bool.val(expression.value);
      case "field": {
        const name = expression.scope === undefined ? "state" : expression.scope;
        const field = Object.hasOwn(scope, name) ? scope[name]?.get(expression.name) : undefined;
        if (field === undefined) throw new UnsupportedModel(`Unknown field ${name}.${expression.name}`);
        return field;
      }
      case "not":
        return context.Not(asBool(compile(expression.operand, scope)));
      case "and":
      case "or": {
        if (!Array.isArray(expression.operands)) throw new UnsupportedModel("Expected an operand array");
        const operands = expression.operands.map(operand => asBool(compile(operand, scope)));
        return expression.kind === "and" ? context.And(...operands) : context.Or(...operands);
      }
      case "eq":
        return equal(compile(expression.left, scope), compile(expression.right, scope));
      case "ite": {
        const condition = asBool(compile(expression.condition, scope));
        const then = compile(expression.then, scope);
        const otherwise = compile(expression.else, scope);
        return context.isBool(then)
          ? context.If(condition, then, asBool(otherwise))
          : context.If(condition, asInt(then), asInt(otherwise));
      }
      case "add":
      case "sub":
      case "lt":
      case "le":
      case "gt":
      case "ge": {
        const left = asInt(compile(expression.left, scope));
        const right = asInt(compile(expression.right, scope));
        return left[expression.kind](right);
      }
      default:
        throw new UnsupportedModel("Unsupported expression kind");
    }
  }

  function predicate(expression: Expr | undefined, state: State): Bool {
    return asBool(compile(expression, { state }));
  }

  function invariant(state: State): Bool {
    return model.invariant === undefined ? context.Bool.val(true) : predicate(model.invariant, state);
  }

  function applyAssignments(input: State, scope: Scope, assignments: Readonly<Record<string, Expr>>, label: string): State {
    const output = new Map(input);
    for (const [field, expression] of recordEntries(assignments, label)) {
      const sort = sorts.get(field);
      if (sort === undefined) throw new UnsupportedModel(`Unknown assigned field ${field}`);
      const term = compile(expression, scope);
      output.set(field, sort === "int" ? asInt(term) : asBool(term));
    }
    return output;
  }

  function transition(name: string | undefined): StateTransition {
    if (name === undefined) throw new UnsupportedModel("Expected an operation name");
    recordEntries(model.transitions, "Operations");
    const result = own(model.transitions, name);
    if (!result) throw new UnsupportedModel(`Missing model for operation ${name}`);
    return result;
  }

  function apply(operation: StateTransition, input: State): State {
    return applyAssignments(input, { state: input }, operation.assignments, "Assignments");
  }

  function enabled(operation: StateTransition, state: State): Bool {
    return operation.precondition === undefined
      ? context.Bool.val(true) : predicate(operation.precondition, state);
  }

  function merge(left: State, right: State): State {
    if (model.merge === undefined) throw new UnsupportedModel("Missing reconciliation merge");
    if (recordEntries(model.merge, "Merge").length !== fields.length) {
      throw new UnsupportedModel("Merge must define every field");
    }
    return applyAssignments(new Map(), { left, right }, model.merge, "Merge");
  }

  function sameState(left: State, right: State): Bool {
    return context.And(...fields.map(([field]) => equal(left.get(field)!, right.get(field)!)));
  }

  const before = fresh("before");
  const left = fresh("left");
  const right = fresh("right");
  const { And, Not } = context;
  switch (property) {
    case "predicate-monotonicity":
      if (model.order === undefined) throw new UnsupportedModel("Missing model order");
      return [{
        name: property,
        violation: And(asBool(compile(model.order, { left, right })),
          predicate(query.predicate, left), Not(predicate(query.predicate, right))),
        states: { left, right },
      }];
    case "invariant-preservation": {
      if (model.invariant === undefined) throw new UnsupportedModel("Missing invariant");
      const operation = transition(query.operation);
      const after = apply(operation, before);
      return [{
        name: property,
        violation: And(invariant(before), enabled(operation, before), Not(invariant(after))),
        states: { before, after },
      }];
    }
    case "precondition-stability": {
      const operation = transition(query.operation);
      const concurrent = transition(query.concurrentOperation);
      const afterConcurrent = apply(concurrent, before);
      return [{
        name: property,
        violation: And(invariant(before), enabled(operation, before), enabled(concurrent, before),
          Not(enabled(operation, afterConcurrent))),
        states: { before, afterConcurrent },
      }];
    }
    case "commutativity": {
      const operation = transition(query.operation);
      const concurrent = transition(query.concurrentOperation);
      const afterOperation = apply(operation, before);
      const afterConcurrent = apply(concurrent, before);
      const operationThenConcurrent = apply(concurrent, afterOperation);
      const concurrentThenOperation = apply(operation, afterConcurrent);
      return [{
        name: property,
        violation: And(invariant(before), enabled(operation, before), enabled(concurrent, before),
          enabled(concurrent, afterOperation), enabled(operation, afterConcurrent),
          Not(sameState(operationThenConcurrent, concurrentThenOperation))),
        states: { before, afterOperation, afterConcurrent, operationThenConcurrent, concurrentThenOperation },
      }];
    }
    case "invariant-confluence": {
      if (model.invariant === undefined) throw new UnsupportedModel("Missing invariant");
      const merged = merge(left, right);
      return [{
        name: "merge of two invariant states",
        violation: And(invariant(left), invariant(right), Not(invariant(merged))),
        states: { left, right, merged },
      }];
    }
    case "guaranteed-effect-preservation": {
      const reconciliation = model.reconciliation;
      if (reconciliation?.complete !== true || !Array.isArray(reconciliation.replayOperations)) {
        throw new UnsupportedModel("Reconciliation and replay coverage must be declared complete");
      }
      const merged = merge(left, right);
      const avoidsEffect = (state: State) => Not(predicate(query.predicate, state));
      const checks = [left, right].map((source, side) => ({
        name: `merge with effect on the ${side === 0 ? "left" : "right"}`,
        violation: And(predicate(query.predicate, source), avoidsEffect(merged)),
        states: { left, right, merged },
      }));
      const rules: [string, StateTransition][] = [
        ...recordEntries(reconciliation.transitions, "Reconciliation transitions")
          .map(([name, rule]): [string, StateTransition] => [`reconciliation ${name}`, rule]),
        ...reconciliation.replayOperations
          .map((name): [string, StateTransition] => [`replay ${name}`, transition(name)]),
      ];
      return [...checks, ...rules.map(([name, rule]) => {
        const after = apply(rule, before);
        return {
          name,
          violation: And(enabled(rule, before), predicate(query.predicate, before), avoidsEffect(after)),
          states: { before, after },
        };
      })];
    }
    default:
      throw new UnsupportedModel("Unsupported verification property");
  }
}

function counterexampleState(context: Context, model: Model, state: State): CounterexampleState {
  return Object.fromEntries([...state].map(([field, term]) => {
    const evaluated = model.eval(term, true);
    if (context.isIntVal(evaluated)) return [field, evaluated.value().toString()];
    return [field, context.isTrue(evaluated)];
  }));
}

/**
 * Checks the declarative model. For invariant confluence, closure under merge
 * proves confluence when the initial state satisfies the invariant and each
 * local transition preserves it. A closure violation requires joint
 * reachability to disprove confluence.
 *
 * Commutativity compares both orders when both are admissible. Precondition
 * stability checks whether a concurrent operation can disable an order.
 * Effect preservation ranges over all states, so it composes even when a
 * reconciliation step leaves the invariant.
 */
export async function verify(query: VerificationQuery, options: VerificationOptions = {}): Promise<VerificationResult> {
  const timeoutMs = options.timeoutMs ?? 5_000;
  const { resourceLimit } = options;
  if (!Number.isInteger(timeoutMs) || timeoutMs < 0 || timeoutMs > 0x7fff_ffff) {
    return { status: "unknown", reason: "Invalid solver timeout" };
  }
  if (resourceLimit !== undefined && (!Number.isInteger(resourceLimit) || resourceLimit < 1 || resourceLimit > 0x7fff_ffff)) {
    return { status: "unknown", reason: "Invalid solver resource limit" };
  }
  if (timeoutMs === 0) return { status: "unknown", reason: "Solver time budget is zero" };

  try {
    const { Context } = await (z3 ??= init());
    const context = verificationContext ??= new Context("main");
    const checks = buildChecks(context, query);
    const solver = new context.Solver();
    try {
      solver.set("timeout", timeoutMs);
      if (resourceLimit !== undefined) solver.set("rlimit", resourceLimit);
      solver.add(context.Or(...checks.map(check => check.violation)));
      const status = await solver.check();
      if (status === "unsat") return { status: "proven" };
      if (status !== "sat") return { status: "unknown", reason: `Z3: ${solver.reasonUnknown()}` };

      const model = solver.model();
      try {
        const failing = checks.find(check => context.isTrue(model.eval(check.violation, true)));
        if (!failing) return { status: "unknown", reason: "Z3 did not identify a violated check" };
        const states = Object.fromEntries(Object.entries(failing.states).map(([name, state]) =>
          [name, counterexampleState(context, model, state)]));
        const counterexample = { check: failing.name, states };
        if (query.property === "invariant-confluence" && query.model.allInvariantPairsMayReconcile !== true) {
          return {
            status: "unknown",
            reason: "Merge violates invariant closure, but joint reachability is unspecified",
            candidateCounterexample: counterexample,
          };
        }
        return { status: "disproven", counterexample };
      } finally {
        model.release();
      }
    } finally {
      solver.release();
    }
  } catch (error) {
    const reason = error instanceof Error ? error.message : String(error);
    return { status: "unknown", reason };
  }
}
