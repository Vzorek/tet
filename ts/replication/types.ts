import type { StableReference } from './compiled.js';

export type Json = null | boolean | number | string | readonly Json[] | { readonly [key: string]: Json };

export interface EpochConfig {
    readonly epoch: string;
    readonly members: readonly string[];
    readonly authority: string;
    readonly stableTargets?: Readonly<Record<string, Join['kind']>>;
}

export interface OperationId {
    readonly replica: string;
    readonly sequence: number;
}

export type Join =
    | { readonly kind: 'flag' }
    | { readonly kind: 'set'; readonly value: string }
    | { readonly kind: 'max'; readonly value: number }
    | { readonly kind: 'counter'; readonly value: number };

export interface StableThreshold {
    readonly target: string;
    readonly threshold: Join;
}

export interface StableContribution {
    readonly target: string;
    readonly join: Join;
    readonly authorization:
        | { readonly kind: 'unconditional' }
        | { readonly kind: 'stable'; readonly requires: readonly OperationId[]; readonly when?: StableThreshold };
}

export interface Operation<Payload extends Json> {
    readonly id: OperationId;
    readonly timestamp: number;
    readonly dependencies: readonly OperationId[];
    readonly payload: Payload;
    readonly stable?: StableContribution;
    /** Wire-only reference emitted by a generated build's codec. */
    readonly stableRef?: StableReference;
}

export interface Watermark {
    readonly replica: string;
    readonly sequence: number;
    readonly timestamp: number;
}

export interface Snapshot<Payload extends Json> {
    readonly compilation?: string;
    readonly config: EpochConfig;
    readonly operations: readonly Operation<Payload>[];
    readonly watermarks: readonly Watermark[];
    readonly committed: readonly OperationId[];
}

export interface ExecutionContext {
    readonly operationId: OperationId;
    readonly timestamp: number;
    readonly late: boolean;
    readonly reason?: 'dependency-check' | 'late';
}

export interface Application<State, Payload extends Json> {
    readonly initial: State;
    readonly check?: (state: State, payload: Payload, context: ExecutionContext) => boolean;
    readonly apply: (state: State, payload: Payload, context: ExecutionContext) => State;
    readonly reconcile?: (state: State, payload: Payload, context: ExecutionContext) => State;
}

export interface SubmitOptions {
    readonly dependencies?: readonly OperationId[];
    readonly stable?: StableContribution;
}

export function idKey(id: OperationId): string {
    return JSON.stringify([id.replica, id.sequence]);
}

export function compareText(a: string, b: string): number {
    return a < b ? -1 : a > b ? 1 : 0;
}

export function compareId(a: OperationId, b: OperationId): number {
    return compareText(a.replica, b.replica) || a.sequence - b.sequence;
}

export function compareOperations(a: Operation<Json>, b: Operation<Json>): number {
    return a.timestamp - b.timestamp || compareId(a.id, b.id);
}

export function requireCondition(condition: boolean, message: string): asserts condition {
    if (!condition) throw new Error(message);
}

export function validInteger(value: number, minimum = 0): boolean {
    return Number.isSafeInteger(value) && value >= minimum;
}

export function canonicalJson(value: Json): string {
    if (value === null || typeof value === 'string' || typeof value === 'boolean') return JSON.stringify(value);
    if (typeof value === 'number' && Number.isFinite(value)) return JSON.stringify(value);
    if (Array.isArray(value)) {
        return `[${Array.from(value, canonicalJson).join(',')}]`;
    }
    requireCondition(typeof value === 'object' && Object.getPrototypeOf(value) === Object.prototype, 'Expected JSON data');
    const record = value as { readonly [key: string]: Json };
    return `{${Object.keys(record).sort().map(key => `${JSON.stringify(key)}:${canonicalJson(record[key])}`).join(',')}}`;
}

/** The journal definitively rejected a write before changing durable data. */
export class JournalCapacityError extends Error {
    constructor(message = 'Replica journal capacity reached') {
        super(message);
        this.name = 'JournalCapacityError';
    }
}

/**
 * Complete binary records. Return after durable publication. Throw
 * JournalCapacityError only when capacity prevented any durable write.
 * Other failures may be ambiguous and require recovery.
 */
export interface ReplicaJournal {
    append(record: Uint8Array): void;
    checkpoint(record: Uint8Array): void;
}

/** Retention is an opt-in bounded epoch. Reaching a bound backpressures admission. */
export interface RetentionOptions {
    readonly maxOperations: number;
    readonly maxWatermarks: number;
    readonly maxCheckpointBytes: number;
    readonly maxRecordBytes?: number;
    readonly journal?: ReplicaJournal;
}
