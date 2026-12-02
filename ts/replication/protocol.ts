import type { EpochConfig, Json, Operation, OperationId, Watermark } from './types.js';

/** Receipt progress is not a completeness watermark or an authorization proof. */
export interface Progress {
    readonly received: readonly number[];
    readonly committed: number;
    readonly sealed: readonly number[];
}

export type Packet =
    | { readonly kind: 'progress'; readonly progress: Progress }
    | { readonly kind: 'operation'; readonly operation: Operation<Json> }
    | { readonly kind: 'commit'; readonly start: number; readonly ids: readonly OperationId[] }
    | { readonly kind: 'seal'; readonly watermark: Watermark };

/** Read one record at a time; a device adapter should read its history from flash. */
export interface DeltaStore {
    configuration(): EpochConfig;
    /** Enforce the packet limit before acknowledging or storing a local write. */
    configurePacketBudget(maxPacketBytes: number): void;
    progress(): Progress;
    readOperation(id: OperationId): Operation<Json> | undefined;
    readCommittedId(index: number): OperationId | undefined;
    readSeal(replica: string): Watermark | undefined;
    applyPacket(packet: Packet, now: number): void;
}
