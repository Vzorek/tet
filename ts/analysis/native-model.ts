import ts from "typescript";

export type FieldScope = "local" | "neighborhood" | "global" | "environment";
export type Initializer =
  | { kind: "literal"; value: number }
  /** `key` is the stable setup key; `index` is the reference backend's sorted position. */
  | { kind: "bundle"; key: number; name: string; index: number }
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
/**
 * `field`: scalar field `code` is at least the operand. `target`: a ledger threshold (legacy).
 * `time`: the event's recorded game time is at least `value` ms; `code` is 0.
 * `due`: scalar field `code` holds a pending due time (nonzero) and the recorded game time is at least it.
 */
export type Predicate = {
  name: string; source: "field" | "target" | "time" | "due"; code: number; value: number; valueField?: number;
  capture?: number;
  element?: number;
};
export type Capture = {
  name: string; code: number; min: number; max: number; count: number;
  payloadWord?: number;
};
/** `schedule`: field `code` becomes the event's recorded game time plus `value` ms; fails past u32. */
export type Action = {
  code: number;
  kind: "add" | "subtract" | "subtractClamped" | "set" | "schedule";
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
  /** The event records its board's game time in the payload word after its recorded inputs. */
  timed?: boolean;
  /** A scheduled event: the scalar field holding its pending due game time; its apply starts by clearing it. */
  due?: number;
};
/** A setup row key, shared by every field initialized from it. */
export type SetupKey = {
  key: number;
  name: string;
  kind: "number" | "flag";
  min: number;
  max: number;
  labels: { label: string; value: number }[];
};
/** Environment start value, resolved once by the root when it creates a session. */
export type EnvironmentInitializer =
  | { code: number; kind: "literal"; value: number }
  | { code: number; kind: "random"; min: number; max: number }
  | { code: number; kind: "bundle"; key: number };
/** One adapter entry file for a (class, hardware) pair. */
export type AdapterDeclaration = { className: string; hardware: string; path: string; node?: ts.Node };
/** Package-wide metadata, shared by every class of one build. */
export interface PackageMetadata {
  keys: SetupKey[];
  environment: EnvironmentInitializer[];
  adapters: AdapterDeclaration[];
  /** Declared with definePackage; the build options may also set them. */
  allowPause?: boolean;
  pausedEvents?: "discard";
}
/** A class that cards carry, run by readers of its host classes during a tap. */
export interface ProxiedClass {
  /** Indexes of the classes whose readers may run it, in build (name) order. */
  hosts: number[];
  /** Events kept only in the card's state slots, not in its event ring. */
  stateOnly: string[];
  node: ts.Node;
}
export interface NativeGame {
  requiredRoot?: "mini" | "full";
  proxied?: ProxiedClass;
  classInfo?: { name: string; code: number; singleton: boolean };
  legacyObject?: true;
  /** Sorted setup key names; positions are the native reference backend's keys. */
  bundleKeys?: string[];
  /** Stable setup keys this class's setup row must contain, ascending. */
  requiredKeys?: number[];
  package?: PackageMetadata;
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
