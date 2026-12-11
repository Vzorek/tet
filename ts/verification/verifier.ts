import { init, Z3_error_code, Z3_lbool, type Z3_ast, type Z3_context } from "z3-solver";
import type {
  CounterexampleState, Expr, StateTransition, VerificationOptions, VerificationQuery, VerificationResult,
} from "./model.js";

type Sort = "int" | "bool";
type Term = { readonly sort: Sort; readonly ast: Z3_ast };
type State = Map<string, Term>;
type Scope = Partial<Record<"state" | "left" | "right", State>>;

interface Check {
  name: string;
  violation: Term;
  states: Record<string, State>;
}

class UnsupportedModel extends Error {}

/** How much Z3 may do for one query, in its own units (`rlimit`), unless the caller says. Some seconds. */
const defaultResourceLimit = 20_000_000;
/** The build is stopped if one query takes longer, as its result would depend on how busy the computer is. */
const safetyMs = 120_000;

/** The queries before: Z3 works on one at a time. */
let queue: Promise<unknown> = Promise.resolve();

/** Z3 reached the safety time before its resource limit. */
export class VerificationTimeout extends Error {
  constructor() {
    super(`The solver worked on one proof for ${safetyMs / 1000} s without reaching its limit. Is the computer too busy? Build again.`);
  }
}

let z3: ReturnType<typeof init> | undefined;

/** Initialize explicitly so browser builds fail if the actual solver cannot load. */
export async function initializeVerification(overrides?: Parameters<typeof init>[0]): Promise<void> {
  try {
    await (z3 ??= init(overrides));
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

type Z3 = Awaited<ReturnType<typeof init>>["Z3"];

function buildChecks(Z3: Z3, context: Z3_context, query: VerificationQuery): readonly Check[] {
  const sortOf = (sort: Sort) => sort === "int" ? Z3.mk_int_sort(context) : Z3.mk_bool_sort(context);
  const bool = (ast: Z3_ast): Term => ({ sort: "bool", ast });
  const literal = (value: boolean): Term => bool(value ? Z3.mk_true(context) : Z3.mk_false(context));
  const And = (...terms: readonly Term[]): Term => bool(Z3.mk_and(context, terms.map(term => term.ast)));
  const Or = (...terms: readonly Term[]): Term => bool(Z3.mk_or(context, terms.map(term => term.ast)));
  const Not = (term: Term): Term => bool(Z3.mk_not(context, term.ast));
  const { model, property } = query;
  const fields = recordEntries(model.fields, "Fields");
  const sorts = new Map(fields);
  if (fields.some(([, sort]) => sort !== "int" && sort !== "bool")) {
    throw new UnsupportedModel("Only int and bool fields are supported");
  }

  function fresh(prefix: string): State {
    return new Map(fields.map(([field, sort], index) => {
      const symbol = Z3.mk_string_symbol(context, `${prefix}_${index}`);
      return [field, { sort, ast: Z3.mk_const(context, symbol, sortOf(sort)) }];
    }));
  }

  function asBool(term: Term): Term {
    if (term.sort !== "bool") throw new UnsupportedModel("Expected a bool expression");
    return term;
  }

  function asInt(term: Term): Term {
    if (term.sort !== "int") throw new UnsupportedModel("Expected an int expression");
    return term;
  }

  function equal(left: Term, right: Term): Term {
    if (left.sort !== right.sort) throw new UnsupportedModel("Expected matching expression sorts");
    return bool(Z3.mk_eq(context, left.ast, right.ast));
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
        return { sort: "int", ast: Z3.mk_numeral(context, String(expression.value), sortOf("int")) };
      case "bool":
        if (typeof expression.value !== "boolean") throw new UnsupportedModel("Expected a boolean literal");
        return literal(expression.value);
      case "field": {
        const name = expression.scope === undefined ? "state" : expression.scope;
        const field = Object.hasOwn(scope, name) ? scope[name]?.get(expression.name) : undefined;
        if (field === undefined) throw new UnsupportedModel(`Unknown field ${name}.${expression.name}`);
        return field;
      }
      case "not":
        return Not(asBool(compile(expression.operand, scope)));
      case "and":
      case "or": {
        if (!Array.isArray(expression.operands)) throw new UnsupportedModel("Expected an operand array");
        const operands = expression.operands.map(operand => asBool(compile(operand, scope)));
        return expression.kind === "and" ? And(...operands) : Or(...operands);
      }
      case "eq":
        return equal(compile(expression.left, scope), compile(expression.right, scope));
      case "ite": {
        const condition = asBool(compile(expression.condition, scope));
        const then = compile(expression.then, scope);
        const otherwise = compile(expression.else, scope);
        if (then.sort !== otherwise.sort) throw new UnsupportedModel("Expected matching expression sorts");
        return { sort: then.sort, ast: Z3.mk_ite(context, condition.ast, then.ast, otherwise.ast) };
      }
      case "add":
      case "sub":
      case "lt":
      case "le":
      case "gt":
      case "ge": {
        const left = asInt(compile(expression.left, scope));
        const right = asInt(compile(expression.right, scope));
        switch (expression.kind) {
          case "add": return { sort: "int", ast: Z3.mk_add(context, [left.ast, right.ast]) };
          case "sub": return { sort: "int", ast: Z3.mk_sub(context, [left.ast, right.ast]) };
          case "lt": return bool(Z3.mk_lt(context, left.ast, right.ast));
          case "le": return bool(Z3.mk_le(context, left.ast, right.ast));
          case "gt": return bool(Z3.mk_gt(context, left.ast, right.ast));
          case "ge": return bool(Z3.mk_ge(context, left.ast, right.ast));
        }
      }
      default:
        throw new UnsupportedModel("Unsupported expression kind");
    }
  }

  function predicate(expression: Expr | undefined, state: State): Term {
    return asBool(compile(expression, { state }));
  }

  function invariant(state: State): Term {
    return model.invariant === undefined ? literal(true) : predicate(model.invariant, state);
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

  function enabled(operation: StateTransition, state: State): Term {
    return operation.precondition === undefined
      ? literal(true) : predicate(operation.precondition, state);
  }

  function merge(left: State, right: State): State {
    if (model.merge === undefined) throw new UnsupportedModel("Missing reconciliation merge");
    if (recordEntries(model.merge, "Merge").length !== fields.length) {
      throw new UnsupportedModel("Merge must define every field");
    }
    return applyAssignments(new Map(), { left, right }, model.merge, "Merge");
  }

  function sameState(left: State, right: State): Term {
    return And(...fields.map(([field]) => equal(left.get(field)!, right.get(field)!)));
  }

  const before = fresh("before");
  const left = fresh("left");
  const right = fresh("right");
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

/** Z3's answer: the values of terms, or why it does not know. */
type Answer = { status: "unsat" } | { status: "sat"; valueOf: (term: Term) => string | boolean } | { status: "unknown"; reason: string };

/**
 * Runs `use` on whether a check of `query` can be violated, from a Z3 context of its own: what was solved before, and when the garbage
 * collector runs, would otherwise change how much of the limit a proof takes. (The bindings' high-level contexts are freed
 * by the collector only, which exhausts the WASM heap during large builds.)
 */
async function solve<T>(query: VerificationQuery, resourceLimit: number, use: (answer: Answer, checks: readonly Check[]) => T): Promise<T> {
  const { Z3 } = await (z3 ??= init());
  const config = Z3.mk_config();
  const context = Z3.mk_context(config);
  Z3.del_config(config);
  try {
    const checks = buildChecks(Z3, context, query);
    const solver = Z3.mk_solver(context);
    Z3.solver_inc_ref(context, solver);
    const params = Z3.mk_params(context);
    Z3.params_inc_ref(context, params);
    Z3.params_set_uint(context, params, Z3.mk_string_symbol(context, "rlimit"), resourceLimit);
    Z3.params_set_uint(context, params, Z3.mk_string_symbol(context, "timeout"), safetyMs);
    Z3.solver_set_params(context, solver, params);
    Z3.solver_assert(context, solver, Z3.mk_or(context, checks.map(check => check.violation.ast)));
    const error = Z3.get_error_code(context);
    if (error !== Z3_error_code.Z3_OK) throw new Error(`Z3: ${Z3.get_error_msg(context, error)}`);

    const started = performance.now();
    const result = await Z3.solver_check(context, solver);
    if (result === Z3_lbool.Z3_L_FALSE) return use({ status: "unsat" }, checks);
    if (result === Z3_lbool.Z3_L_UNDEF) {
      const reason = Z3.solver_get_reason_unknown(context, solver);
      if (performance.now() - started >= safetyMs - 1000) throw new VerificationTimeout();
      return use({ status: "unknown", reason: `Z3: ${reason}` }, checks);
    }

    const model = Z3.solver_get_model(context, solver);
    Z3.model_inc_ref(context, model);
    return use({ status: "sat", valueOf: term => {
      const value = Z3.model_eval(context, model, term.ast, true);
      if (value === null) throw new Error("Z3 gives no value of a term");
      return term.sort === "int" ? Z3.get_numeral_string(context, value) : Z3.get_bool_value(context, value) === Z3_lbool.Z3_L_TRUE;
    } }, checks);
  } finally {
    Z3.del_context(context);
  }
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
  const resourceLimit = options.resourceLimit ?? defaultResourceLimit;
  if (!Number.isInteger(resourceLimit) || resourceLimit < 0 || resourceLimit > 0x7fff_ffff) {
    return { status: "unknown", reason: "Invalid solver resource limit" };
  }
  if (resourceLimit === 0) return { status: "unknown", reason: "Solver resource limit is zero" };

  try {
    const turn = queue.then(() => solve<VerificationResult>(query, resourceLimit, (answer, checks) => {
      if (answer.status === "unsat") return { status: "proven" };
      if (answer.status === "unknown") return answer;

      const failing = checks.find(check => answer.valueOf(check.violation));
      if (!failing) return { status: "unknown", reason: "Z3 did not identify a violated check" };
      const states = Object.fromEntries(Object.entries(failing.states).map(([name, state]): [string, CounterexampleState] =>
        [name, Object.fromEntries([...state].map(([field, term]) => [field, answer.valueOf(term)]))]));
      const counterexample = { check: failing.name, states };
      if (query.property === "invariant-confluence" && query.model.allInvariantPairsMayReconcile !== true) {
        return {
          status: "unknown",
          reason: "Merge violates invariant closure, but joint reachability is unspecified",
          candidateCounterexample: counterexample,
        };
      }
      return { status: "disproven", counterexample };
    }));
    queue = turn.catch(() => undefined);
    return await turn;
  } catch (error) {
    if (error instanceof VerificationTimeout) throw error;
    const reason = error instanceof Error ? error.message : String(error);
    return { status: "unknown", reason };
  }
}
