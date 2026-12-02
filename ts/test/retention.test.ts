import assert from 'node:assert/strict';
import test from 'node:test';
import { BayouReplica, JournalCapacityError, timeoutPolicy, type Application, type EpochConfig } from '../replication/index.js';
import type { ReplicaJournal, RetentionOptions } from '../replication/types.js';

const config = { epoch: 'game', members: ['a', 'b'], authority: 'a', stableTargets: { count: 'counter', signal: 'flag' } } as const satisfies EpochConfig;
const limits: RetentionOptions = { maxOperations: 8, maxWatermarks: 8, maxCheckpointBytes: 4096 };
const app: Application<string, string> = {
    initial: '', apply: (state, payload) => state + payload,
    reconcile: (state, payload) => state + '[' + payload + ']',
};

function replica(journal?: ReplicaJournal): BayouReplica<string, string> {
    return new BayouReplica(config, 'a', app, timeoutPolicy(5), undefined, { ...limits, journal });
}

test('publishes journaled operations, seals and commits only after a synchronous durable write', () => {
    const records: Uint8Array[] = [];
    const preWrite: [string, number, number][] = [];
    let fail = true;
    let a: BayouReplica<string, string>;
    const journal: ReplicaJournal = {
        append: record => {
            preWrite.push([a.view(), a.progress().committed, a.progress().sealed[0]]);
            records.push(record);
            if (fail) throw new Error('flash write failed');
        },
        checkpoint: () => {},
    };
    a = replica(journal);
    assert.throws(() => a.submit('A', 1), /flash write failed/);
    assert.equal(a.view(), '');
    assert.equal(a.progress().received[0], 0);
    assert.throws(() => a.submit('X', 1), /journal fault/);
    fail = false;
    a = replica(journal);
    a.restore(undefined, records);
    assert.equal(a.view(), 'A');
    a.seal(6);
    assert.deepEqual(a.commit(6), [{ replica: 'a', sequence: 1 }]);
    assert.deepEqual(preWrite, [['', 0, 0], ['A', 0, 0], ['A', 0, 6]]);
    assert.equal(records.length, 3);
});

test('checkpoint plus suffix restores receipt time, stable ledger, operation sequence and late reconciliation', () => {
    let checkpoint: Uint8Array | undefined;
    let suffix: Uint8Array[] = [];
    const a = replica({
        append: record => { suffix.push(record); },
        checkpoint: record => {
            checkpoint = record;
            suffix = [];
        },
    });
    const b = new BayouReplica(config, 'b', app);
    a.seal(10);
    a.submit('A', 1);
    a.commit(6);
    const b1 = b.submit('B', 0, { stable: { target: 'count', join: { kind: 'counter', value: 2 }, authorization: { kind: 'unconditional' } } });
    b.submit('G', 0, { stable: {
        target: 'signal', join: { kind: 'flag' },
        authorization: { kind: 'stable', requires: [b1.id], when: { target: 'count', threshold: { kind: 'counter', value: 2 } } },
    } });
    a.receive(b.snapshot(), 7);
    assert.equal(a.stable().flag('signal'), true);
    a.saveCheckpoint();
    a.seal(11);
    const recovered = replica();
    recovered.restore(checkpoint, suffix);
    assert.deepEqual(recovered.snapshotExpanded(), a.snapshotExpanded());
    assert.equal(recovered.view(), 'A[B][G]');
    assert.equal(recovered.stable().counter('count'), 2n);
    assert.equal(recovered.stable().flag('signal'), true);
    assert.equal(recovered.stable().entries().length, 2);
    assert.deepEqual(recovered.commit(11), []);
    assert.deepEqual(recovered.commit(12), [b1.id, { replica: 'b', sequence: 2 }]);
    const next = recovered.submit('C', 13);
    assert.equal(next.id.sequence, 2);
    assert.equal(next.timestamp, 12);
    assert.equal(recovered.view(), 'A[B][G]C');
});

test('bounds reject operations, seals and transactions before accepting any partial state', () => {
    const written: Uint8Array[] = [];
    const a = new BayouReplica(config, 'a', app, timeoutPolicy(0), undefined, {
        maxOperations: 1, maxWatermarks: 1, maxCheckpointBytes: 380, maxRecordBytes: 175,
        journal: { append: record => { written.push(record); }, checkpoint: () => {} },
    });
    assert.throws(() => a.submit('z'.repeat(500), 1), /byte limit/);
    assert.throws(() => a.submit('z'.repeat(150), 1), /byte limit/);
    assert.equal(written.length, 0);
    a.submit('A', 1);
    a.commit(1);
    a.seal(2);
    assert.throws(() => a.submit('B', 2), /operation limit/);
    assert.throws(() => a.seal(3), /watermark limit/);
    assert.equal(a.view(), 'A');
    assert.equal(written.length, 3);
});

test('recovery rejects corrupt or nonconsecutive suffixes atomically', () => {
    const records: Uint8Array[] = [];
    const a = replica({ append: record => { records.push(record); }, checkpoint: () => {} });
    a.submit('A', 1);
    a.seal(3);
    const restored = replica();
    assert.throws(() => restored.restore(undefined, [records[1]]), /nonconsecutive/);
    assert.throws(() => restored.restore(undefined, [records[0], records[1].subarray(0, 5)]), /Truncated|remaining input/);
    assert.equal(restored.view(), '');
    restored.restore(undefined, records);
    assert.deepEqual(restored.snapshot(), a.snapshot());
    const other = new BayouReplica(config, 'b', app, timeoutPolicy(5), undefined, limits);
    assert.throws(() => other.restore(undefined, records), /replica mismatch/);
});


test('definite journal capacity refusal permits checkpoint and retry with the same sequence', () => {
    let checkpoint: Uint8Array | undefined;
    const suffix: Uint8Array[] = [];
    const a = replica({
        append: record => {
            if (!checkpoint) throw new JournalCapacityError();
            suffix.push(record);
        },
        checkpoint: record => { checkpoint = record; },
    });
    assert.throws(() => a.submit('A', 1), JournalCapacityError);
    assert.equal(a.view(), '');
    assert.equal(a.progress().received[0], 0);
    a.saveCheckpoint();
    assert.equal(a.submit('A', 1).id.sequence, 1);
    const recovered = replica();
    recovered.restore(checkpoint, suffix);
    assert.equal(recovered.view(), 'A');
});
