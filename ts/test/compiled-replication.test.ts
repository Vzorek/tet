import assert from 'node:assert/strict';
import test from 'node:test';
import { BayouReplica, createCompiledCatalog, timeoutPolicy,
    type Application, type StableContribution } from '../replication/index.js';

const contribution: StableContribution = {
    target: 'permanent-team-resource-awards', join: { kind: 'counter', value: 1 }, authorization: { kind: 'unconditional' },
};
const config = { epoch: 'compiled', members: ['a', 'b', 'c'], authority: 'a',
    stableTargets: { 'permanent-team-resource-awards': 'counter', factory: 'flag' } } as const;
const catalog = createCompiledCatalog([contribution]);
const app: Application<string, string> = {
    initial: '', check: (_s, p) => p !== 'rejected', apply: (s, p) => s + p,
    reconcile: (s, p, context) => s + (context.late ? 'late:' : 'rejected:') + p,
};

test('compiled stable references reduce wire size and preserve gameplay, replay and commitment', () => {
    const a = new BayouReplica(config, 'a', app, timeoutPolicy(0), catalog);
    const b = new BayouReplica(config, 'b', app, undefined, catalog);
    const baseline = new BayouReplica(config, 'a', app, timeoutPolicy(0));
    for (let index = 0; index < 20; index++) b.submit(index === 3 ? 'rejected' : String(index), index, { stable: contribution });
    const wire = b.snapshot();
    const expanded = b.snapshotExpanded();
    assert.equal(wire.compilation, catalog.id);
    assert.ok(wire.operations.every(operation => operation.stableRef === 0 && operation.stable === undefined));
    assert.ok(Buffer.byteLength(JSON.stringify(wire)) < Buffer.byteLength(JSON.stringify(expanded)) * 0.8);
    assert.equal(wire.operations[3].payload, 'rejected');
    a.receive(wire, 20);
    a.receive(wire, 20);
    baseline.receive(expanded, 20);
    a.commit(20);
    baseline.commit(20);
    assert.deepEqual(a.snapshotExpanded(), baseline.snapshotExpanded());
    assert.equal(a.view(), baseline.view());
    assert.ok(a.view().includes('rejected:rejected'), 'the independent application effect still reconciles');
    b.receive(a.snapshot(), 20);
    assert.equal(b.view(), a.view());
    assert.equal(b.stable().counter(contribution.target), 20n);
});

test('compressed dynamic authorization and missing predecessors retain all causal evidence', () => {
    const factory: StableContribution = { target: 'factory', join: { kind: 'flag' }, authorization: { kind: 'unconditional' } };
    const dictionary = createCompiledCatalog([contribution, factory]);
    const a = new BayouReplica(config, 'a', app, timeoutPolicy(0), dictionary);
    const b = new BayouReplica(config, 'b', app, undefined, dictionary);
    const first = b.submit('first', 0, { stable: contribution });
    const dependent = b.submit('dependent', 1, { dependencies: [first.id], stable: { ...factory, authorization: {
        kind: 'stable', requires: [first.id], when: { target: contribution.target, threshold: { kind: 'counter', value: 1 } },
    } } });
    for (let index = 2; index < 6; index++) b.submit('more', index, { stable: contribution });
    const wire = b.snapshot();
    const reference = wire.operations[1].stableRef;
    assert.ok(typeof reference === 'object');
    assert.deepEqual(reference.authorization, dependent.stable!.authorization);
    a.receive({ ...wire, operations: wire.operations.slice(1) }, 6);
    assert.equal(a.stable().flag('factory'), false);
    assert.equal(a.view(), '');
    a.receive(wire, 7);
    assert.equal(a.stable().flag('factory'), true);
    a.commit(7);
    b.receive(a.snapshot(), 7);
    assert.deepEqual(a.snapshotExpanded(), b.snapshotExpanded());
});

test('catalog mismatch and malformed wire references fail before publishing state', () => {
    const a = new BayouReplica(config, 'a', app, undefined, catalog);
    const b = new BayouReplica(config, 'b', app, undefined, catalog);
    for (let index = 0; index < 4; index++) b.submit('x', index, { stable: contribution });
    const wire = b.snapshot();
    const before = a.snapshotExpanded();
    const baseline = new BayouReplica(config, 'a', app);
    assert.throws(() => baseline.receive(wire, 5), /matching generated build/);
    assert.throws(() => a.receive({ ...wire, compilation: 'stale-build' }, 5), /build group mismatch/);
    assert.throws(() => a.receive({ ...wire, compilation: undefined }, 5), /Unresolved compiled contribution/);
    assert.throws(() => a.receive({ ...wire, operations: [{ ...wire.operations[0], stableRef: 500 }] }, 5), /index/);
    assert.throws(() => a.receive({ ...wire, operations: [{ ...wire.operations[0], stable: contribution }] }, 5), /Ambiguous/);
    assert.throws(() => a.receive({ ...wire, operations: [{ ...wire.operations[0], stableRef: { index: 0, authorization: {
        kind: 'stable', requires: [{ replica: 'b', sequence: 999 }],
    } } }] }, 5), /causal dependency/);
    assert.deepEqual(a.snapshotExpanded(), before);
    assert.equal(a.stable().counter(contribution.target), 0n);
    a.receive(wire, 4); // Rejected messages did not advance its clock either.
});

test('expanded interoperability and small messages do not need a compiled catalog', () => {
    const a = new BayouReplica(config, 'a', app, undefined, catalog);
    const b = new BayouReplica(config, 'b', app);
    a.submit('ordinary', 0);
    assert.equal(a.snapshot().compilation, undefined);
    b.receive(a.snapshot(), 0);
    for (let index = 1; index < 5; index++) a.submit('x', index, { stable: contribution });
    b.receive(a.snapshotExpanded(), 5);
    a.receive(b.snapshot(), 5);
    assert.deepEqual(a.snapshotExpanded(), b.snapshotExpanded());
    assert.deepEqual(a.configuration(), a.snapshotExpanded().config);
});

test('catalog identities are deterministic, content-bound and isolated from caller mutations', () => {
    const other: StableContribution = { target: 'factory', join: { kind: 'flag' }, authorization: { kind: 'unconditional' } };
    assert.deepEqual(createCompiledCatalog([other, contribution, other]), createCompiledCatalog([contribution, other]));
    const mutable = structuredClone(catalog);
    const a = new BayouReplica(config, 'a', app, undefined, mutable);
    (mutable.contributions[0].join as { value: number }).value = 99;
    assert.throws(() => new BayouReplica(config, 'b', app, undefined, mutable), /identity mismatch/);
    for (let index = 0; index < 4; index++) a.submit('x', index, { stable: contribution });
    assert.equal(a.snapshot().compilation, catalog.id);
    const b = new BayouReplica(config, 'b', app, undefined, catalog);
    b.receive(a.snapshot(), 4);
    assert.equal(b.stable().counter(contribution.target), 4n);
    const changed = createCompiledCatalog([{ ...contribution, join: { kind: 'counter', value: 2 } }]);
    assert.notEqual(changed.id, catalog.id);
    assert.throws(() => new BayouReplica(config, 'b', app, undefined, changed).receive(a.snapshot(), 4), /build group mismatch/);
});

test('dictionary fallbacks preserve extension fields that participate in operation identity', () => {
    const a = new BayouReplica(config, 'a', app, undefined, catalog);
    const b = new BayouReplica(config, 'b', app, undefined, catalog);
    const extended = { ...contribution, tag: 'bonus-metadata'.repeat(30) };
    a.submit('extended', 0, { stable: extended });
    for (let index = 1; index < 5; index++) a.submit('ordinary', index, { stable: contribution });
    const wire = a.snapshot();
    assert.ok(wire.compilation);
    assert.deepEqual(wire.operations[0].stable, extended);
    b.receive(wire, 5);
    b.receive(a.snapshotExpanded(), 5);
    assert.deepEqual(a.snapshotExpanded(), b.snapshotExpanded());

    const extendedCatalog = createCompiledCatalog([extended]);
    const c = new BayouReplica(config, 'a', app, undefined, extendedCatalog);
    c.submit('ordinary', 0, { stable: contribution });
    assert.equal(c.snapshot().compilation, undefined);
    const malformed = structuredClone(wire);
    (malformed.operations[1] as unknown as { stableRef: unknown }).stableRef = {
        index: 0, authorization: { kind: 'unconditional' }, ignored: true,
    };
    assert.throws(() => b.receive(malformed, 6), /Malformed compiled contribution reference/);
});
