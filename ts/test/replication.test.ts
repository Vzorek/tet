import assert from 'node:assert/strict';
import test from 'node:test';
import {
    BayouReplica, timeoutPolicy, watermarkThenTimeoutPolicy,
    type Application, type EpochConfig, type Join, type Operation, type OperationId, type StableContribution,
} from '../replication/index.js';

const config = {
    epoch: 'one', members: ['a', 'b', 'c'], authority: 'a',
    stableTargets: { signal: 'flag', count: 'counter', found: 'set', level: 'max' },
} as const satisfies EpochConfig;

const append: Application<string, string> = { initial: '', apply: (state, payload) => state + payload };
const id = (replica: string, sequence: number) => ({ replica, sequence });

function unconditional(target: string, join: Join): StableContribution {
    return { target, join, authorization: { kind: 'unconditional' } };
}

test('partitioned updates converge across delivery permutations, duplicates and gaps', () => {
    const a = new BayouReplica(config, 'a', append);
    const b = new BayouReplica(config, 'b', append);
    const a1 = a.submit('A', 0);
    const a2 = a.submit('a', 1);
    const b1 = b.submit('B', 0);
    const b2 = b.submit('b', 1);
    const permutations = [
        [a1, a2, b1, b2], [b2, a2, a1, b1], [b1, a1, b2, a2], [a2, b1, b2, a1],
    ];
    for (const permutation of permutations) {
        const c = new BayouReplica(config, 'c', append);
        for (const [index, operation] of permutation.entries()) {
            c.receive({ config, operations: [operation, operation], watermarks: [], committed: [] }, index);
        }
        assert.equal(c.view(), 'ABab');
        assert.deepEqual(c.snapshot().operations, [a1, b1, a2, b2]);
    }
    const c = new BayouReplica(config, 'c', append);
    c.receive({ config, operations: [a2], watermarks: [], committed: [] }, 0);
    assert.equal(c.view(), '');
    c.receive({ config, operations: [a1], watermarks: [], committed: [] }, 1);
    assert.equal(c.view(), 'Aa');
    const learned = c.submit('C', 2);
    assert.deepEqual(learned.dependencies, [a2.id]);
    assert.ok(learned.timestamp > a2.timestamp);
});

test('watermark commitment waits for sealed origin history and preserves every earlier promise', () => {
    const a = new BayouReplica(config, 'a', append);
    const b = new BayouReplica(config, 'b', append);
    const c = new BayouReplica(config, 'c', append);
    const a1 = a.submit('A', 0);
    const earlier = b.seal(2);
    const b1 = b.submit('B', 0);
    const b2 = b.submit('b', 1);
    const latest = b.seal(5);
    assert.equal(b1.timestamp, 3);
    a.seal(5);
    c.seal(5);
    a.receive(c.snapshot(), 2);
    a.receive({ config, operations: [b2], watermarks: [latest], committed: [] }, 3);
    assert.deepEqual(a.commit(4), []);
    assert.equal(a.view(), 'A');
    a.receive({ config, operations: [], watermarks: [earlier], committed: [] }, 5);
    assert.deepEqual(a.commit(6), [a1.id]);
    const forged = { ...b1, timestamp: 2 };
    assert.throws(() => a.receive({ config, operations: [forged], watermarks: [], committed: [] }, 7), /violates origin watermark/);
    a.receive(b.snapshot(), 7);
    assert.deepEqual(a.commit(7), [b1.id, b2.id]);
    c.receive(a.snapshot(), 8);
    assert.deepEqual(c.snapshot().committed, [a1.id, b1.id, b2.id]);
    assert.equal(c.view(), 'ABb');
    assert.equal(c.snapshot().operations.length, 3);
});

test('authority timeout uses its first receipt and appends late operations after committed work', () => {
    const a = new BayouReplica(config, 'a', append, watermarkThenTimeoutPolicy(10));
    const b = new BayouReplica(config, 'b', append, timeoutPolicy(0));
    const c = new BayouReplica(config, 'c', append);
    const b1 = b.submit('B', 100);
    const b2 = b.submit('b', 101);
    const c1 = c.submit('C', 0);
    a.receive(b.snapshot(), 1);
    a.receive(b.snapshot(), 8);
    assert.deepEqual(a.commit(10), []);
    assert.throws(() => b.commit(101), /authority/);
    assert.deepEqual(a.commit(11), [b1.id, b2.id]);
    a.receive(c.snapshot(), 12);
    assert.equal(a.view(), 'BbC');
    assert.deepEqual(a.commit(21), []);
    assert.deepEqual(a.commit(22), [c1.id]);
    c.receive(a.snapshot(), 22);
    b.receive(c.snapshot(), 102);
    assert.equal(b.view(), 'BbC');
    assert.deepEqual(b.snapshot().committed, [b1.id, b2.id, c1.id]);
    assert.throws(() => a.commit(21), /nondecreasing/);
});

test('ingress rejects conflicting identity, causal timestamp, config and committed prefix transactionally', () => {
    const a = new BayouReplica(config, 'a', append, timeoutPolicy(0));
    const b = new BayouReplica(config, 'b', append);
    const a1 = a.submit('A', 0);
    a.commit(0);
    b.receive(a.snapshot(), 0);
    const before = b.snapshot();
    const c1: Operation<string> = { id: id('c', 1), timestamp: 1, dependencies: [], payload: 'C' };
    const c2: Operation<string> = { id: id('c', 2), timestamp: 1, dependencies: [c1.id], payload: 'c' };
    const attempt = (operations: readonly Operation<string>[], committed: readonly OperationId[] = before.committed) => b.receive({ ...before, operations, committed }, 5);
    assert.throws(() => attempt([c1, { ...a1, payload: 'X' }]), /Conflicting operation identity/);
    assert.throws(() => attempt([c1, c2]), /Dependency timestamp/);
    assert.throws(() => attempt([c1], [c1.id]), /Divergent committed prefix/);
    assert.throws(() => attempt([c1], [a1.id, id('c', 2)]), /Incomplete or invalid committed prefix/);
    assert.throws(() => b.receive({ ...before, config: { ...config, epoch: 'another' } }, 5), /Epoch configuration mismatch/);
    assert.throws(() => b.receive({ ...before, config: { ...config, authority: 'b' } }, 5), /Epoch configuration mismatch/);
    assert.deepEqual(b.snapshot(), before);
    b.receive({ ...before, operations: [c1] }, 1);
    assert.equal(b.view(), 'AC');
});

test('custom policy cannot commit unknown or causally unavailable operations', () => {
    const b = new BayouReplica(config, 'b', append);
    const b1 = b.submit('B', 0);
    const b2 = b.submit('b', 0);
    const selectSecond = new BayouReplica(config, 'a', append, () => [b2.id]);
    selectSecond.receive({ config, operations: [b2], watermarks: [], committed: [] }, 0);
    assert.throws(() => selectSecond.commit(0), /unavailable operation/);
    selectSecond.receive({ config, operations: [b1], watermarks: [], committed: [] }, 1);
    assert.deepEqual(selectSecond.commit(1), []);
});

test('reconciliation retracts tentative application joins and preserves independent stable contributions', () => {
    type State = { canApply: boolean; visible: string[] };
    const app: Application<State, 'deny' | 'join'> = {
        initial: { canApply: true, visible: [] },
        check: (state, event) => event === 'deny' || state.canApply,
        apply: (state, event) => {
            if (event === 'deny') state.canApply = false;
            if (event === 'join') state.visible.push('tentative');
            return state;
        },
        reconcile: state => ({ ...state, visible: [] }),
    };
    const a = new BayouReplica(config, 'a', app, timeoutPolicy(0));
    const b = new BayouReplica(config, 'b', app);
    a.submit('deny', 0);
    const first = b.submit('join', 0, { stable: unconditional('count', { kind: 'counter', value: 1 }) });
    b.submit('join', 0, { stable: {
        target: 'signal', join: { kind: 'flag' },
        authorization: { kind: 'stable', requires: [first.id], when: { target: 'count', threshold: { kind: 'counter', value: 2 } } },
    } });
    assert.deepEqual(b.view().visible, ['tentative', 'tentative']);
    assert.equal(b.stable().counter('count'), 1n);
    assert.equal(b.stable().flag('signal'), false);
    a.receive(b.snapshot(), 1);
    a.commit(1);
    b.receive(a.snapshot(), 1);
    assert.deepEqual(b.view().visible, []);
    assert.equal(b.stable().counter('count'), 1n);
    assert.equal(b.stable().flag('signal'), false);
    const c = new BayouReplica(config, 'c', app);
    c.submit('join', 0, { stable: unconditional('count', { kind: 'counter', value: 1 }) });
    b.receive(c.snapshot(), 2);
    b.receive(c.snapshot(), 2);
    assert.equal(b.stable().counter('count'), 2n);
    assert.equal(b.stable().flag('signal'), true);
    c.receive(b.snapshot(), 2);
    assert.deepEqual(c.stable().entries(), b.stable().entries());
});

test('stable prerequisites are causal, thresholds are declarative, and target types are fixed by the epoch', () => {
    const a = new BayouReplica(config, 'a', append);
    const tentative = a.submit('x', 0);
    a.submit('y', 0, { stable: {
        target: 'signal', join: { kind: 'flag' }, authorization: { kind: 'stable', requires: [tentative.id] },
    } });
    assert.equal(a.stable().flag('signal'), false);
    const before = a.snapshot();
    assert.throws(() => a.submit('z', 1, { stable: unconditional('count', { kind: 'max', value: 3 }) }), /lattice target/);
    assert.throws(() => a.submit('z', 1, { stable: {
        target: 'signal', join: { kind: 'flag' }, authorization: { kind: 'stable', requires: [id('b', 1)] },
    } }), /causal dependency/);
    assert.deepEqual(a.snapshot(), before);
    a.submit('k', 1, { stable: unconditional('found', { kind: 'set', value: 'key' }) });
    a.submit('l', 1, { stable: unconditional('level', { kind: 'max', value: -7 }) });
    assert.deepEqual(a.stable().set('found'), new Set(['key']));
    assert.equal(a.stable().max('level'), -7);
});

test('late arrivals reconcile against the greatest committed key on both authority and followers', () => {
    const app: Application<string, string> = {
        initial: '',
        check: () => true,
        apply: (state, payload) => state + payload,
        reconcile: (state, payload, context) => {
            assert.equal(context.reason, 'late');
            assert.equal(context.late, true);
            return state + '[' + payload + ']';
        },
    };
    const a = new BayouReplica(config, 'a', app, timeoutPolicy(0));
    const b = new BayouReplica(config, 'b', app);
    const c = new BayouReplica(config, 'c', app);
    a.seal(5);
    a.submit('A', 0);
    a.commit(0);
    b.submit('B', 0);
    a.receive(b.snapshot(), 1);
    assert.equal(a.view(), 'A[B]');
    a.commit(1);
    c.submit('C', 0);
    a.receive(c.snapshot(), 2);
    assert.equal(a.view(), 'A[B][C]');
    a.commit(2);
    c.receive(a.snapshot(), 2);
    assert.equal(c.view(), 'A[B][C]');
});
