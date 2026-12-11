import assert from "node:assert/strict";
import { test } from "node:test";
import {
  verify, type Expr, type SemanticModel, type VerificationQuery, type VerificationResult,
} from "../verification/index.js";

const int = (value: number | bigint): Expr => ({ kind: "int", value });
const bool = (value: boolean): Expr => ({ kind: "bool", value });
const field = (name: string, scope?: "left" | "right"): Expr => ({ kind: "field", name, scope });
const binary = (kind: "le" | "eq" | "add" | "sub", left: Expr, right: Expr): Expr => ({ kind, left, right });

const n = field("n");
const left = field("n", "left");
const right = field("n", "right");
const atLeast = (value: number): Expr => binary("le", int(value), n);
const increment = { assignments: { n: binary("add", n, int(1)) } };
const reset = { assignments: { n: int(0) } };
const decrement = { precondition: atLeast(1), assignments: { n: binary("sub", n, int(1)) } };

const model: SemanticModel = {
  fields: { n: "int" },
  invariant: atLeast(0),
  order: binary("le", left, right),
  transitions: { increment, reset, decrement, unsafeDecrement: { assignments: decrement.assignments } },
  merge: { n: { kind: "ite", condition: binary("le", left, right), then: right, else: left } },
  reconciliation: { complete: true, transitions: {}, replayOperations: [] },
};

async function check(query: Omit<VerificationQuery, "model">, override: Partial<SemanticModel> = {}) {
  return verify({ model: { ...model, ...override }, ...query });
}

function witness(result: VerificationResult) {
  assert.equal(result.status, "disproven");
  return result.counterexample;
}

test("predicate monotonicity uses the declared order", async () => {
  const property = "predicate-monotonicity";
  assert.equal((await check({ property, predicate: atLeast(1) })).status, "proven");
  const { states } = witness(await check({ property, predicate: binary("eq", n, int(0)) }));
  assert.equal(states.left.n, "0");
  assert.ok(BigInt(states.right.n as string) > 0n);
  assert.equal((await check({ property, predicate: atLeast(1) }, { order: undefined })).status, "unknown");
});

test("invariant preservation quantifies over enabled states", async () => {
  const property = "invariant-preservation";
  assert.equal((await check({ property, operation: "decrement" })).status, "proven");
  const { states } = witness(await check({ property, operation: "unsafeDecrement" }));
  assert.deepEqual(states, { before: { n: "0" }, after: { n: "-1" } });
});

test("precondition stability checks what the concurrent operation does", async () => {
  const property = "precondition-stability";
  assert.equal((await check({ property, operation: "decrement", concurrentOperation: "increment" })).status, "proven");
  const { states } = witness(await check({ property, operation: "decrement", concurrentOperation: "reset" }));
  assert.ok(BigInt(states.before.n as string) >= 1n);
  assert.equal(states.afterConcurrent.n, "0");
});

test("commutativity compares the states produced by two admissible orders", async () => {
  const property = "commutativity";
  assert.equal((await check({ property, operation: "decrement", concurrentOperation: "increment" })).status, "proven");
  const { states } = witness(await check({ property, operation: "increment", concurrentOperation: "reset" }));
  assert.equal(states.operationThenConcurrent.n, "0");
  assert.equal(states.concurrentThenOperation.n, "1");
});

test("invariant confluence uses the modeled merge", async () => {
  const property = "invariant-confluence";
  assert.equal((await check({ property })).status, "proven");
  const merge = { n: binary("sub", left, right) };
  const withoutReachability = await check({ property }, { merge });
  assert.equal(withoutReachability.status, "unknown");
  assert.ok(withoutReachability.candidateCounterexample);
  const { states } = witness(await check({ property }, { merge, allInvariantPairsMayReconcile: true }));
  assert.ok(BigInt(states.left.n as string) >= 0n);
  assert.ok(BigInt(states.right.n as string) >= 0n);
  assert.ok(BigInt(states.merged.n as string) < 0n);
  assert.equal((await check({ property }, { merge: {} })).status, "unknown");
});

test("guaranteed effect preservation checks both merge roles and the declared reconciliation and replay rules", async () => {
  const property = "guaranteed-effect-preservation";
  const query = { property, predicate: atLeast(1) } as const;
  const merge = { n: left };
  assert.equal((await check(query)).status, "proven");
  assert.equal((await check({ property: "invariant-confluence" }, { merge })).status, "proven");
  assert.equal(witness(await check(query, { merge })).check, "merge with effect on the right");
  assert.equal(witness(await check(query, {
    reconciliation: { complete: true, transitions: { rollback: reset }, replayOperations: [] },
  })).check, "reconciliation rollback");
  assert.equal(witness(await check(query, {
    reconciliation: { complete: true, transitions: {}, replayOperations: ["reset"] },
  })).check, "replay reset");
  assert.equal((await check(query, { reconciliation: undefined })).status, "unknown");
});

test("exact arithmetic, boolean terms, and assignment to multiple fields", async () => {
  const flag = field("flag");
  const property = "invariant-preservation";
  const start = BigInt(Number.MAX_SAFE_INTEGER) + 10n;
  const arithmeticModel: SemanticModel = {
    fields: { n: "int", flag: "bool" },
    invariant: { kind: "or", operands: [
      { kind: "and", operands: [flag, binary("eq", n, int(start))] },
      { kind: "and", operands: [{ kind: "not", operand: flag }, binary("eq", n, int(start + 1n))] },
    ] },
    transitions: {
      flip: {
        assignments: {
          flag: { kind: "not", operand: flag },
          n: {
            kind: "ite", condition: flag,
            then: binary("add", n, int(1)), else: binary("sub", n, int(1)),
          },
        },
      },
      reset: { assignments: { flag: bool(false) } },
    },
  };
  assert.equal((await verify({ model: arithmeticModel, property, operation: "flip" })).status, "proven");
  const { states } = witness(await verify({ model: arithmeticModel, property, operation: "reset" }));
  assert.deepEqual(states.before, { n: start.toString(), flag: true });
  assert.deepEqual(states.after, { n: start.toString(), flag: false });
});

test("unsupported, missing, ill-sorted, and limited models remain unknown", async () => {
  const property = "invariant-preservation";
  assert.equal((await check({ property, operation: "absent" })).status, "unknown");
  assert.equal((await check({ property, operation: "increment" }, { invariant: undefined })).status, "unknown");
  assert.equal((await check({ property, operation: "bad" }, {
    transitions: { bad: { assignments: { n: bool(false) } } },
  })).status, "unknown");
  assert.equal((await check({ property, operation: "bad" }, {
    transitions: { bad: { assignments: { n: { kind: "unsupported" } as unknown as Expr } } },
  })).status, "unknown");
  assert.equal((await verify({ model, property, operation: "increment" }, { resourceLimit: 0 })).status, "unknown");
});

test("effect preservation covers states reached after a rule leaves the invariant", async () => {
  const phase = field("phase");
  const zero = binary("eq", phase, int(0));
  const one = binary("eq", phase, int(1));
  const query: VerificationQuery = {
    property: "guaranteed-effect-preservation",
    predicate: atLeast(1),
    model: {
      ...model,
      fields: { n: "int", phase: "int" },
      invariant: { kind: "and", operands: [model.invariant!, zero] },
      merge: { ...model.merge, phase: field("phase", "left") },
      reconciliation: {
        complete: true,
        replayOperations: [],
        transitions: {
          leaveInvariant: { precondition: zero, assignments: { phase: int(1) } },
          retractEffect: { precondition: one, assignments: { n: int(0) } },
        },
      },
    },
  };
  const counterexample = witness(await verify(query));
  assert.equal(counterexample.check, "reconciliation retractEffect");
  assert.equal(counterexample.states.before.phase, "1");
  assert.equal(counterexample.states.after.n, "0");
});

test("Z3 reports unknown when a nonzero solver budget is exhausted", async () => {
  const result = await verify({ model, property: "invariant-preservation", operation: "increment" }, {
    resourceLimit: 1,
  });
  assert.equal(result.status, "unknown");
  assert.match(result.reason, /^Z3:/);
});

test("a proof takes as much of its limit whatever was solved before", async () => {
  const query: VerificationQuery = { model, property: "commutativity", operation: "decrement", concurrentOperation: "reset" };
  const limits = [1, 10, 20, 40, 60, 80, 100, 150, 200, 300, 400, 600, 800, 1_000, 10_000];
  const results = async (between: () => Promise<unknown>) => {
    const out: string[] = [];
    for (const resourceLimit of limits) {
      out.push((await verify(query, { resourceLimit })).status);
      await between();
    }
    return out;
  };
  const alone = await results(async () => undefined);
  assert.ok(alone.includes("unknown") && alone.at(-1) !== "unknown");
  assert.deepEqual(await results(() => verify({ model, property: "invariant-preservation", operation: "increment" })), alone);
});

test("queries made at once each get their result", async () => {
  const query: VerificationQuery = { model, property: "commutativity", operation: "decrement", concurrentOperation: "reset" };
  const alone = await verify(query);
  assert.deepEqual(await Promise.all([verify(query), verify(query), verify(query)]), [alone, alone, alone]);
});
