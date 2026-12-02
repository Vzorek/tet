import { Reader, Writer } from './binary-values.js';
import { watermarkPolicy, type CommitPolicy } from './policy.js';
import { CompiledCodec, type CompiledCatalog } from './compiled.js';
import type { DeltaStore, Packet, Progress } from './protocol.js';
import { BinaryPacketCodec } from './binary-packets.js';
import { extendStableLedger, StableView, validateContribution, type StableEntry } from './stable.js';
import {
    JournalCapacityError, canonicalJson, compareId, compareOperations, compareText, idKey, requireCondition, validInteger,
    type Application, type EpochConfig, type ExecutionContext, type Json, type Operation, type OperationId, type Snapshot,
    type RetentionOptions, type SubmitOptions, type Watermark,
} from './types.js';

interface History<Payload extends Json> {
    operations: Map<string, Operation<Payload>>;
    firstReceived: Map<string, number>;
    watermarks: Map<string, Watermark>;
    committed: readonly OperationId[];
}

export class BayouReplica<State, Payload extends Json> implements DeltaStore {
    readonly #config: EpochConfig;
    readonly #configIdentity: string;
    readonly #members: ReadonlySet<string>;
    readonly #replica: string;
    readonly #application: Application<State, Payload>;
    readonly #policy: CommitPolicy;
    readonly #codec?: CompiledCodec;
    #packetCodec?: BinaryPacketCodec;
    readonly #retention?: RetentionOptions;
    #history: History<Payload> = { operations: new Map(), firstReceived: new Map(), watermarks: new Map(), committed: [] };
    #committedState: State;
    #state: State;
    #complete: readonly Operation<Payload>[] = [];
    #ledger = new Map<string, StableEntry>();
    #now = 0;
    #revision = 0;
    #writing = false;
    #journalFault = false;

    constructor(config: EpochConfig, replicaId: string, application: Application<State, Payload>, policy: CommitPolicy = watermarkPolicy, compiled?: CompiledCatalog, retention?: RetentionOptions) {
        this.#config = normalizedConfig(config);
        this.#configIdentity = canonicalJson(this.#config as unknown as Json);
        this.#members = new Set(this.#config.members);
        requireCondition(this.#members.has(replicaId), 'Unknown local replica');
        this.#replica = replicaId;
        this.#application = { ...application };
        this.#policy = policy;
        this.#codec = compiled === undefined ? undefined : new CompiledCodec(compiled);
        this.#committedState = structuredClone(application.initial);
        this.#state = structuredClone(this.#committedState);
        if (retention) {
            requireCondition([retention.maxOperations, retention.maxWatermarks, retention.maxCheckpointBytes,
                retention.maxRecordBytes ?? retention.maxCheckpointBytes].every(value => validInteger(value, 1) && value <= 0xffff_ffff), 'Invalid retention limits');
            requireCondition(!retention.journal || (typeof retention.journal.append === 'function' && typeof retention.journal.checkpoint === 'function'), 'Invalid replica journal');
            this.#retention = { ...retention };
            this.#checkCheckpointCapacity(this.#history);
        }
    }

    /** Complete retained history, including receipt times needed by the authority. */
    checkpoint(): Uint8Array {
        return this.#encodeCheckpoint(this.#history, this.#now, this.#revision);
    }

    saveCheckpoint(): void {
        this.#validateWritable();
        requireCondition(!!this.#retention?.journal, 'No writable replica journal');
        const record = this.checkpoint();
        this.#write(() => this.#retention!.journal!.checkpoint(record));
    }

    /** Start a pristine replica from a durable checkpoint and ordered suffix. */
    restore(checkpoint: Uint8Array | undefined, suffix: Iterable<Uint8Array>): void {
        this.#validateWritable();
        requireCondition(!!this.#retention && this.#now === 0 && this.#revision === 0 &&
            this.#history.operations.size === 0 && this.#history.watermarks.size === 0,
        'Recovery requires a pristine replica with retention configured');
        const original = this.#history;
        const state = this.#committedState;
        try {
            if (checkpoint) this.#recover(checkpoint, true);
            for (const record of suffix) this.#recover(record, false);
        } catch (error) {
            this.#history = original;
            this.#committedState = state;
            this.#state = state;
            this.#complete = [];
            this.#ledger = new Map();
            this.#revision = 0;
            this.#now = 0;
            throw error;
        }
    }

    view(): State {
        return structuredClone(this.#state);
    }

    stable(): StableView {
        return new StableView(this.#ledger.values());
    }

    snapshot(): Snapshot<Payload> {
        const snapshot = this.snapshotExpanded();
        return this.#codec ? this.#codec.encode(snapshot) : snapshot;
    }

    /** Full descriptors for inspection or communication with an unoptimized peer. */
    snapshotExpanded(): Snapshot<Payload> {
        return structuredClone({
            config: this.#config,
            operations: [...this.#history.operations.values()].sort(compareOperations),
            watermarks: [...this.#history.watermarks.values()].sort((a, b) => compareText(a.replica, b.replica) || a.timestamp - b.timestamp),
            committed: this.#history.committed,
        });
    }

    configuration(): EpochConfig {
        return structuredClone(this.#config);
    }

    configurePacketBudget(maxPacketBytes: number): void {
        this.#validateWritable();
        const codec = new BinaryPacketCodec(this.#config, maxPacketBytes);
        for (const operation of this.#history.operations.values()) {
            codec.encode({ kind: 'operation', operation: this.#codec?.encodeOperation(operation) ?? operation });
        }
        this.#packetCodec = codec;
    }

    /** Streaming transport interface; a device store can read these records from flash. */
    progress(): Progress {
        const received = this.#config.members.map(replica => {
            let sequence = 0;
            while (this.#history.operations.has(idKey({ replica, sequence: sequence + 1 }))) sequence++;
            return sequence;
        });
        return { received, committed: this.#history.committed.length,
            sealed: this.#config.members.map(replica => this.readSeal(replica)?.timestamp ?? 0) };
    }

    readOperation(id: OperationId): Operation<Payload> | undefined {
        const operation = this.#history.operations.get(idKey(id));
        if (!operation) return undefined;
        const copy = structuredClone(operation);
        return this.#codec ? this.#codec.encodeOperation(copy) : copy;
    }

    readCommitted(index: number): Operation<Payload> | undefined {
        const id = this.#history.committed[index];
        return id ? this.readOperation(id) : undefined;
    }

    readCommittedId(index: number): OperationId | undefined {
        const id = this.#history.committed[index];
        return id ? { ...id } : undefined;
    }

    readSeal(replica: string): Watermark | undefined {
        let latest: Watermark | undefined;
        for (const seal of this.#history.watermarks.values()) {
            if (seal.replica === replica && (!latest || seal.timestamp > latest.timestamp)) latest = seal;
        }
        return latest ? { ...latest } : undefined;
    }

    /** Complete records only. Future commitment hints are dropped, not queued. */
    applyPacket(packet: Packet, now: number): void {
        if (packet.kind === 'progress') return;
        this.#validateTime(now);
        const staged = this.#stage();
        if (packet.kind === 'operation') {
            const copy = structuredClone(packet.operation) as Operation<Payload>;
            requireCondition(copy.stableRef === undefined || this.#codec !== undefined, 'Operation requires the generated contribution table');
            const operation = copy.stableRef === undefined ? copy : this.#codec!.decodeOperation(copy);
            requireCondition(operation.id.replica !== this.#replica || staged.operations.has(idKey(operation.id)), 'Unrecognized operation from local origin');
            this.#addOperation(staged, operation, now);
        } else if (packet.kind === 'seal') {
            const seal = packet.watermark;
            if (seal.replica === this.#replica) {
                const own = staged.watermarks.get(watermarkKey(seal));
                requireCondition(own?.sequence === seal.sequence, 'Unrecognized watermark from local origin');
            }
            this.#addWatermark(staged, structuredClone(seal));
        } else {
            requireCondition(validInteger(packet.start) && packet.ids.length > 0, 'Invalid committed position');
            if (packet.start > staged.committed.length) return;
            const prefix = [...staged.committed];
            const complete = new Set(this.#complete.map(operation => idKey(operation.id)));
            for (let offset = 0; offset < packet.ids.length; offset++) {
                const position = packet.start + offset;
                const id = packet.ids[offset];
                this.#validateId(id);
                if (position < prefix.length) {
                    requireCondition(idKey(prefix[position]) === idKey(id), 'Divergent committed prefix');
                } else {
                    requireCondition(this.#replica !== this.#config.authority, 'Remote extension of authority prefix');
                    if (!complete.has(idKey(id))) break;
                    prefix.push(structuredClone(id));
                }
            }
            staged.committed = prefix;
        }
        this.#publish(staged, now);
    }

    submit(payload: Payload, now: number, options: SubmitOptions = {}): Operation<Payload> {
        this.#validateTime(now);
        const frontier = new Map<string, OperationId>();
        let timestamp = this.#latestOwnWatermark()?.timestamp ?? 0;
        for (const operation of this.#complete) {
            timestamp = Math.max(timestamp, operation.timestamp);
            const previous = frontier.get(operation.id.replica);
            if (!previous || operation.id.sequence > previous.sequence) frontier.set(operation.id.replica, operation.id);
        }
        const sequence = (frontier.get(this.#replica)?.sequence ?? 0) + 1;
        const dependencies = new Map([...frontier.values()].map(id => [idKey(id), id]));
        const complete = new Set(this.#complete.map(operation => idKey(operation.id)));
        for (const id of options.dependencies ?? []) {
            this.#validateId(id);
            requireCondition(complete.has(idKey(id)), 'Local dependency is incomplete');
            dependencies.set(idKey(id), id);
        }
        const operation = {
            id: { replica: this.#replica, sequence },
            timestamp: timestamp + 1,
            dependencies: [...dependencies.values()].sort(compareId),
            payload,
            ...(options.stable === undefined ? {} : { stable: options.stable }),
        };
        const staged = this.#stage();
        this.#addOperation(staged, operation, now);
        this.#publish(staged, now);
        return structuredClone(staged.operations.get(idKey(operation.id))!);
    }

    /** Promise that any future operation from this replica has timestamp greater than timestamp. */
    seal(timestamp: number): Watermark {
        this.#validateWritable();
        const previous = this.#latestOwnWatermark();
        const latest = this.#complete.filter(operation => operation.id.replica === this.#replica).at(-1);
        requireCondition(validInteger(timestamp) && timestamp <= 0xffff_ffff && timestamp >= Math.max(previous?.timestamp ?? 0, latest?.timestamp ?? 0), 'Watermark precedes sealed history or exceeds u32');
        const watermark = { replica: this.#replica, sequence: latest?.id.sequence ?? 0, timestamp };
        const staged = this.#stage();
        this.#addWatermark(staged, watermark);
        this.#publish(staged, this.#now);
        return { ...watermark };
    }

    /** Full-history exchange assumes trusted epoch members and supports forwarding the authority's prefix. */
    receive(snapshot: Snapshot<Payload>, now: number): void {
        this.#validateTime(now);
        let incoming = structuredClone(snapshot);
        requireCondition(Array.isArray(incoming.operations), 'Malformed snapshot');
        if (incoming.compilation !== undefined) {
            requireCondition(this.#codec !== undefined, 'Compiled snapshot requires the matching generated build');
            incoming = this.#codec.decode(incoming);
        }
        requireCondition(canonicalJson(normalizedConfig(incoming.config) as unknown as Json) === this.#configIdentity, 'Epoch configuration mismatch');
        requireCondition(Array.isArray(incoming.operations) && Array.isArray(incoming.watermarks) && Array.isArray(incoming.committed), 'Malformed snapshot');
        const staged = this.#stage();
        for (const operation of incoming.operations) {
            const existing = staged.operations.has(idKey(operation.id));
            requireCondition(operation.id.replica !== this.#replica || existing, 'Unrecognized operation from local origin');
            this.#addOperation(staged, operation, now);
        }
        for (const watermark of incoming.watermarks) {
            if (watermark.replica === this.#replica) {
                const local = staged.watermarks.get(watermarkKey(watermark));
                requireCondition(!!local && watermark.sequence === local.sequence, 'Unrecognized watermark from local origin');
            }
            this.#addWatermark(staged, watermark);
        }
        const shared = Math.min(staged.committed.length, incoming.committed.length);
        for (let index = 0; index < shared; index++) {
            this.#validateId(incoming.committed[index]);
            requireCondition(idKey(staged.committed[index]) === idKey(incoming.committed[index]), 'Divergent committed prefix');
        }
        if (incoming.committed.length > staged.committed.length) {
            requireCondition(this.#replica !== this.#config.authority, 'Remote extension of authority prefix');
            staged.committed = incoming.committed;
        }
        this.#publish(staged, now);
    }

    /** The authority appends selected operations in tentative order, closing dependencies first. */
    commit(now: number): readonly OperationId[] {
        this.#validateTime(now);
        requireCondition(this.#replica === this.#config.authority, 'Only the epoch authority can commit');
        const staged = this.#stage();
        const committed = new Set(staged.committed.map(idKey));
        const candidates = this.#complete.filter(operation => !committed.has(idKey(operation.id)));
        const complete = new Set(this.#complete.map(operation => idKey(operation.id)));
        const completeWatermarks = new Map<string, Watermark>();
        for (const watermark of staged.watermarks.values()) {
            const previous = completeWatermarks.get(watermark.replica);
            const end = { replica: watermark.replica, sequence: watermark.sequence };
            if ((watermark.sequence === 0 || complete.has(idKey(end))) && (!previous || watermark.timestamp > previous.timestamp)) {
                completeWatermarks.set(watermark.replica, watermark);
            }
        }
        const selected = this.#policy(structuredClone({
            now,
            members: this.#config.members,
            completeWatermarks: [...completeWatermarks.values()].sort((a, b) => compareText(a.replica, b.replica)),
            candidates: candidates.map(operation => ({ id: operation.id, timestamp: operation.timestamp, firstReceivedAt: staged.firstReceived.get(idKey(operation.id))! })),
        }));
        requireCondition(Array.isArray(selected), 'Invalid commit policy selection');
        const available = new Set(candidates.map(operation => idKey(operation.id)));
        const intended = new Set<string>();
        for (const id of selected) {
            this.#validateId(id);
            const key = idKey(id);
            requireCondition(available.has(key), 'Commit policy selected an unavailable operation');
            intended.add(key);
        }
        const appended: OperationId[] = [];
        for (const operation of candidates) {
            const key = idKey(operation.id);
            if (!intended.has(key) || !operation.dependencies.every(id => committed.has(idKey(id)))) continue;
            appended.push(operation.id);
            committed.add(key);
        }
        staged.committed = [...staged.committed, ...appended];
        this.#publish(staged, now);
        return structuredClone(appended);
    }

    #latestOwnWatermark(): Watermark | undefined {
        let latest: Watermark | undefined;
        for (const watermark of this.#history.watermarks.values()) {
            if (watermark.replica === this.#replica && (!latest || watermark.timestamp > latest.timestamp)) latest = watermark;
        }
        return latest;
    }

    #validateWritable(): void {
        requireCondition(!this.#writing, 'Cannot mutate a replica while writing its journal');
        requireCondition(!this.#journalFault, 'Replica journal fault requires a fresh replica and recovery');
    }

    #validateTime(now: number): void {
        this.#validateWritable();
        requireCondition(validInteger(now) && (!this.#retention || now <= 0xffff_ffff) && now >= this.#now, 'Time must be a nondecreasing nonnegative integer');
    }

    #validateId(id: OperationId): void {
        requireCondition(!!id && Object.keys(id).sort().join(',') === 'replica,sequence' && this.#members.has(id.replica) &&
            validInteger(id.sequence, 1) && id.sequence <= 0xffff_ffff, 'Invalid operation identity');
    }

    #stage(): History<Payload> {
        return {
            operations: new Map(this.#history.operations), firstReceived: new Map(this.#history.firstReceived),
            watermarks: new Map(this.#history.watermarks), committed: this.#history.committed,
        };
    }

    #addOperation(staged: History<Payload>, operation: Operation<Payload>, now: number): void {
        requireCondition(!Object.hasOwn(operation, 'stableRef'), 'Unresolved compiled contribution');
        this.#validateId(operation.id);
        requireCondition(validInteger(operation.timestamp, 1) && operation.timestamp <= 0xffff_ffff && Array.isArray(operation.dependencies), 'Invalid operation timestamp or dependencies');
        const dependencies = new Set<string>();
        for (const id of operation.dependencies) {
            this.#validateId(id);
            const key = idKey(id);
            requireCondition(!dependencies.has(key) && (id.replica !== operation.id.replica || id.sequence < operation.id.sequence), 'Invalid causal dependency');
            dependencies.add(key);
        }
        const { replica, sequence } = operation.id;
        requireCondition(sequence === 1 || dependencies.has(idKey({ replica, sequence: sequence - 1 })), 'Missing origin predecessor');
        if (operation.stable !== undefined) {
            validateContribution(operation.stable, dependencies, id => this.#validateId(id));
            this.#validateTarget(operation.stable.target, operation.stable.join.kind);
            const { authorization } = operation.stable;
            if (authorization.kind === 'stable' && authorization.when) {
                this.#validateTarget(authorization.when.target, authorization.when.threshold.kind);
            }
        }
        const normalized = { ...operation, dependencies: [...operation.dependencies].sort(compareId) };
        this.#packetCodec?.encode({ kind: 'operation', operation: this.#codec?.encodeOperation(normalized) ?? normalized });
        const identity = canonicalJson(normalized as unknown as Json);
        const key = idKey(operation.id);
        const existing = staged.operations.get(key);
        if (existing) {
            requireCondition(canonicalJson(existing as unknown as Json) === identity, 'Conflicting operation identity');
            return;
        }
        if (this.#retention) {
            requireCondition(staged.operations.size < this.#retention.maxOperations, 'Retention operation limit reached');
        }
        // Keep the canonical representation so handlers cannot observe differences that
        // duplicate detection ignores, such as object insertion order or negative zero.
        staged.operations.set(key, JSON.parse(identity) as Operation<Payload>);
        staged.firstReceived.set(key, now);
    }

    #validateTarget(target: string, kind: string): void {
        const targets = this.#config.stableTargets!;
        requireCondition(Object.hasOwn(targets, target) && targets[target] === kind, 'Unknown or conflicting stable lattice target');
    }

    #addWatermark(staged: History<Payload>, watermark: Watermark): void {
        requireCondition(!!watermark && Object.keys(watermark).sort().join(',') === 'replica,sequence,timestamp' &&
            this.#members.has(watermark.replica) && validInteger(watermark.timestamp) && watermark.timestamp <= 0xffff_ffff &&
            validInteger(watermark.sequence) && watermark.sequence <= 0xffff_ffff, 'Invalid watermark');
        for (const previous of staged.watermarks.values()) {
            if (previous.replica !== watermark.replica) continue;
            const byTime = watermark.timestamp - previous.timestamp;
            const bySequence = watermark.sequence - previous.sequence;
            requireCondition(byTime === 0 ? bySequence === 0 : byTime * bySequence >= 0, 'Conflicting origin watermarks');
        }
        for (const operation of staged.operations.values()) {
            validateWatermarkForOperation(watermark, operation);
        }
        const key = watermarkKey(watermark);
        if (staged.watermarks.has(key)) return;
        requireCondition(!this.#retention || staged.watermarks.size < this.#retention.maxWatermarks, 'Retention watermark limit reached');
        staged.watermarks.set(key, watermark);
    }

    #publish(staged: History<Payload>, now: number, recoveredRevision?: number): void {
        if (this.#retention) this.#checkCheckpointCapacity(staged);
        const ordered = [...staged.operations.values()].sort(compareOperations);
        const complete = new Map<string, Operation<Payload>>();
        for (const operation of ordered) {
            for (const watermark of staged.watermarks.values()) validateWatermarkForOperation(watermark, operation);
            let ready = true;
            for (const dependency of operation.dependencies) {
                const key = idKey(dependency);
                const known = staged.operations.get(key);
                requireCondition(!known || known.timestamp < operation.timestamp, 'Dependency timestamp does not precede operation');
                if (!complete.has(key)) ready = false;
            }
            if (ready) complete.set(idKey(operation.id), operation);
        }
        const committed = new Set<string>();
        let committedState = this.#committedState;
        let greatestCommitted: Operation<Payload> | undefined;
        for (const [index, id] of staged.committed.entries()) {
            this.#validateId(id);
            const key = idKey(id);
            const operation = complete.get(key);
            requireCondition(!!operation && !committed.has(key) && operation.dependencies.every(dep => committed.has(idKey(dep))), 'Incomplete or invalid committed prefix');
            const late = !!greatestCommitted && compareOperations(operation, greatestCommitted) < 0;
            if (index >= this.#history.committed.length) {
                committedState = this.#execute(committedState, operation, late);
            }
            if (!late) greatestCommitted = operation;
            committed.add(key);
        }
        let state = committedState;
        for (const [key, operation] of complete) {
            const late = !!greatestCommitted && compareOperations(operation, greatestCommitted) < 0;
            if (!committed.has(key)) state = this.#execute(state, operation, late);
        }
        const ledger = new Map(this.#ledger);
        extendStableLedger(ledger, [...complete.values()]);
        const revision = recoveredRevision ?? this.#persist(staged, now);
        this.#committedState = committedState;
        this.#state = state;
        this.#history = staged;
        this.#complete = [...complete.values()];
        this.#ledger = ledger;
        this.#now = now;
        this.#revision = revision;
    }

    #encodeCheckpoint(history: History<Payload>, now: number, revision: number, committed = history.committed): Uint8Array {
        requireCondition(!!this.#retention, 'Replica retention is not configured');
        const operations = [...history.operations.values()].sort(compareOperations)
            .map(operation => [history.firstReceived.get(idKey(operation.id)), operation]);
        return this.#encodeRecord(this.#retention.maxCheckpointBytes, [0, revision, now, operations,
            [...history.watermarks.values()], committed]);
    }

    #checkCheckpointCapacity(history: History<Payload>): void {
        // Reserve space for every admitted ID to become committed and for both
        // counters to grow without requiring another operation admission.
        const committed = [...history.operations.values()].map(operation => operation.id);
        this.#encodeCheckpoint(history, 0xffff_ffff, 0xffff_ffff, committed);
    }

    #encodeRecord(limit: number, data: unknown): Uint8Array {
        const writer = new Writer(limit);
        writer.u8(1);
        writer.value(this.#config as unknown as Json);
        writer.string(this.#replica);
        writer.value(data as Json);
        return writer.finish();
    }

    #persist(staged: History<Payload>, now: number): number {
        if (!this.#retention) return this.#revision;
        const operations = [...staged.operations.entries()].filter(([key]) => !this.#history.operations.has(key)).map(([, operation]) => operation);
        const seals = [...staged.watermarks.entries()].filter(([key]) => !this.#history.watermarks.has(key)).map(([, seal]) => seal);
        const commits = staged.committed.slice(this.#history.committed.length);
        const changed = operations.length + seals.length + commits.length > 0;
        const revision = this.#revision + Number(changed);
        requireCondition(revision <= 0xffff_ffff, 'Retention journal revision limit reached');
        const journal = this.#retention.journal;
        if (changed && journal) {
            const record = this.#encodeRecord(this.#retention.maxRecordBytes ?? this.#retention.maxCheckpointBytes,
                [1, revision, now, operations, seals, commits]);
            this.#write(() => journal.append(record));
        }
        return revision;
    }

    #write(write: () => void): void {
        this.#writing = true;
        try {
            requireCondition(write() === undefined, 'Replica journal writes must complete synchronously');
        } catch (error) {
            // A write may have reached durable media before its caller saw an error.
            if (!(error instanceof JournalCapacityError)) this.#journalFault = true;
            throw error;
        } finally {
            this.#writing = false;
        }
    }

    #recover(record: Uint8Array, checkpoint: boolean): void {
        const limits = this.#retention!;
        const limit = checkpoint ? limits.maxCheckpointBytes : (limits.maxRecordBytes ?? limits.maxCheckpointBytes);
        requireCondition(record instanceof Uint8Array && record.length <= limit, 'Recovery record exceeds retention byte limit');
        const reader = new Reader(record);
        requireCondition(reader.u8() === 1 && canonicalJson(reader.value()) === this.#configIdentity && reader.string() === this.#replica,
            'Recovery record version, epoch configuration or replica mismatch');
        const data = reader.value();
        reader.done();
        requireCondition(Array.isArray(data) && data.length === 6, 'Malformed recovery record');
        const [kind, revision, now, operations, seals, commits] = data;
        requireCondition(kind === (checkpoint ? 0 : 1) && validInteger(revision) && revision <= 0xffff_ffff &&
            (checkpoint || revision === this.#revision + 1) && Array.isArray(operations) && Array.isArray(seals) && Array.isArray(commits),
        'Malformed or nonconsecutive recovery record');
        this.#validateTime(now);
        const staged = this.#stage();
        for (const entry of operations) {
            if (checkpoint) {
                requireCondition(Array.isArray(entry) && entry.length === 2 && validInteger(entry[0]) && entry[0] <= now, 'Invalid checkpoint receipt time');
                this.#addOperation(staged, entry[1] as Operation<Payload>, entry[0]);
            } else {
                this.#addOperation(staged, entry as Operation<Payload>, now);
            }
        }
        for (const seal of seals) this.#addWatermark(staged, seal as Watermark);
        staged.committed = [...staged.committed, ...commits as OperationId[]];
        this.#publish(staged, now, revision);
    }

    #execute(state: State, operation: Operation<Payload>, late: boolean): State {
        // Application handlers must be deterministic and side-effect-free, including on replay.
        const { check, apply, reconcile } = this.#application;
        const context: ExecutionContext = { operationId: operation.id, timestamp: operation.timestamp, late, ...(late ? { reason: 'late' } : {}) };
        const passes = !check || check(structuredClone(state), structuredClone(operation.payload), structuredClone(context));
        if (reconcile && (late || !passes)) {
            const rejected = late ? context : { ...context, reason: 'dependency-check' } as const;
            return structuredClone(reconcile(structuredClone(state), structuredClone(operation.payload), structuredClone(rejected)));
        }
        if (!passes) return state;
        return structuredClone(apply(structuredClone(state), structuredClone(operation.payload), structuredClone(context)));
    }
}

function normalizedConfig(config: EpochConfig): EpochConfig {
    requireCondition(typeof config?.epoch === 'string' && config.epoch.length > 0 && Array.isArray(config.members), 'Invalid epoch configuration');
    const members = [...new Set(config.members)].sort(compareText);
    requireCondition(members.length === config.members.length && members.every(member => typeof member === 'string' && member.length > 0) && members.includes(config.authority), 'Invalid epoch membership or authority');
    const targets = config.stableTargets ?? {};
    requireCondition(typeof targets === 'object' && targets !== null && Object.getPrototypeOf(targets) === Object.prototype, 'Invalid stable target definitions');
    const stableTargets = Object.fromEntries(Object.entries(targets).map(([target, kind]) => {
        requireCondition(target.length > 0 && (kind === 'flag' || kind === 'set' || kind === 'max' || kind === 'counter'), 'Invalid stable target definition');
        return [target, kind];
    }));
    return { epoch: config.epoch, members, authority: config.authority, stableTargets };
}

function watermarkKey(watermark: Watermark): string {
    return JSON.stringify([watermark.replica, watermark.timestamp]);
}

function validateWatermarkForOperation(watermark: Watermark, operation: Operation<Json>): void {
    if (watermark.replica !== operation.id.replica) return;
    requireCondition((operation.id.sequence <= watermark.sequence) === (operation.timestamp <= watermark.timestamp), 'Operation violates origin watermark');
}

