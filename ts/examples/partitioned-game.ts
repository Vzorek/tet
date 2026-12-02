import assert from 'node:assert/strict';
import { BayouReplica, DeltaScheduler, watermarkThenTimeoutPolicy, type Application } from '../replication/index.js';
import { defineOperation, ledgerEffect, submitStable, thresholdPredicate } from '../semantics.js';
import { verify, type SemanticModel } from '../verification/index.js';

type Command = { kind: 'spend'; team: string; amount: number } | { kind: 'visit' | 'unlock' };
type Game = { resources: number; purchases: string[]; rejected: string[] };
const application: Application<Game, Command> = {
    initial: { resources: 1, purchases: [], rejected: [] },
    check: (state, command) => command.kind !== 'spend' || state.resources >= command.amount,
    apply: (state, command) => command.kind !== 'spend' ? state : {
        ...state, resources: state.resources - command.amount, purchases: [...state.purchases, command.team],
    },
    reconcile: (state, command) => command.kind !== 'spend' ? state : {
        ...state, rejected: [...state.rejected, command.team],
    },
};

// A visit is irrevocable independently of the resource economy. The positive
// visit threshold can authorize a permanent unlock while both writes are tentative.
const visit = defineOperation({
    name: 'visitCamp', requiresStable: true,
    effect: ledgerEffect('recordVisit', {
        target: 'visits', join: { kind: 'counter', value: 1 }, authorization: { kind: 'unconditional' },
    }),
});
const unlock = defineOperation({
    name: 'unlockFactory', requiresStable: true,
    predicate: thresholdPredicate('visitedCamp', { target: 'visits', threshold: { kind: 'counter', value: 1 } }),
    effect: ledgerEffect('openFactory', {
        target: 'factory', join: { kind: 'flag' }, authorization: { kind: 'unconditional' },
    }),
    verification: {
        property: 'predicate-monotonicity', predicate: { kind: 'ge', left: { kind: 'field', name: 'visits' }, right: { kind: 'int', value: 1 } },
        model: {
            fields: { visits: 'int' }, transitions: {},
            order: { kind: 'le', left: { kind: 'field', name: 'visits', scope: 'left' }, right: { kind: 'field', name: 'visits', scope: 'right' } },
        },
    },
});

const config = { epoch: 'outdoor-game-1', members: ['a', 'b'], authority: 'a',
    stableTargets: { visits: 'counter', factory: 'flag' } } as const;
const a = new BayouReplica(config, 'a', application, watermarkThenTimeoutPolicy(100));
const b = new BayouReplica(config, 'b', application);
// Test time is accelerated here; deployment defaults to one packet/second
// plus jitter, with a much slower heartbeat once peers are caught up.
const linkOptions = { maxPacketBytes: 192, minSendIntervalMs: 1, heartbeatMs: 1000, jitterMs: 0 };
const linkA = new DeltaScheduler(a, linkOptions);
const linkB = new DeltaScheduler(b, linkOptions);
let packets = 0;
let bytes = 0;
let largestPacket = 0;
function exchange(start: number, end: number): void {
    for (let now = start; now < end; now++) {
        const fromA = linkA.poll('b', now);
        if (fromA) {
            linkB.receive('a', fromA, now);
            packets++; bytes += fromA.length; largestPacket = Math.max(largestPacket, fromA.length);
        }
        const fromB = linkB.poll('a', now);
        if (fromB) {
            linkA.receive('b', fromB, now);
            packets++; bytes += fromB.length; largestPacket = Math.max(largestPacket, fromB.length);
        }
    }
}

// Partition: both teams can spend locally, accepting that the result is tentative.
a.submit({ kind: 'spend', team: 'red', amount: 1 }, 0);
b.submit({ kind: 'spend', team: 'blue', amount: 1 }, 0);
submitStable(b, visit, { kind: 'visit' }, 1);
submitStable(b, unlock, { kind: 'unlock' }, 2);
assert.equal(b.stable().flag('factory'), true);
assert.equal(b.snapshot().committed.length, 0);

// Authority times out during the partition. Blue's earlier write arrives late.
a.commit(100);
exchange(101, 130);
a.seal(1000);
b.seal(1000);
exchange(130, 150);
a.commit(150);
exchange(150, 170);
assert.deepEqual(a.view(), b.view());
assert.equal(a.stable().flag('factory'), true);
assert.deepEqual(a.view(), { resources: 0, purchases: ['red'], rejected: ['blue'] });
console.log({ game: a.view(), factoryPermanentlyUnlocked: a.stable().flag('factory'), committed: a.snapshot().committed.length });
console.log({ packets, bytes, largestPacket, packetBudget: linkOptions.maxPacketBytes });

// The same spend precondition is not stable against another spend. The model
// uses mathematical integers, separately from the application's JS numbers.
const economy: SemanticModel = {
    fields: { resources: 'int' },
    invariant: { kind: 'ge', left: { kind: 'field', name: 'resources' }, right: { kind: 'int', value: 0 } },
    transitions: { spend: {
        precondition: { kind: 'ge', left: { kind: 'field', name: 'resources' }, right: { kind: 'int', value: 1 } },
        assignments: { resources: { kind: 'sub', left: { kind: 'field', name: 'resources' }, right: { kind: 'int', value: 1 } } },
    } },
};
const result = await verify({ model: economy, property: 'precondition-stability', operation: 'spend', concurrentOperation: 'spend' });
assert.equal(result.status, 'disproven');
console.log('Concurrent spend precondition:', result);
