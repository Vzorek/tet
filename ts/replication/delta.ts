import { BinaryPacketCodec, PacketTooLargeError } from './binary-packets.js';
import type { DeltaStore, Progress } from './protocol.js';
import { requireCondition, type OperationId } from './types.js';

const maxU32 = 0xffff_ffff;
const maxCommitIds = 16;
const maxPeerLength = 128;
const maxPeerSlots = 16;
const maxMemberSlots = 32;

export interface DeltaOptions {
    /** Capacity of one datagram in the existing game transport. */
    readonly maxPacketBytes: number;
    readonly maxPeers?: number;
    readonly minSendIntervalMs?: number;
    readonly heartbeatMs?: number;
    readonly jitterMs?: number;
    readonly random?: () => number;
    readonly maxMembers?: number;
}

interface Peer {
    readonly received: Uint32Array;
    readonly sealed: Uint32Array;
    committed: number;
    nextOrigin: number;
    nextSeal: number;
    preferSeal: boolean;
    ackPending: boolean;
    lastProgressAt?: number;
}

function u32(value: number, minimum = 0): boolean {
    return Number.isInteger(value) && value >= minimum && value <= maxU32;
}

/** One bounded datagram at a time, with no pending record or reassembly queues. */
export class DeltaScheduler {
    readonly #store: DeltaStore;
    readonly #codec: BinaryPacketCodec;
    readonly #members: readonly string[];
    readonly #maxPeers: number;
    readonly #minSendIntervalMs: number;
    readonly #heartbeatMs: number;
    readonly #jitterMs: number;
    readonly #random: () => number;
    readonly #peers = new Map<string, Peer>();
    #lastTime = 0;
    #lastSendAt?: number;
    #sendInterval = 0;

    constructor(store: DeltaStore, options: DeltaOptions) {
        this.#store = store;
        this.#maxPeers = options.maxPeers ?? 4;
        this.#minSendIntervalMs = options.minSendIntervalMs ?? 1000;
        this.#heartbeatMs = options.heartbeatMs ?? 30000;
        this.#jitterMs = options.jitterMs ?? 250;
        this.#random = options.random ?? Math.random;
        const maxMembers = options.maxMembers ?? maxMemberSlots;
        requireCondition(u32(this.#maxPeers, 1) && this.#maxPeers <= maxPeerSlots, 'Invalid delta peer limit');
        requireCondition(u32(maxMembers, 1) && maxMembers <= maxMemberSlots, 'Invalid delta member limit');
        requireCondition(u32(this.#minSendIntervalMs, 1) && u32(this.#heartbeatMs, this.#minSendIntervalMs),
            'Invalid delta send or heartbeat interval');
        requireCondition(u32(this.#jitterMs) && u32(this.#minSendIntervalMs + this.#jitterMs), 'Invalid delta jitter interval');
        const config = store.configuration();
        requireCondition(config.members.length > 0 && config.members.length <= maxMembers, 'Delta member count exceeds limit');
        this.#codec = new BinaryPacketCodec(config, options.maxPacketBytes);
        this.#members = this.#codec.members;

        // ACKs must remain representable at the configured membership even
        // when all per-origin sequence numbers have grown to their limit.
        const maximum = this.#members.map(() => maxU32);
        try {
            this.#codec.encode({ kind: 'progress', progress: { received: maximum, committed: maxU32, sealed: maximum } });
        } catch (error) {
            if (!(error instanceof PacketTooLargeError)) throw error;
            throw new Error('Delta packet limit cannot carry progress for this membership', { cause: error });
        }
        this.#store.configurePacketBudget(options.maxPacketBytes);
    }

    /** Bytes held by active peer counter buffers, excluding host object overhead. */
    get retainedPeerCounterBytes(): number {
        return this.#peers.size * this.#members.length * 2 * Uint32Array.BYTES_PER_ELEMENT;
    }

    /** Reads bounded records from the store and emits at most one packet. */
    poll(peer: string, now: number): Uint8Array | undefined {
        this.#checkInput(peer, now);
        this.#lastTime = now;
        if (this.#lastSendAt !== undefined && now - this.#lastSendAt < this.#sendInterval) return;

        const random = this.#jitterMs === 0 ? 0 : this.#random();
        requireCondition(Number.isFinite(random) && random >= 0 && random < 1, 'Invalid delta jitter random sample');
        const state = this.#peers.get(peer) ?? this.#newPeer();
        const local = this.#store.progress();
        this.#validateProgress(local);
        let packet: Uint8Array | undefined;
        if (state.ackPending) {
            packet = this.#progressPacket(state, local, now);
        } else {
            packet = this.#commitPacket(state, local);
            if (!packet && state.preferSeal) packet = this.#sealPacket(state, local);
            if (!packet) {
                packet = this.#operationPacket(state, local);
                if (packet) state.preferSeal = true;
            }
            if (!packet && !state.preferSeal) packet = this.#sealPacket(state, local);
            if (!packet && (state.lastProgressAt === undefined || now - state.lastProgressAt >= this.#heartbeatMs)) {
                packet = this.#progressPacket(state, local, now);
            }
        }
        if (!packet) return;
        this.#lastSendAt = now;
        this.#sendInterval = this.#minSendIntervalMs + Math.floor(random * this.#jitterMs);
        this.#remember(peer, state);
        return packet;
    }

    receive(peer: string, bytes: Uint8Array, now: number): void {
        this.#checkInput(peer, now);
        const packet = this.#codec.decode(bytes);
        if (packet.kind === 'progress') this.#validateProgress(packet.progress);
        else this.#store.applyPacket(packet, now);

        const state = this.#peers.get(peer) ?? this.#newPeer();
        if (packet.kind === 'progress') {
            const progress = packet.progress;
            for (let index = 0; index < this.#members.length; index++) {
                state.received[index] = Math.max(state.received[index], progress.received[index]);
                state.sealed[index] = Math.max(state.sealed[index], progress.sealed[index]);
            }
            state.committed = Math.max(state.committed, progress.committed);
        } else {
            state.ackPending = true;
        }
        this.#lastTime = now;
        this.#remember(peer, state);
    }

    #checkInput(peer: string, now: number): void {
        requireCondition(typeof peer === 'string' && peer.length > 0 && peer.length <= maxPeerLength, 'Invalid delta peer');
        requireCondition(u32(now) && now >= this.#lastTime, 'Delta time must be monotonic unsigned 32-bit milliseconds');
    }

    #validateProgress(progress: Progress): void {
        const members = this.#members.length;
        requireCondition(progress.received.length === members && progress.sealed.length === members &&
            u32(progress.committed), 'Invalid delta progress shape');
        for (let index = 0; index < members; index++) {
            requireCondition(u32(progress.received[index]) && u32(progress.sealed[index]), 'Invalid delta progress counter');
        }
    }

    #newPeer(): Peer {
        return {
            received: new Uint32Array(this.#members.length), sealed: new Uint32Array(this.#members.length),
            committed: 0, nextOrigin: 0, nextSeal: 0, preferSeal: false, ackPending: false,
        };
    }

    #remember(peer: string, state: Peer): void {
        this.#peers.delete(peer);
        if (this.#peers.size >= this.#maxPeers) {
            const oldest = this.#peers.keys().next().value;
            if (oldest !== undefined) this.#peers.delete(oldest);
        }
        this.#peers.set(peer, state);
    }

    #progressPacket(state: Peer, progress: Progress, now: number): Uint8Array {
        const encoded = this.#codec.encode({ kind: 'progress', progress });
        state.ackPending = false;
        state.lastProgressAt = now;
        return encoded;
    }

    #operationPacket(state: Peer, local: Progress): Uint8Array | undefined {
        for (let offset = 0; offset < this.#members.length; offset++) {
            const index = (state.nextOrigin + offset) % this.#members.length;
            if (state.received[index] >= local.received[index]) continue;
            const id = { replica: this.#members[index], sequence: state.received[index] + 1 };
            const operation = this.#store.readOperation(id);
            requireCondition(operation !== undefined && operation.id.replica === id.replica && operation.id.sequence === id.sequence,
                'Delta store is missing an advertised operation');
            try {
                const encoded = this.#codec.encode({ kind: 'operation', operation });
                state.nextOrigin = (index + 1) % this.#members.length;
                return encoded;
            } catch (error) {
                if (!(error instanceof PacketTooLargeError)) throw error;
                throw new Error(`Operation ${id.replica}:${id.sequence} exceeds the single-packet limit`, { cause: error });
            }
        }
    }

    #commitPacket(state: Peer, local: Progress): Uint8Array | undefined {
        if (state.committed >= local.committed) return;
        const ids: OperationId[] = [];
        for (let index = state.committed; index < local.committed && ids.length < maxCommitIds; index++) {
            const id = this.#store.readCommittedId(index);
            requireCondition(id !== undefined, 'Delta store is missing an advertised commit');
            const origin = this.#members.indexOf(id.replica);
            requireCondition(origin >= 0 && u32(id.sequence, 1), 'Invalid committed operation identity');
            if (state.received[origin] < id.sequence) break;
            ids.push(id);
        }
        while (ids.length > 0) {
            try {
                return this.#codec.encode({ kind: 'commit', start: state.committed, ids });
            } catch (error) {
                if (!(error instanceof PacketTooLargeError) || ids.length === 1) throw error;
                ids.pop();
            }
        }
    }

    #sealPacket(state: Peer, local: Progress): Uint8Array | undefined {
        for (let offset = 0; offset < this.#members.length; offset++) {
            const index = (state.nextSeal + offset) % this.#members.length;
            if (state.sealed[index] >= local.sealed[index]) continue;
            const replica = this.#members[index];
            const watermark = this.#store.readSeal(replica);
            requireCondition(watermark?.replica === replica && watermark.timestamp === local.sealed[index],
                'Delta store is missing an advertised seal');
            if (state.received[index] < watermark.sequence) continue;
            const encoded = this.#codec.encode({ kind: 'seal', watermark });
            state.preferSeal = false;
            state.nextSeal = (index + 1) % this.#members.length;
            return encoded;
        }
    }
}
