import type { Json, Operation, OperationId, StableContribution, StableThreshold } from './replication/types.js';
import type { BayouReplica } from './replication/replica.js';
import { validateContribution, type StableView } from './replication/stable.js';
import { canonicalJson, idKey } from './replication/types.js';
import type { VerificationQuery } from './verification/model.js';

const declarationBrand: unique symbol = Symbol('tet declaration');
const declarations = new WeakSet<object>();

export type Stability = 'stable' | 'unstable';
export type Combined<S extends Stability> = 'unstable' extends S ? 'unstable' : 'stable';
export type ReconciliationEffect<S extends Stability> = S extends 'stable' ? 'preserved' : 'replay';
export type Guarantee<S extends Stability> = S extends 'stable'
    ? { readonly status: 'proven'; readonly basis: 'construction' }
    : { readonly status: 'unverified' };

interface Named<S extends Stability> {
    readonly [declarationBrand]: S;
    readonly name: string;
    readonly stability: S;
    readonly dependencies: readonly Declaration[];
}

export interface Predicate<S extends Stability = Stability> extends Named<S> {
    readonly kind: 'predicate';
    readonly form: 'arbitrary' | 'threshold' | 'all' | 'any' | 'not';
    readonly threshold?: StableThreshold;
    readonly test?: (...args: any[]) => boolean;
}

export interface Effect<S extends Stability = Stability> extends Named<S> {
    readonly kind: 'effect';
    readonly transition: S extends 'stable' ? 'monotonic' : 'arbitrary';
    readonly reconciliation: ReconciliationEffect<S>;
    readonly contribution?: StableContribution;
    readonly run?: (...args: any[]) => unknown;
}

export interface DeclaredOperation<S extends Stability = Stability> extends Named<S> {
    readonly kind: 'operation';
    readonly predicate?: Predicate;
    readonly effect: Effect;
    readonly explicitDependencies: readonly Declaration[];
    readonly run?: (...args: any[]) => unknown;
    readonly requiresStable?: boolean;
    readonly verification?: VerificationQuery | readonly VerificationQuery[];
    readonly reconciliation: ReconciliationEffect<S>;
    readonly guarantee: Guarantee<S>;
}

export type Declaration = Predicate | Effect | DeclaredOperation;
export type StabilityOf<T> = T extends Named<infer S> ? S : 'unstable';

function make<T extends object>(value: T): T {
    const result = Object.freeze(value);
    declarations.add(result);
    return result;
}

function check(items: readonly Declaration[]): void {
    for (const item of items) {
        if (!declarations.has(item)) throw new Error('Expected a framework declaration');
    }
}

function freezeData<T>(data: T): T {
    const copy = structuredClone(data);
    function freeze(value: unknown): void {
        if (value && typeof value === 'object') {
            Object.values(value).forEach(freeze);
            Object.freeze(value);
        }
    }
    freeze(copy);
    return copy;
}

export function arbitraryPredicate<S>(name: string, test: (state: S) => boolean): Predicate<'unstable'> {
    return make({ [declarationBrand]: 'unstable', name, kind: 'predicate', form: 'arbitrary',
        stability: 'unstable', dependencies: [], test });
}

/** Thresholds refer only to the permanent ledger, never a tentative snapshot. */
export function thresholdPredicate(name: string, threshold: StableThreshold): Predicate<'stable'> {
    validateDescriptor({ target: threshold.target, join: { kind: 'flag' },
        authorization: { kind: 'stable', requires: [], when: threshold } });
    return make({ [declarationBrand]: 'stable', name, kind: 'predicate', form: 'threshold',
        stability: 'stable', dependencies: [], threshold: freezeData(threshold) });
}

function compose<const P extends readonly Predicate[]>(name: string, form: 'all' | 'any', predicates: P): Predicate<Combined<StabilityOf<P[number]>>> {
    check(predicates);
    const stability = predicates.some(p => p.stability === 'unstable') ? 'unstable' : 'stable';
    return make({ [declarationBrand]: stability, name, kind: 'predicate', form,
        stability, dependencies: Object.freeze([...predicates]) }) as Predicate<Combined<StabilityOf<P[number]>>>;
}

export function allPredicates<const P extends readonly Predicate[]>(name: string, ...predicates: P): Predicate<Combined<StabilityOf<P[number]>>> {
    return compose(name, 'all', predicates);
}

export function anyPredicates<const P extends readonly Predicate[]>(name: string, ...predicates: P): Predicate<Combined<StabilityOf<P[number]>>> {
    return compose(name, 'any', predicates);
}

/** Absence is retractable, even when the underlying positive threshold is stable. */
export function notPredicate(name: string, predicate: Predicate): Predicate<'unstable'> {
    check([predicate]);
    return make({ [declarationBrand]: 'unstable', name, kind: 'predicate', form: 'not',
        stability: 'unstable', dependencies: Object.freeze([predicate]) });
}

export function ledgerEffect(name: string, contribution: StableContribution): Effect<'stable'> {
    validateDescriptor(contribution);
    return make({ [declarationBrand]: 'stable', name, kind: 'effect', stability: 'stable',
        transition: 'monotonic', reconciliation: 'preserved', dependencies: [], contribution: freezeData(contribution) });
}

export function arbitraryEffect<S, R>(name: string, run: (state: S) => R): Effect<'unstable'> {
    return make({ [declarationBrand]: 'unstable', name, kind: 'effect', stability: 'unstable',
        transition: 'arbitrary', reconciliation: 'replay', dependencies: [], run });
}

export interface OperationSpec {
    readonly name: string;
    readonly dependencies?: readonly Declaration[];
    readonly predicate?: Predicate;
    readonly effect: Effect;
    readonly run?: (...args: any[]) => unknown;
    readonly requiresStable?: boolean;
    readonly verification?: VerificationQuery | readonly VerificationQuery[];
}

type DependencyStability<O> = 'dependencies' extends keyof O
    ? Exclude<O['dependencies'], undefined> extends readonly (infer D)[] ? StabilityOf<D> : never : never;
type PredicateStability<O> = 'predicate' extends keyof O ? StabilityOf<Exclude<O['predicate'], undefined>> : never;
type CallbackStability<O> = 'run' extends keyof O ? Exclude<O['run'], undefined> extends never ? never : 'unstable' : never;
export type OperationStability<O extends OperationSpec> = Combined<
    StabilityOf<O['effect']> | DependencyStability<O> | PredicateStability<O> | CallbackStability<O>>;

/** Describes effects; it never executes callbacks or upgrades them from a model proof. */
export function defineOperation<const O extends OperationSpec>(spec: O): DeclaredOperation<OperationStability<O>> {
    // Read accessors once, so the checked description is the published one.
    const description = { ...spec };
    const explicitDependencies = Object.freeze([...(description.dependencies ?? [])]);
    const dependencies: Declaration[] = [...explicitDependencies, description.effect];
    if (description.predicate) dependencies.push(description.predicate);
    check(dependencies);
    const stability = !description.run && dependencies.every(d => d.stability === 'stable') ? 'stable' : 'unstable';
    return make({ ...description, explicitDependencies, [declarationBrand]: stability, kind: 'operation', stability,
        dependencies: Object.freeze(dependencies), reconciliation: stability === 'stable' ? 'preserved' : 'replay',
        guarantee: Object.freeze(stability === 'stable' ? { status: 'proven', basis: 'construction' } : { status: 'unverified' })
    }) as unknown as DeclaredOperation<OperationStability<O>>;
}

/** A checkable capability for callers that require construction-proven declarations. */
export function requireStable(operation: DeclaredOperation<'stable'>): void {
    check([operation]);
    if (operation.stability !== 'stable') throw new Error('Operation requires reconciliation');
}

function validateDescriptor(contribution: StableContribution): void {
    const required = contribution.authorization?.kind === 'stable' ? contribution.authorization.requires : [];
    validateContribution(contribution, new Set(required.map(idKey)), id => {
        if (typeof id.replica !== 'string' || !id.replica || !Number.isSafeInteger(id.sequence) || id.sequence < 1)
            throw new Error('Invalid stable prerequisite identity');
    });
}

function established(predicate: Predicate, view: StableView, targets: Readonly<Record<string, string>>): boolean {
    switch (predicate.form) {
        case 'threshold': {
            const { target, threshold } = predicate.threshold!;
            if (!Object.hasOwn(targets, target) || targets[target] !== threshold.kind) throw new Error('Unknown or conflicting stable lattice target');
            return view.reached(target, threshold);
        }
        case 'all': return (predicate.dependencies as readonly Predicate[]).map(p => established(p, view, targets)).every(Boolean);
        case 'any': return (predicate.dependencies as readonly Predicate[]).map(p => established(p, view, targets)).some(Boolean);
        default: throw new Error('A retractable predicate cannot authorize a permanent contribution');
    }
}

/**
 * Submit a construction-proven permanent effect. Positive guards must already
 * be established locally. Their ledger identities become durable causal
 * evidence. Bind operation dependencies to their actual execution identities;
 * a declaration by itself is not evidence that an operation executed. A
 * binding witnesses the named permanent effect, not arbitrary callback success.
 * Only the declared ledger effect is guaranteed; the payload's Application
 * effects are independent, replayable gameplay state.
 */
export function submitStable<State, Payload extends Json>(
    replica: BayouReplica<State, Payload>, operation: DeclaredOperation<'stable'>,
    payload: Payload, now: number,
    bindings: ReadonlyMap<Declaration, OperationId> = new Map(),
): Operation<Payload> {
    requireStable(operation);
    const contribution = operation.effect.contribution;
    if (!contribution) throw new Error('Missing permanent contribution');
    const required = new Map<string, OperationId>();
    let hasPredicate = false;
    const view = replica.stable();
    const targets = replica.configuration().stableTargets ?? {};
    const dependencies = [...operation.explicitDependencies, ...(operation.predicate ? [operation.predicate] : [])];
    for (const dependency of dependencies) {
        if (dependency.kind === 'predicate') {
            if (!established(dependency, view, targets)) throw new Error('Stable threshold is not established locally');
            hasPredicate = true;
        } else {
            const id = bindings.get(dependency);
            if (!id) throw new Error(`Missing execution identity for ${dependency.name}`);
            const expected = dependency.kind === 'operation' ? dependency.effect.contribution : dependency.contribution;
            const actual = view.entries().find(entry => idKey(entry.id) === idKey(id));
            if (!actual || !expected || actual.target !== expected.target ||
                canonicalJson(actual.join as Json) !== canonicalJson(expected.join as Json))
                throw new Error(`Execution identity does not witness the permanent effect of ${dependency.name}`);
            required.set(idKey(id), id);
        }
    }
    // Recording all observed permanent entries is conservative and avoids
    // reifying an unsafe negative observation or a temporary threshold result.
    if (hasPredicate) for (const { id } of view.entries()) required.set(idKey(id), id);
    if (contribution.authorization.kind === 'stable') {
        for (const id of contribution.authorization.requires) required.set(idKey(id), id);
    }
    const when = contribution.authorization.kind === 'stable' ? contribution.authorization.when : undefined;
    const stable: StableContribution = { ...contribution, authorization:
        required.size || when ? { kind: 'stable', requires: [...required.values()], ...(when ? { when } : {}) }
            : { kind: 'unconditional' } };
    return replica.submit(payload, now, { stable, dependencies: [...required.values()] });
}
