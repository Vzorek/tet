import assert from 'node:assert/strict';
import test from 'node:test';
import {
    BayouReplica, watermarkThenTimeoutPolicy,
    type Application, type EpochConfig, type Snapshot, type StableContribution,
} from '../replication/index.js';

const members = ['a', 'b', 'c', 'd'];
const timeout = 9;
const contribution: StableContribution = {
    target: 'count', join: { kind: 'counter', value: 1 }, authorization: { kind: 'unconditional' },
};

// Both normal execution and reconciliation preserve execution order in the view.
const application: Application<string, number> = {
    initial: '',
    check: (state, payload) => (state.length + payload) % 4 !== 0,
    apply: (state, payload) => `${state}+${payload}`,
    reconcile: (state, payload, context) => `${state}${context.late ? '!' : '?'}${payload}`,
};

function randomSource(seed: number): (limit: number) => number {
    let state = seed;
    return limit => {
        state = (Math.imul(state, 1664525) + 1013904223) >>> 0;
        return (state >>> 8) % limit;
    };
}

for (let seed = 1; seed <= 20; seed++) {
    test(`sparse snapshot exchange converges after the network heals (seed ${seed})`, () => {
        const random = randomSource(seed);
        const config: EpochConfig = { epoch: String(seed), members, authority: 'a', stableTargets: { count: 'counter' } };
        const replicas = members.map(member => new BayouReplica(config, member, application, watermarkThenTimeoutPolicy(timeout)));
        const [authority, isolated] = replicas;

        // Commit across the partition on timeout, then deliver a late origin's
        // second operation first. The gap must hide it from both application views.
        authority.seal(5);
        const first = authority.submit(1, 0, { stable: contribution });
        isolated.submit(2, 0, { stable: contribution });
        const second = isolated.submit(3, 0, { stable: contribution });
        assert.deepEqual(authority.commit(timeout - 1), []);
        assert.deepEqual(authority.commit(timeout), [first.id]);
        const stale = isolated.snapshot();
        authority.receive({ ...stale, operations: [second] }, timeout + 1);
        assert.equal(authority.view(), '+1');
        assert.equal(authority.stable().counter('count'), 1n);
        authority.receive(stale, timeout + 2);
        assert.equal(authority.view(), '+1!2!3');
        const messages: Snapshot<number>[] = [stale, authority.snapshot()];

        const firstStep = timeout + 3;
        const end = firstStep + 100;
        for (let now = firstStep; now < end; now++) {
            const replica = replicas[random(replicas.length)];
            const before = replica.stable().counter('count');
            switch (random(5)) {
                case 0:
                    replica.submit(random(10), now, { stable: contribution });
                    break;
                case 1:
                    replica.seal(now + 100);
                    break;
                case 2: {
                    const snapshot = messages[random(messages.length)];
                    const delivery = random(2) === 0 ? snapshot : {
                        ...snapshot,
                        operations: snapshot.operations.filter(() => random(3) === 0),
                        watermarks: snapshot.watermarks.filter(() => random(3) === 0),
                        committed: [],
                    };
                    replica.receive(delivery, now);
                    if (random(2) === 0) replica.receive(delivery, now);
                    break;
                }
                case 3:
                    authority.commit(now);
                    break;
                case 4:
                    messages.push(replica.snapshot());
                    break;
            }
            assert.ok(replica.stable().counter('count') >= before, 'a visible contribution survives subsequent deliveries');
        }

        // A complete set of seals lets the authority commit freshly received
        // operations in this same tick, before their timeout elapses.
        const followers = replicas.slice(1);
        for (const replica of replicas) replica.seal(1_000);
        for (const replica of followers) authority.receive(replica.snapshot(), end);
        authority.commit(end);
        const final = authority.snapshot();
        assert.equal(final.committed.length, final.operations.length);
        assert.equal(authority.stable().counter('count'), BigInt(final.operations.length));
        assert.ok(authority.view().includes('!'), 'late reconciliation is retained in the final view');
        for (const replica of followers) {
            replica.receive(final, end);
            assert.deepEqual(replica.snapshot(), final);
            assert.equal(replica.view(), authority.view());
            assert.deepEqual(replica.stable().entries(), authority.stable().entries());
        }
    });
}
