import { requireCondition, validInteger, type OperationId, type Watermark } from './types.js';

export interface CommitCandidate {
    readonly id: OperationId;
    readonly timestamp: number;
    readonly firstReceivedAt: number;
}

export interface CommitContext {
    readonly now: number;
    readonly members: readonly string[];
    readonly completeWatermarks: readonly Watermark[];
    readonly candidates: readonly CommitCandidate[];
}

/** Select from the authority's causally complete candidates. The engine validates the selection. */
export type CommitPolicy = (context: CommitContext) => readonly OperationId[];

export const watermarkPolicy: CommitPolicy = ({ members, completeWatermarks, candidates }) => {
    if (completeWatermarks.length !== members.length) return [];
    const cutoff = Math.min(...completeWatermarks.map(watermark => watermark.timestamp));
    return candidates.filter(candidate => candidate.timestamp <= cutoff).map(candidate => candidate.id);
};

export function timeoutPolicy(timeout: number): CommitPolicy {
    requireCondition(validInteger(timeout), 'Invalid commit timeout');
    return ({ now, candidates }) => candidates
        .filter(candidate => now - candidate.firstReceivedAt >= timeout)
        .map(candidate => candidate.id);
}

export function watermarkThenTimeoutPolicy(timeout: number): CommitPolicy {
    const fallback = timeoutPolicy(timeout);
    return context => [...watermarkPolicy(context), ...fallback(context)];
}
