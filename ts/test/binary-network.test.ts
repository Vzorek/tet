import assert from 'node:assert/strict';
import test from 'node:test';
import { BayouReplica, DeltaScheduler, createCompiledCatalog, timeoutPolicy, type StableContribution } from '../replication/index.js';

for (let seed = 1; seed <= 3; seed++) {
    test(`binary deltas heal partitions, loss, reordered ACKs and duplicate records (seed ${seed})`, () => {
        const members = ['a', 'b', 'c'];
        const config = { epoch: `binary-${seed}`, members, authority: 'a', stableTargets: { count: 'counter' } } as const;
        const contribution: StableContribution = { target: 'count', join: { kind: 'counter', value: 1 }, authorization: { kind: 'unconditional' } };
        const catalog = createCompiledCatalog([contribution]);
        const replicas = members.map(member => new BayouReplica(config, member, {
            initial: '', apply: (state: string, value: string) => state + value,
            reconcile: (state: string, value: string) => state + `(${value})`,
        }, timeoutPolicy(12), catalog));
        const schedulers = replicas.map(replica => new DeltaScheduler(replica, {
            maxPacketBytes: 64, minSendIntervalMs: 1, jitterMs: 0, heartbeatMs: 20, maxPeers: 2,
        }));
        for (const [index, replica] of replicas.entries()) {
            for (let sequence = 0; sequence < 5; sequence++) replica.submit(`${members[index]}${sequence}`, 0, { stable: contribution });
        }
        let rng = seed;
        const random = () => { rng = (Math.imul(rng, 1664525) + 1013904223) >>> 0; return rng; };
        const delayed: { from: number; to: number; bytes: Uint8Array }[] = [];
        for (let now = 1; now < 900; now++) {
            for (let from = 0; from < members.length; from++) {
                const to = (from + 1 + (now % 2)) % members.length;
                const bytes = schedulers[from].poll(members[to], now);
                if (!bytes) continue;
                assert.ok(bytes.length <= 64);
                if (now < 40 && (from === 2 || to === 2)) continue;
                if (now < 180 && random() % 3 === 0) continue;
                if (now < 180 && random() % 4 === 0 && delayed.length < 8) {
                    delayed.push({ from, to, bytes });
                    continue;
                }
                schedulers[to].receive(members[from], bytes, now);
                if (now < 180 && random() % 4 === 0) schedulers[to].receive(members[from], bytes, now);
            }
            if (delayed.length && (now > 180 || random() % 2 === 0)) {
                const message = delayed.pop()!;
                schedulers[message.to].receive(members[message.from], message.bytes, now);
            }
            replicas[0].commit(now);
        }
        const expected = replicas[0].snapshotExpanded();
        assert.equal(expected.committed.length, 15);
        for (const [index, replica] of replicas.entries()) {
            assert.deepEqual(replica.snapshotExpanded(), expected);
            assert.equal(replica.view(), replicas[0].view());
            assert.equal(replica.stable().counter('count'), 15n);
            assert.ok(schedulers[index].retainedPeerCounterBytes <= 2 * members.length * 2 * 4);
        }
    });
}
