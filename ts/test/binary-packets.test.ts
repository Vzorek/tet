import assert from 'node:assert/strict';
import test from 'node:test';
import {
    BayouReplica, BinaryPacketCodec, PacketTooLargeError, createCompiledCatalog, timeoutPolicy,
    type Json, type Operation, type Packet, type StableContribution,
} from '../replication/index.js';

const config = { epoch: 'game', members: ['b', 'a'], authority: 'a', stableTargets: { count: 'counter' } } as const;
const codec = new BinaryPacketCodec(config, 96);
const first = { replica: 'a', sequence: 1 };
const minimal: Operation<Json> = { id: first, timestamp: 1, dependencies: [], payload: null };
const count: StableContribution = { target: 'count', join: { kind: 'counter', value: 1 }, authorization: { kind: 'unconditional' } };
const max = 0xffff_ffff;

test('binary packets round-trip control records and complete operations', () => {
    const extended = { ...minimal, payload: { rune: '🌊', history: [true, null, -2.5] }, stable: count, label: 'raw' };
    const authorized = { ...minimal, dependencies: [first], stableRef: {
        index: 4, authorization: { kind: 'stable', requires: [first], when: {
            target: 'count', threshold: { kind: 'counter', value: 1 },
        }, label: 'kept' },
    } } as const;
    const packets = [
        { kind: 'operation', operation: extended },
        { kind: 'operation', operation: authorized },
        { kind: 'progress', progress: { received: [max, 2], sealed: [max, 0], committed: max } },
        { kind: 'commit', start: max - 1, ids: [{ ...first, sequence: max }] },
        { kind: 'seal', watermark: { replica: 'b', sequence: max, timestamp: max } },
    ] as const satisfies readonly Packet[];
    const rawCodec = new BinaryPacketCodec(config, 1447);
    const otherMemberOrder = new BinaryPacketCodec({ ...config, members: ['a', 'b'] }, 1447);
    for (const packet of packets) {
        const bytes = rawCodec.encode(packet);
        assert.deepEqual(otherMemberOrder.decode(bytes), packet);
        assert.deepEqual(otherMemberOrder.encode(packet), bytes);
    }
});

test('minimal operations and catalog references have fixed single-record encodings', () => {
    assert.deepEqual([...codec.encode({ kind: 'operation', operation: minimal })], [0xb1, 0, 1, 1, 0, 0, 0]);
    assert.deepEqual([...codec.encode({ kind: 'operation', operation: { ...minimal, stableRef: 2 } })], [0xb1, 0, 1, 1, 0, 0, 1, 2]);
    assert.deepEqual([...codec.encode({ kind: 'progress', progress: { received: [1, 2], sealed: [3, 4], committed: 5 } })], [0xb0, 5, 1, 3, 2, 4]);
});

test('binary packets reject invalid metadata, operation flags and records beyond the packet budget', () => {
    assert.throws(() => codec.encode({ kind: 'operation', operation: { ...minimal, timestamp: max + 1 } }), /u32/);
    assert.throws(() => codec.encode({ kind: 'commit', start: max, ids: [first] }), /u32/);
    assert.throws(() => codec.decode(Uint8Array.of(0xb1, 0, 1, 0x80, 0x80, 0x80, 0x80, 0x10, 0, 0, 0)), /u32/);
    assert.throws(() => codec.decode(Uint8Array.of(0xb1, 0, 1, 1, 0, 0, 4)), /flags/);
    assert.throws(() => codec.decode(Uint8Array.of(0xb1, 0, 1, 1, 0, 0, 2, 0, 8)), /authorization flags/);
    assert.throws(() => codec.decode(Uint8Array.of(0xb1, 0, 1, 1, 0, 0, 0, 0)), /Trailing/);
    assert.throws(() => codec.decode(Uint8Array.of(0xb1, 0, 1, 1, 0, 0, 1)), /Truncated/);
    assert.throws(() => codec.encode({ kind: 'operation', operation: { ...minimal, payload: 'x'.repeat(96) } }), PacketTooLargeError);
    assert.throws(() => codec.decode(new Uint8Array(97)), PacketTooLargeError);
    assert.throws(() => codec.encode({ kind: 'operation', operation: { ...minimal, id: { ...first, extra: true } } as Operation<Json> }), /Noncanonical operation identity/);
});

test('packet admission rejects oversize records before sequence or stable state advances', () => {
    const catalog = createCompiledCatalog([count]);
    const replica = new BayouReplica(config, 'a', { initial: '', apply: (state: string, value: string) => state + value }, undefined, catalog);
    replica.configurePacketBudget(32);
    const before = replica.snapshotExpanded();
    assert.throws(() => replica.submit('x'.repeat(1000), 0, { stable: count }), PacketTooLargeError);
    assert.deepEqual(replica.snapshotExpanded(), before);
    assert.equal(replica.stable().counter('count'), 0n);
    const accepted = replica.submit('x', 0, { stable: count });
    assert.equal(accepted.id.sequence, 1);
    assert.equal(replica.stable().counter('count'), 1n);
    assert.ok(new BinaryPacketCodec(config, 32).encode({ kind: 'operation', operation: replica.readOperation(accepted.id)! }).length <= 32);
    replica.seal(max);
    assert.throws(() => replica.submit('x', 1), /timestamp/);
    assert.equal(replica.snapshotExpanded().operations.length, 1);
    const extendedId = { ...minimal, id: { ...first, extra: 'no implicit metadata loss' } };
    const follower = new BayouReplica(config, 'b', { initial: null, apply: () => null });
    assert.throws(() => follower.applyPacket({ kind: 'operation', operation: extendedId }, 0), /identity/);
});

test('commit hints dropped across gaps can be retried without advancing a false watermark', () => {
    const catalog = createCompiledCatalog([count]);
    const app = { initial: '', apply: (state: string, value: string) => state + value };
    const authority = new BayouReplica(config, 'a', app, timeoutPolicy(0), catalog);
    const follower = new BayouReplica(config, 'b', app, timeoutPolicy(0), catalog);
    const first = authority.submit('A', 0, { stable: count });
    const second = authority.submit('a', 1, { stable: count });
    authority.commit(1);
    const transfer = (packet: Packet) => follower.applyPacket(codec.decode(codec.encode(packet)), 2);
    const operation = (record: Operation<string>): Packet => ({ kind: 'operation', operation: authority.readOperation(record.id)! });
    const earlier: Packet = { kind: 'commit', start: 0, ids: [first.id, second.id] };
    const later: Packet = { kind: 'commit', start: 1, ids: [second.id] };

    transfer(later);
    transfer(earlier);
    transfer(operation(second));
    transfer(later);
    assert.equal(follower.view(), '');
    assert.equal(follower.stable().counter('count'), 0n);
    assert.deepEqual(follower.progress(), { committed: 0, received: [0, 0], sealed: [0, 0] });

    transfer(operation(first));
    assert.equal(follower.view(), 'Aa');
    assert.equal(follower.progress().committed, 0);
    transfer(earlier);
    transfer(later);
    transfer(operation(first));
    assert.deepEqual(follower.snapshotExpanded(), authority.snapshotExpanded());
    assert.equal(follower.stable().counter('count'), 2n);
});
