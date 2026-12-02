export type FieldSort = "int" | "bool";

/**
 * Integers are exact mathematical integers. Number literals must be safe
 * integers. Use bigint literals for larger values. The semantics of JavaScript
 * number arithmetic and the firmware's numeric limits require their own model.
 */
export type Expr =
  | { readonly kind: "int"; readonly value: number | bigint }
  | { readonly kind: "bool"; readonly value: boolean }
  | { readonly kind: "field"; readonly name: string; readonly scope?: "state" | "left" | "right" }
  | { readonly kind: "not"; readonly operand: Expr }
  | { readonly kind: "and" | "or"; readonly operands: readonly Expr[] }
  | { readonly kind: "add" | "sub" | "eq" | "lt" | "le" | "gt" | "ge"; readonly left: Expr; readonly right: Expr }
  | { readonly kind: "ite"; readonly condition: Expr; readonly then: Expr; readonly else: Expr };

export interface StateTransition {
  /** An omitted precondition is true. */
  readonly precondition?: Expr;
  /** Right-hand sides read the input state. Omitted fields keep their values. */
  readonly assignments: Readonly<Record<string, Expr>>;
}

export interface SemanticModel {
  readonly fields: Readonly<Record<string, FieldSort>>;
  readonly invariant?: Expr;
  /** For monotonicity, this predicate declares left <= right. */
  readonly order?: Expr;
  readonly transitions: Readonly<Record<string, StateTransition>>;
  /** The actual reconciliation merge. Expressions read left and right. Every field is required. */
  readonly merge?: Readonly<Record<string, Expr>>;
  /** Every invariant-satisfying pair may arise on reconciling replicas from a common ancestor. */
  readonly allInvariantPairsMayReconcile?: true;
  readonly reconciliation?: {
    /** The caller declares that these rules and merge cover the modeled reconciliation paths. */
    readonly complete: true;
    readonly transitions: Readonly<Record<string, StateTransition>>;
    readonly replayOperations: readonly string[];
  };
}

export type VerificationProperty =
  | "predicate-monotonicity"
  | "invariant-preservation"
  | "precondition-stability"
  | "commutativity"
  | "invariant-confluence"
  | "guaranteed-effect-preservation";

export interface VerificationQuery {
  readonly model: SemanticModel;
  readonly property: VerificationProperty;
  readonly predicate?: Expr;
  readonly operation?: string;
  readonly concurrentOperation?: string;
}

export interface VerificationOptions {
  /** Z3 solving time in milliseconds. Zero skips solving. */
  readonly timeoutMs?: number;
  /** Z3 resource budget. The units are solver-defined. Omit for no explicit resource limit. */
  readonly resourceLimit?: number;
}

/** Integer values are exact decimal strings. */
export type CounterexampleState = Readonly<Record<string, boolean | string>>;

export interface VerificationCounterexample {
  readonly check: string;
  readonly states: Readonly<Record<string, CounterexampleState>>;
}

export type VerificationResult =
  | { readonly status: "proven" }
  | { readonly status: "disproven"; readonly counterexample: VerificationCounterexample }
  | {
    readonly status: "unknown";
    readonly reason: string;
    readonly candidateCounterexample?: VerificationCounterexample;
  };
