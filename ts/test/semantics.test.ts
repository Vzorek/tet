import assert from 'node:assert/strict';
import { test } from 'node:test';
import { BayouReplica, watermarkThenTimeoutPolicy } from '../replication/index.js';
import {
    allPredicates, anyPredicates, arbitraryEffect, arbitraryPredicate, defineOperation, ledgerEffect,
    notPredicate, requireStable, submitStable, thresholdPredicate,
    type DeclaredOperation, type Effect, type Predicate,
} from '../semantics.js';

const threshold = thresholdPredicate('visited camp', { target: 'visits', threshold: { kind: 'counter', value: 1 } });
const owner = arbitraryPredicate('current owner', (state: { owner: string }) => state.owner === 'red');
const effect = ledgerEffect('unlock', { target: 'unlocked', join: { kind: 'flag' }, authorization: { kind: 'unconditional' } });

// Compile-time assertions: taint flows through condition, composition and dependencies.
function typeChecks(): void {
    const stable = defineOperation({ name: 'stable', predicate: threshold, effect });
    requireStable(stable);
    const conditional = defineOperation({ name: 'conditional', predicate: owner, effect });
    // @ts-expect-error a monotonic update does not erase retractable authorization
    requireStable(conditional);
    const transitive = defineOperation({ name: 'transitive', dependencies: [conditional], effect });
    // @ts-expect-error instability propagates transitively
    requireStable(transitive);
    const composed = defineOperation({ name: 'composed', predicate: allPredicates('both', threshold, owner), effect });
    // @ts-expect-error conjunction does not remove unstable effects
    requireStable(composed);
    const disjunction = defineOperation({ name: 'either', predicate: anyPredicates('either', threshold, owner), effect });
    // @ts-expect-error disjunction preserves possible instability
    requireStable(disjunction);
    const negative = defineOperation({ name: 'negative', predicate: notPredicate('absent', threshold), effect });
    // @ts-expect-error absence is not a monotone observation
    requireStable(negative);
    const callback = defineOperation({ name: 'callback', effect, run: () => 1 });
    // @ts-expect-error arbitrary code cannot acquire a proof from a monotonic annotation
    requireStable(callback);
    const spec: { name: string; effect: Effect<'stable'>; predicate?: Predicate } = { name: 'optional', effect, predicate: owner };
    // @ts-expect-error an optional retractable predicate remains potentially unstable
    requireStable(defineOperation(spec));
}
void typeChecks;

test('permanent submission captures stable guard and execution identities across partitions', () => {
    const config = { epoch: 'typed', members: ['a', 'b'], authority: 'a', stableTargets: { visits: 'counter', unlocked: 'flag', factory: 'flag' } } as const;
    const app = { initial: { rejected: 0 }, check: () => false, apply: (s: { rejected: number }, _p: string) => s,
        reconcile: (s: { rejected: number }) => ({ rejected: s.rejected + 1 }) };
    const a = new BayouReplica(config, 'a', app, watermarkThenTimeoutPolicy(10));
    const b = new BayouReplica(config, 'b', app);
    const unlock = defineOperation({ name: 'unlock', predicate: allPredicates('positive', threshold), effect });
    assert.throws(() => submitStable(a, unlock, 'unlock', 0), /not established/);
    const visit = a.submit('visit', 0, { stable: { target: 'visits', join: { kind: 'counter', value: 1 }, authorization: { kind: 'unconditional' } } });
    const unlocked = submitStable(a, unlock, 'unlock', 1);
    assert.ok(unlocked.dependencies.some(id => id.sequence === visit.id.sequence));
    const factory = defineOperation({ name: 'factory', dependencies: [unlock], effect: ledgerEffect('factory', {
        target: 'factory', join: { kind: 'flag' }, authorization: { kind: 'unconditional' },
    }) });
    assert.throws(() => submitStable(a, factory, 'factory', 2), /Missing execution/);
    assert.throws(() => submitStable(a, factory, 'factory', 2, new Map([[unlock, visit.id]])), /does not witness/);
    submitStable(a, factory, 'factory', 2, new Map([[unlock, unlocked.id]]));
    assert.equal(a.stable().flag('factory'), true);
    assert.equal(a.snapshot().committed.length, 0);
    b.receive(a.snapshot(), 3);
    a.commit(12);
    b.receive(a.snapshot(), 13);
    assert.equal(b.stable().flag('factory'), true);
    assert.equal(b.stable().counter('visits'), 1n);
    assert.deepEqual(a.view(), b.view());
});

test('retractable operations and fabricated declarations cannot publish through stable submission', () => {
    const replica = new BayouReplica({ epoch: 'taint', members: ['a'], authority: 'a', stableTargets: { unlocked: 'flag' } }, 'a',
        { initial: 0, apply: (s: number, _p: string) => s });
    const conditional = defineOperation({ name: 'capture', predicate: owner, effect });
    assert.equal(conditional.guarantee.status, 'unverified');
    assert.throws(() => submitStable(replica, conditional as unknown as DeclaredOperation<'stable'>, 'capture', 0), /requires reconciliation/);
    const forged = { ...defineOperation({ name: 'forged', effect }) };
    assert.throws(() => requireStable(forged), /framework declaration/);
    assert.equal(replica.stable().flag('unlocked'), false);
    const arbitrary = defineOperation({ name: 'ordinary', effect: arbitraryEffect('update', (s: number) => s + 1) });
    assert.equal(arbitrary.reconciliation, 'replay');
});

test('declarations retain immutable positive threshold and effect descriptions', () => {
    const input = { target: 'visits', threshold: { kind: 'counter' as const, value: 1 } };
    const declared = thresholdPredicate('threshold', input);
    input.threshold.value = 100;
    assert.deepEqual(declared.threshold, { target: 'visits', threshold: { kind: 'counter', value: 1 } });
    assert.throws(() => thresholdPredicate('invalid', { target: 'visits', threshold: { kind: 'counter', value: -1 } }));
});

test('submission validates threshold targets and explicit effect dependencies', () => {
    const replica = new BayouReplica({ epoch: 'zero', members: ['a'], authority: 'a', stableTargets: { unlocked: 'flag' } }, 'a',
        { initial: 0, apply: (s: number, _p: string) => s });
    const wrongTarget = defineOperation({ name: 'wrong', effect, predicate: thresholdPredicate('unknown zero', {
        target: 'nonexistent', threshold: { kind: 'counter', value: 0 },
    }) });
    assert.throws(() => submitStable(replica, wrongTarget, 'wrong', 0), /Unknown or conflicting/);
    const duplicateEffect = defineOperation({ name: 'needs prior', effect, dependencies: [effect] });
    assert.throws(() => submitStable(replica, duplicateEffect, 'needs prior', 0), /Missing execution/);
    const unconditional = defineOperation({ name: 'first', effect });
    const first = submitStable(replica, unconditional, 'first', 0);
    submitStable(replica, duplicateEffect, 'needs prior', 1, new Map([[effect, first.id]]));
    assert.equal(replica.stable().entries().length, 2);
});

test('accessor-backed declarations are read once before classification', () => {
    let reads = 0;
    const unstable = arbitraryEffect('arbitrary', (s: number) => s + 1);
    const operation = defineOperation({ name: 'accessor', get effect() { return ++reads === 1 ? effect : unstable; } });
    assert.equal(reads, 1);
    assert.equal(operation.effect, effect);
    assert.equal(operation.stability, 'stable');
});
