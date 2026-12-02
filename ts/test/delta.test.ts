import assert from 'node:assert/strict';
import { test } from 'node:test';
import { BinaryPacketCodec } from '../replication/binary-packets.js';
import { DeltaScheduler } from '../replication/delta.js';
import type { DeltaStore, Packet, Progress } from '../replication/protocol.js';
import type { EpochConfig, Json, Operation, OperationId, Watermark } from '../replication/types.js';

const config = { epoch: 'game', members: ['a', 'b'], authority: 'a' } as const;

function operation(replica: string, sequence: number, payload: Json = null): Operation<Json> {
    return {
        id: { replica, sequence }, timestamp: sequence,
        dependencies: sequence === 1 ? [] : [{ replica, sequence: sequence - 1 }],
        payload,
    };
}

class MemoryStore implements DeltaStore {
    readonly operations = new Map<string, Operation<Json>>();
    readonly seals = new Map<string, Watermark>();
    readonly committed: Operation<Json>[] = [];
    progressOverride?: Progress;
    reads = 0;
    applied = 0;
    rejectApplication = false;
    private packetCodec?: BinaryPacketCodec;

    constructor(operations: readonly Operation<Json>[] = []) {
        for (const entry of operations) this.operations.set(this.key(entry.id), entry);
    }

    private key(id: OperationId): string {
        return `${id.replica}:${id.sequence}`;
    }

    configuration(): EpochConfig { return config; }

    configurePacketBudget(budget: number): void {
        const candidate = new BinaryPacketCodec(config, budget);
        for (const operation of this.operations.values()) candidate.encode({ kind: 'operation', operation });
        this.packetCodec = candidate;
    }

    progress(): Progress {
        if (this.progressOverride) return this.progressOverride;
        return {
            received: config.members.map(replica => {
                let contiguous = 0;
                while (this.operations.has(this.key({ replica, sequence: contiguous + 1 }))) contiguous++;
                return contiguous;
            }),
            committed: this.committed.length,
            sealed: config.members.map(replica => this.seals.get(replica)?.timestamp ?? 0),
        };
    }

    readOperation(id: OperationId): Operation<Json> | undefined {
        this.reads++;
        return this.operations.get(this.key(id));
    }

    readCommittedId(index: number): OperationId | undefined {
        this.reads++;
        return this.committed[index]?.id;
    }

    readSeal(replica: string): Watermark | undefined {
        this.reads++;
        return this.seals.get(replica);
    }

    applyPacket(packet: Packet): void {
        if (this.rejectApplication) throw new Error('Rejected record');
        this.packetCodec?.encode(packet);
        this.applied++;
        switch (packet.kind) {
            case 'operation':
                this.operations.set(this.key(packet.operation.id), packet.operation);
                break;
            case 'commit':
                for (const [offset, id] of packet.ids.entries()) {
                    const entry = this.operations.get(this.key(id));
                    assert.ok(entry);
                    const index: number = packet.start + offset;
                    assert.ok(index <= this.committed.length);
                    if (index === this.committed.length) this.committed.push(entry);
                    else assert.deepEqual(this.committed[index], entry);
                }
                break;
            case 'seal': {
                const seal = packet.watermark;
                if (seal.timestamp > (this.seals.get(seal.replica)?.timestamp ?? 0)) this.seals.set(seal.replica, seal);
                break;
            }
            case 'progress':
                throw new Error('Peer progress must not enter the application store');
        }
    }
}

const maxPacketBytes = 96;
const codec = new BinaryPacketCodec(config, maxPacketBytes);
function poll(scheduler: DeltaScheduler, peer: string, now: number): { packet: Packet, bytes: Uint8Array } {
    const bytes = scheduler.poll(peer, now);
    assert.ok(bytes, `Expected a packet for ${peer} at ${now}`);
    assert.ok(bytes.length <= maxPacketBytes);
    return { packet: codec.decode(bytes), bytes };
}

function progress(received: readonly number[], committed = 0, sealed: readonly number[] = [0, 0]): Uint8Array {
    return codec.encode({ kind: 'progress', progress: { received, committed, sealed } });
}

test('starts with gameplay, meters all peers, and repairs loss without regressing on stale ACKs', () => {
    const entries = [operation('a', 1), operation('a', 2), operation('b', 1)];
    const leftStore = new MemoryStore(entries);
    const rightStore = new MemoryStore();
    const left = new DeltaScheduler(leftStore, { maxPacketBytes, jitterMs: 0 });
    const right = new DeltaScheduler(rightStore, { maxPacketBytes, jitterMs: 0 });

    const lost = poll(left, 'right', 0);
    assert.deepEqual(lost.packet, { kind: 'operation', operation: entries[0] });
    assert.equal(left.poll('another-peer', 999), undefined);
    assert.equal(leftStore.reads, 1);

    const third = poll(left, 'right', 1000);
    assert.deepEqual(third.packet, { kind: 'operation', operation: entries[2] });
    right.receive('left', third.bytes, 1000);
    right.receive('left', third.bytes, 1000);
    const olderAck = poll(right, 'left', 1000);
    assert.deepEqual(olderAck.packet, { kind: 'progress', progress: { received: [0, 1], committed: 0, sealed: [0, 0] } });

    // Lose the first ACK. A later one coalesces receipt of both records.
    const retry = poll(left, 'right', 2000);
    assert.deepEqual(retry.packet, lost.packet);
    right.receive('left', retry.bytes, 2000);
    const newerAck = poll(right, 'left', 2000);
    left.receive('right', newerAck.bytes, 2000);
    left.receive('right', olderAck.bytes, 2000);
    const next = poll(left, 'right', 3000);
    assert.deepEqual(next.packet, { kind: 'operation', operation: entries[1] });
    right.receive('left', next.bytes, 3000);
    left.receive('right', poll(right, 'left', 3000).bytes, 3000);
    assert.deepEqual(rightStore.progress().received, [2, 1]);

    assert.equal(poll(left, 'right', 4000).packet.kind, 'progress');
    const beforeIdle = leftStore.reads;
    assert.equal(left.poll('right', 5000), undefined);
    assert.equal(left.poll('right', 33999), undefined);
    assert.equal(leftStore.reads, beforeIdle);
    assert.equal(poll(left, 'right', 34000).packet.kind, 'progress');
});

test('sends committed IDs only after receipt, and stops resending known records and seals', () => {
    const entries = [operation('a', 1), operation('a', 2), operation('a', 3)];
    const store = new MemoryStore(entries);
    store.committed.push(...entries.slice(0, 2));
    store.seals.set('a', { replica: 'a', sequence: 2, timestamp: 2 });
    const scheduler = new DeltaScheduler(store, { maxPacketBytes, jitterMs: 0 });

    assert.equal(poll(scheduler, 'peer', 0).packet.kind, 'operation');
    scheduler.receive('peer', progress([2, 0]), 1000);
    assert.deepEqual(poll(scheduler, 'peer', 1000).packet, { kind: 'commit', start: 0, ids: entries.slice(0, 2).map(entry => entry.id) });
    scheduler.receive('peer', progress([2, 0], 2), 2000);
    assert.deepEqual(poll(scheduler, 'peer', 2000).packet, { kind: 'seal', watermark: store.seals.get('a') });
    scheduler.receive('peer', progress([2, 0], 2, [2, 0]), 3000);
    assert.deepEqual(poll(scheduler, 'peer', 3000).packet, { kind: 'operation', operation: entries[2] });
    scheduler.receive('peer', progress([3, 0], 2, [2, 0]), 4000);
    assert.equal(poll(scheduler, 'peer', 4000).packet.kind, 'progress');
    assert.equal(scheduler.poll('peer', 5000), undefined);
});

test('bounds peer state with LRU eviction and ignores malformed or rejected traffic', () => {
    const store = new MemoryStore([operation('a', 1)]);
    const scheduler = new DeltaScheduler(store, { maxPacketBytes, maxPeers: 2, jitterMs: 0 });
    scheduler.receive('keep', progress([1, 0]), 0);
    scheduler.receive('evict', progress([1, 0]), 0);
    scheduler.receive('keep', progress([1, 0]), 0);

    assert.throws(() => scheduler.receive('invalid', new Uint8Array(), 0));
    store.rejectApplication = true;
    const valid = codec.encode({ kind: 'operation', operation: operation('b', 1) });
    assert.throws(() => scheduler.receive('rejected', valid, 0), /Rejected record/);
    assert.equal(store.applied, 0);

    scheduler.receive('new', progress([1, 0]), 0);
    assert.equal(poll(scheduler, 'keep', 0).packet.kind, 'progress');
    assert.equal(poll(scheduler, 'evict', 1000).packet.kind, 'operation');
    assert.equal(scheduler.poll('keep', 2000), undefined);
    assert.equal(scheduler.retainedPeerCounterBytes, 32);
});

test('shrinks a commit batch to one datagram and caps history reads', () => {
    const smallLimit = 64;
    const entries = Array.from({ length: 20 }, (_, index) => operation('a', 0x4000_0000 + index));
    const store = new MemoryStore(entries);
    store.committed.push(...entries);
    store.progressOverride = { received: [entries.at(-1)!.id.sequence, 0], committed: entries.length, sealed: [0, 0] };
    const scheduler = new DeltaScheduler(store, { maxPacketBytes: smallLimit, jitterMs: 0 });
    scheduler.receive('peer', progress(store.progressOverride.received), 0);
    const encoded = scheduler.poll('peer', 0);
    assert.ok(encoded);
    assert.ok(encoded.length <= smallLimit);
    const packet = codec.decode(encoded);
    assert.equal(packet.kind, 'commit');
    assert.ok(packet.ids.length >= 1 && packet.ids.length < 16);
    assert.deepEqual(packet.ids, entries.slice(0, packet.ids.length).map(entry => entry.id));
    assert.equal(store.reads, 16);
});

test('fails an oversized operation without fragmenting or consuming a send slot', () => {
    const oversized = operation('a', 1, 'A'.repeat(500));
    const store = new MemoryStore([oversized]);
    assert.throws(() => new DeltaScheduler(store, { maxPacketBytes, jitterMs: 0 }), /Record exceeds the packet budget/);

    store.operations.set('a:1', operation('a', 1));
    const scheduler = new DeltaScheduler(store, { maxPacketBytes, jitterMs: 0 });
    // Defend the wire even if a backend bypasses its own admission policy.
    store.operations.set('a:1', oversized);
    assert.throws(() => scheduler.poll('peer', 0), /Operation a:1 exceeds the single-packet limit/);
    store.operations.set('a:1', operation('a', 1));
    assert.equal(poll(scheduler, 'peer', 0).packet.kind, 'operation');
    assert.throws(() => scheduler.poll('peer', 0x1_0000_0000), /unsigned 32-bit/);
    assert.throws(() => new DeltaScheduler(store, { maxPacketBytes, maxPeers: 200 }), /peer limit/);
});

test('adds bounded jitter to the global send interval', () => {
    const store = new MemoryStore([operation('a', 1)]);
    const scheduler = new DeltaScheduler(store, { maxPacketBytes, random: () => 0.5 });
    assert.equal(poll(scheduler, 'first', 0).packet.kind, 'operation');
    assert.equal(scheduler.poll('second', 1124), undefined);
    assert.equal(poll(scheduler, 'second', 1125).packet.kind, 'operation');
    const invalid = new DeltaScheduler(store, { maxPacketBytes, random: () => 1 });
    assert.throws(() => invalid.poll('peer', 0), /Invalid delta jitter random sample/);
});
