import ts from "typescript";

export type FieldScope = "local" | "neighborhood" | "global" | "environment";
export type Initializer =
  | { kind: "literal"; value: number }
  | { kind: "bundle"; key: number }
  | { kind: "random"; min: number; max: number };
export type FieldMetadata = {
  scope?: FieldScope;
  section?: "info" | "state";
  initializer?: Initializer;
  ownerClass?: number;
  fieldCode?: number;
};
export type Field = FieldMetadata & {
  name: string;
  value: number;
  min?: number;
  max?: number;
  codecKind?: "number" | "flag" | "counter";
};
export type Target = FieldMetadata & { name: string; kind: "flag" | "counter" };
export type Predicate = {
  name: string; source: "field" | "target"; code: number; value: number; valueField?: number;
  capture?: number;
  element?: number;
};
export type Capture = {
  name: string; code: number; min: number; max: number; count: number;
  payloadWord?: number;
};
export type Action = {
  code: number;
  kind: "add" | "subtract" | "subtractClamped" | "set";
  value: number;
  capture?: number;
  element?: number;
  valueField?: number;
};
export type Contribution = { code: number; value: number };
export type Operation = {
  name: string;
  predicate: number;
  /** Optional conjunction; predicate retains the first index for old single guards. */
  predicates?: number[];
  sourceNode?: ts.Node;
  apply: Action[];
  reconcile: Action[];
  contribution?: Contribution;
  captures?: Capture[];
  rejectOnSubmit?: boolean;
};
export interface NativeGame {
  requiredRoot?: "mini" | "full";
  classInfo?: { name: string; code: number; singleton: boolean };
  legacyObject?: true;
  bundleKeys?: string[];
  fields: Field[];
  targets: Target[];
  predicates: Predicate[];
  operations: Operation[];
}
export class InvalidDefinition extends Error {
  constructor(readonly node: ts.Node, message: string) { super(message); }
}

/** Normalize legacy single guards and scoped conjunctions. Indices are one-based. */
export function operationPredicates(game: NativeGame, operation: Operation): Predicate[] {
  return (operation.predicates ?? (operation.predicate ? [operation.predicate] : []))
    .map(index => game.predicates[index - 1]);
}
