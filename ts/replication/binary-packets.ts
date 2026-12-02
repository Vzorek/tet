import { Reader, Writer } from './binary-values.js';
import type { Packet, Progress } from './protocol.js';
import { requireCondition, type EpochConfig, type Json, type Operation, type OperationId, type StableContribution } from './types.js';

const U32_MAX = 0xffff_ffff;
const baseTag = 0xb0; // Protocol version 1; low two bits select a complete record kind.

export class PacketTooLargeError extends Error {
    constructor() { super('Record exceeds the packet budget; fragmentation is not supported'); }
}

function uint(value: number): number {
    requireCondition(Number.isInteger(value) && value >= 0 && value <= U32_MAX, 'Protocol integer exceeds u32 range');
    return value;
}

/** Frames are scoped by the existing game/run envelope, not a new negotiated session. */
export class BinaryPacketCodec {
    readonly members: readonly string[];
    readonly #memberIndex: ReadonlyMap<string, number>;

    constructor(config: EpochConfig, readonly maxPacketBytes: number) {
        requireCondition(Number.isInteger(maxPacketBytes) && maxPacketBytes >= 8 && maxPacketBytes <= 1447, 'Invalid packet budget');
        this.members = [...config.members].sort();
        requireCondition(this.members.length > 0 && this.members.length <= 32 &&
            new Set(this.members).size === this.members.length, 'Binary protocol supports at most 32 distinct epoch members');
        this.#memberIndex = new Map(this.members.map((member, index) => [member, index]));
    }

    encode(packet: Packet): Uint8Array {
        const writer = new Writer(this.maxPacketBytes);
        const number = (value: number) => writer.varuint(uint(value));
        const origin = (replica: string) => {
            const index = this.#memberIndex.get(replica);
            requireCondition(index !== undefined, 'Unknown epoch member');
            number(index);
        };
        const id = (value: OperationId) => {
            requireCondition(Object.keys(value).sort().join(',') === 'replica,sequence', 'Noncanonical operation identity');
            origin(value.replica);
            requireCondition(value.sequence > 0, 'Invalid operation sequence');
            number(value.sequence);
        };
        try {
            switch (packet.kind) {
                case 'progress':
                    writer.u8(baseTag);
                    this.validateProgress(packet.progress);
                    number(packet.progress.committed);
                    for (let index = 0; index < this.members.length; index++) {
                        number(packet.progress.received[index]);
                        number(packet.progress.sealed[index]);
                    }
                    break;
                case 'operation': {
                    writer.u8(baseTag + 1);
                    const { id: operationId, timestamp, dependencies, payload, stable, stableRef, ...extra } = packet.operation;
                    id(operationId);
                    requireCondition(timestamp > 0, 'Invalid operation timestamp');
                    number(timestamp);
                    number(dependencies.length);
                    for (const dependency of dependencies) id(dependency);
                    writer.value(payload);
                    requireCondition(stable === undefined || stableRef === undefined, 'Ambiguous permanent contribution');
                    const extraFields = Object.keys(extra).length > 0;
                    const mode = stable !== undefined ? 3 : typeof stableRef === 'number' ? 1 : stableRef !== undefined ? 2 : 0;
                    writer.u8(mode | (extraFields ? 0x80 : 0));
                    if (mode === 1) number(stableRef as number);
                    if (mode === 2) {
                        const reference = stableRef as { index: number; authorization: StableContribution['authorization'] };
                        requireCondition(Object.keys(reference).sort().join(',') === 'authorization,index', 'Malformed permanent reference');
                        number(reference.index);
                        this.writeAuthorization(writer, reference.authorization, id, number);
                    }
                    if (mode === 3) writer.value(stable as unknown as Json);
                    if (extraFields) writer.value(extra as Json);
                    break;
                }
                case 'commit':
                    writer.u8(baseTag + 2);
                    number(packet.start);
                    requireCondition(packet.ids.length > 0 && packet.ids.length <= 16, 'Invalid commit batch length');
                    number(packet.ids.length);
                    requireCondition(packet.start + packet.ids.length <= U32_MAX, 'Commit position exceeds u32 range');
                    for (const operationId of packet.ids) id(operationId);
                    break;
                case 'seal':
                    requireCondition(Object.keys(packet.watermark).sort().join(',') === 'replica,sequence,timestamp', 'Noncanonical seal');
                    writer.u8(baseTag + 3);
                    origin(packet.watermark.replica);
                    number(packet.watermark.sequence);
                    number(packet.watermark.timestamp);
                    break;
                default: throw new Error('Unsupported binary packet');
            }
            return writer.finish();
        } catch (error) {
            if (error instanceof Error && error.message === 'Binary output exceeds byte limit') throw new PacketTooLargeError();
            throw error;
        }
    }

    decode(bytes: Uint8Array): Packet {
        if (bytes.byteLength > this.maxPacketBytes) throw new PacketTooLargeError();
        const reader = new Reader(bytes);
        const number = () => uint(reader.varuint());
        const origin = () => {
            const index = number();
            requireCondition(index < this.members.length, 'Unknown epoch member index');
            return this.members[index];
        };
        const id = (): OperationId => {
            const replica = origin();
            const sequence = number();
            requireCondition(sequence > 0, 'Invalid operation sequence');
            return { replica, sequence };
        };
        let packet: Packet;
        switch (reader.u8()) {
            case baseTag: {
                const committed = number();
                const received: number[] = [];
                const sealed: number[] = [];
                for (let index = 0; index < this.members.length; index++) {
                    received.push(number());
                    sealed.push(number());
                }
                packet = { kind: 'progress', progress: { committed, received, sealed } };
                break;
            }
            case baseTag + 1: {
                const operationId = id();
                const timestamp = number();
                requireCondition(timestamp > 0, 'Invalid operation timestamp');
                const count = number();
                requireCondition(count <= bytes.byteLength / 2, 'Invalid dependency count');
                const dependencies: OperationId[] = [];
                for (let index = 0; index < count; index++) dependencies.push(id());
                const payload = reader.value();
                const flags = reader.u8();
                requireCondition((flags & 0x7c) === 0, 'Unsupported operation flags');
                const operation: { id: OperationId; timestamp: number; dependencies: OperationId[]; payload: Json;
                    stable?: StableContribution; stableRef?: Operation<Json>['stableRef'] } = { id: operationId, timestamp, dependencies, payload };
                switch (flags & 3) {
                    case 1: operation.stableRef = number(); break;
                    case 2: operation.stableRef = { index: number(), authorization: this.readAuthorization(reader, id, number, bytes.byteLength) }; break;
                    case 3: operation.stable = reader.value() as unknown as StableContribution; break;
                }
                const extra = flags & 0x80 ? reader.value() : {};
                requireCondition(extra !== null && typeof extra === 'object' && !Array.isArray(extra), 'Invalid operation extensions');
                for (const key of Object.keys(extra)) {
                    requireCondition(!['id', 'timestamp', 'dependencies', 'payload', 'stable', 'stableRef'].includes(key), 'Extension shadows operation field');
                }
                packet = { kind: 'operation', operation: { ...extra, ...operation } };
                break;
            }
            case baseTag + 2: {
                const start = number();
                const count = number();
                requireCondition(count > 0 && count <= 16 && start + count <= U32_MAX, 'Invalid commit batch length');
                const ids: OperationId[] = [];
                for (let index = 0; index < count; index++) ids.push(id());
                packet = { kind: 'commit', start, ids };
                break;
            }
            case baseTag + 3:
                packet = { kind: 'seal', watermark: { replica: origin(), sequence: number(), timestamp: number() } };
                break;
            default: throw new Error('Unsupported binary packet version/type');
        }
        reader.done();
        return packet;
    }

    private validateProgress(progress: Progress): void {
        requireCondition(progress.received.length === this.members.length && progress.sealed.length === this.members.length, 'Progress must cover epoch membership');
        uint(progress.committed);
        for (const value of [...progress.received, ...progress.sealed]) uint(value);
    }

    private writeAuthorization(writer: Writer, authorization: StableContribution['authorization'], id: (value: OperationId) => void, number: (value: number) => void): void {
        if (authorization.kind === 'unconditional') {
            requireCondition(Object.keys(authorization).length === 1, 'Invalid unconditional authorization');
            writer.u8(0);
            return;
        }
        requireCondition(authorization.kind === 'stable', 'Unknown permanent authorization');
        const { kind: _kind, requires, when, ...extra } = authorization;
        const extras = Object.keys(extra).length > 0;
        writer.u8(1 | (when ? 2 : 0) | (extras ? 4 : 0));
        number(requires.length);
        for (const required of requires) id(required);
        if (when) writer.value(when as unknown as Json);
        if (extras) writer.value(extra);
    }

    private readAuthorization(reader: Reader, id: () => OperationId, number: () => number, maxBytes: number): StableContribution['authorization'] {
        const flags = reader.u8();
        if (flags === 0) return { kind: 'unconditional' };
        requireCondition((flags & 0xf8) === 0 && (flags & 1) === 1, 'Invalid permanent authorization flags');
        const count = number();
        requireCondition(count <= maxBytes / 2, 'Invalid prerequisite count');
        const requires: OperationId[] = [];
        for (let index = 0; index < count; index++) requires.push(id());
        const when = flags & 2 ? reader.value() : undefined;
        const extra = flags & 4 ? reader.value() : {};
        requireCondition(extra !== null && typeof extra === 'object' && !Array.isArray(extra), 'Invalid authorization extensions');
        requireCondition(!['kind', 'requires', 'when'].some(key => Object.hasOwn(extra, key)), 'Extension shadows authorization');
        return { ...extra, kind: 'stable', requires, ...(when === undefined ? {} : { when }) } as StableContribution['authorization'];
    }
}
