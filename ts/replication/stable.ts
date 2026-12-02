import { compareId, idKey, requireCondition, validInteger, type Json, type Join, type Operation, type OperationId, type StableContribution } from './types.js';

export interface StableEntry {
    readonly id: OperationId;
    readonly target: string;
    readonly join: Join;
}

/** A permanent contribution ledger with one entry per operation identity. */
export class StableView {
    readonly #entries: readonly StableEntry[];

    constructor(entries: Iterable<StableEntry>) {
        this.#entries = Array.from(entries).sort((a, b) => compareId(a.id, b.id));
    }

    entries(): readonly StableEntry[] {
        return structuredClone(this.#entries);
    }

    has(id: OperationId): boolean {
        return this.#entries.some(entry => idKey(entry.id) === idKey(id));
    }

    flag(target: string): boolean {
        return this.#entries.some(entry => entry.target === target && entry.join.kind === 'flag');
    }

    set(target: string): ReadonlySet<string> {
        const values = new Set<string>();
        for (const entry of this.#entries) {
            if (entry.target === target && entry.join.kind === 'set') values.add(entry.join.value);
        }
        return values;
    }

    max(target: string): number | undefined {
        let value: number | undefined;
        for (const entry of this.#entries) {
            if (entry.target === target && entry.join.kind === 'max') value = Math.max(value ?? -Infinity, entry.join.value);
        }
        return value;
    }

    counter(target: string): bigint {
        let total = 0n;
        for (const entry of this.#entries) {
            if (entry.target === target && entry.join.kind === 'counter') total += BigInt(entry.join.value);
        }
        return total;
    }

    reached(target: string, threshold: Join): boolean {
        switch (threshold.kind) {
            case 'flag': return this.flag(target);
            case 'set': return this.set(target).has(threshold.value);
            case 'max': return (this.max(target) ?? -Infinity) >= threshold.value;
            case 'counter': return this.counter(target) >= BigInt(threshold.value);
        }
    }
}

function validateJoin(join: Join, minimum: number): void {
    requireCondition(!!join && typeof join === 'object', 'Invalid stable join');
    switch (join.kind) {
        case 'flag': return;
        case 'set': requireCondition(typeof join.value === 'string', 'Invalid stable set value'); return;
        case 'max': requireCondition(Number.isFinite(join.value), 'Invalid stable maximum'); return;
        case 'counter': requireCondition(validInteger(join.value, minimum), 'Invalid stable counter'); return;
        default: throw new Error('Unknown stable join');
    }
}

export function validateContribution(contribution: StableContribution, dependencies: Set<string>, validateId: (id: OperationId) => void): void {
    requireCondition(typeof contribution?.target === 'string' && contribution.target.length > 0, 'Invalid stable target');
    validateJoin(contribution.join, 1);
    const authorization = contribution.authorization;
    requireCondition(!!authorization && typeof authorization === 'object', 'Missing stable authorization');
    if (authorization.kind === 'unconditional') {
        requireCondition(Object.keys(authorization).length === 1, 'Invalid unconditional authorization');
        return;
    }
    requireCondition(authorization.kind === 'stable' && Array.isArray(authorization.requires), 'Invalid stable authorization');
    if (authorization.when !== undefined) {
        requireCondition(typeof authorization.when?.target === 'string' && authorization.when.target.length > 0, 'Invalid stable threshold target');
        validateJoin(authorization.when.threshold, 0);
    }
    requireCondition(authorization.requires.length > 0 || authorization.when !== undefined, 'Empty stable authorization');
    for (const required of authorization.requires) {
        validateId(required);
        requireCondition(dependencies.has(idKey(required)), 'Stable prerequisite must be a causal dependency');
    }
}

export function extendStableLedger<Payload extends Json>(ledger: Map<string, StableEntry>, complete: readonly Operation<Payload>[]): void {
    // A threshold can become true after the operation is received, including through a
    // concurrent contribution. Iterate to the least fixed point of the permanent joins.
    let changed = true;
    while (changed) {
        changed = false;
        const view = new StableView(ledger.values());
        for (const operation of complete) {
            const contribution = operation.stable;
            const key = idKey(operation.id);
            if (!contribution || ledger.has(key)) continue;
            const { authorization } = contribution;
            if (authorization.kind === 'stable') {
                if (!authorization.requires.every(id => ledger.has(idKey(id)))) continue;
                if (authorization.when && !view.reached(authorization.when.target, authorization.when.threshold)) continue;
            }
            ledger.set(key, { id: operation.id, target: contribution.target, join: contribution.join });
            changed = true;
        }
    }
}
