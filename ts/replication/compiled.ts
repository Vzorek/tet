import { createHash } from 'node:crypto';
import { validateContribution } from './stable.js';
import { canonicalJson, idKey, requireCondition, validInteger,
    type Json, type Operation, type Snapshot, type StableContribution } from './types.js';

/** Embedded in emitted JavaScript for every replica in one analyzed build group. */
export interface CompiledCatalog {
    readonly version: 1;
    readonly id: string;
    readonly contributions: readonly StableContribution[];
}

export type StableReference = number | {
    readonly index: number;
    /** Dynamic causal witnesses are never elided by static verification. */
    readonly authorization: StableContribution['authorization'];
};

function normalizedContribution(value: StableContribution): StableContribution {
    const contribution = structuredClone(value);
    const requires = contribution?.authorization?.kind === 'stable' ? contribution.authorization.requires : [];
    requireCondition(Array.isArray(requires), 'Invalid compiled prerequisites');
    validateContribution(contribution, new Set(requires.map(idKey)), id => {
        requireCondition(typeof id.replica === 'string' && id.replica.length > 0 && validInteger(id.sequence, 1), 'Invalid compiled prerequisite');
    });
    return JSON.parse(canonicalJson(contribution as unknown as Json)) as StableContribution;
}

/** Content identity is versioned and independent of source paths or declaration order. */
export function createCompiledCatalog(contributions: readonly StableContribution[]): CompiledCatalog {
    const unique = new Map(contributions.map(value => {
        const normalized = normalizedContribution(value);
        return [canonicalJson(normalized as unknown as Json), normalized] as const;
    }));
    const sorted = [...unique].sort(([a], [b]) => a < b ? -1 : a > b ? 1 : 0).map(([, value]) => value);
    const body = { version: 1 as const, contributions: sorted };
    return { ...body, id: createHash('sha256').update(canonicalJson(body as unknown as Json)).digest('hex') };
}

function effectKey(contribution: StableContribution): string {
    // Unknown JSON extensions are part of operation identity too. A fallback
    // may replace only authorization, never discard or introduce other data.
    const { authorization: _authorization, ...description } = contribution;
    return canonicalJson(description as Json);
}

/** The generated catalog is a wire dictionary, never a license to skip replay or checks. */
export class CompiledCodec {
    readonly #catalog: CompiledCatalog;
    readonly #exact = new Map<string, number>();
    readonly #effects = new Map<string, number>();

    constructor(catalog: CompiledCatalog) {
        requireCondition(catalog?.version === 1 && Array.isArray(catalog.contributions), 'Unsupported compiled catalog');
        const normalized = createCompiledCatalog(catalog.contributions);
        requireCondition(normalized.id === catalog.id &&
            canonicalJson(normalized as unknown as Json) === canonicalJson(catalog as unknown as Json),
        'Compiled catalog identity mismatch');
        this.#catalog = normalized;
        normalized.contributions.forEach((value, index) => {
            this.#exact.set(canonicalJson(value as unknown as Json), index);
            this.#effects.set(effectKey(value), index);
        });
    }

    encode<Payload extends Json>(snapshot: Snapshot<Payload>): Snapshot<Payload> {
        let saved = 0;
        const operations = snapshot.operations.map(operation => {
            if (!operation.stable) return operation;
            const exact = this.#exact.get(canonicalJson(operation.stable as unknown as Json));
            const index = exact ?? this.#effects.get(effectKey(operation.stable));
            if (index === undefined) return operation;
            const stableRef: StableReference = exact !== undefined ? index : { index, authorization: operation.stable.authorization };
            const difference = JSON.stringify({ stable: operation.stable }).length - JSON.stringify({ stableRef }).length;
            if (difference <= 0) return operation;
            saved += difference;
            const { stable: _stable, ...rest } = operation;
            return { ...rest, stableRef };
        });
        // Avoid making small packets larger with the shared dictionary identity.
        const header = JSON.stringify({ compilation: this.#catalog.id }).length - 1;
        return saved > header ? { ...snapshot, compilation: this.#catalog.id, operations } : snapshot;
    }

    /** A radio record already has package/run context; it needs no digest header. */
    encodeOperation<Payload extends Json>(operation: Operation<Payload>): Operation<Payload> {
        if (!operation.stable) return operation;
        const exact = this.#exact.get(canonicalJson(operation.stable as unknown as Json));
        const index = exact ?? this.#effects.get(effectKey(operation.stable));
        if (index === undefined) return operation;
        const { stable, ...rest } = operation;
        return { ...rest, stableRef: exact !== undefined ? index : { index, authorization: stable.authorization } };
    }

    decodeOperation<Payload extends Json>(operation: Operation<Payload>): Operation<Payload> {
        if (operation.stableRef === undefined) return operation;
        requireCondition(operation.stable === undefined, 'Ambiguous compiled contribution');
        const reference = operation.stableRef;
        if (typeof reference !== 'number') {
            requireCondition(reference !== null && typeof reference === 'object' &&
                Object.keys(reference).sort().join(',') === 'authorization,index', 'Malformed compiled contribution reference');
        }
        const index = typeof reference === 'number' ? reference : reference?.index;
        requireCondition(validInteger(index) && index < this.#catalog.contributions.length, 'Invalid compiled contribution index');
        const template = this.#catalog.contributions[index];
        const stable = typeof reference === 'number' ? template : { ...template, authorization: reference.authorization };
        const { stableRef: _reference, ...rest } = operation;
        return { ...rest, stable: structuredClone(stable) } as Operation<Payload>;
    }

    decode<Payload extends Json>(snapshot: Snapshot<Payload>): Snapshot<Payload> {
        requireCondition(snapshot.compilation === this.#catalog.id, 'Compiled build group mismatch');
        const operations = snapshot.operations.map(operation => this.decodeOperation(operation));
        const { compilation: _compilation, ...rest } = snapshot;
        return { ...rest, operations };
    }
}
