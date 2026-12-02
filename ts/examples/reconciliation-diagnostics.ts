import { arbitraryPredicate, defineOperation, ledgerEffect } from '../semantics.js';

// These are valid declarations of potentially retractable gameplay. The build
// warns at each operation and shows where instability originates. Setting
// requiresStable: true on any of them makes that operation's diagnostics errors.
const currentTerritoryOwner = arbitraryPredicate('currentTerritoryOwner',
    (state: { owner: string }) => state.owner === 'red');
const monotonicJoin = ledgerEffect('proposedUnlock', {
    target: 'tentative-factory', join: { kind: 'flag' }, authorization: { kind: 'unconditional' },
});

export const captureTerritory = defineOperation({
    name: 'captureTerritory', predicate: currentTerritoryOwner, effect: monotonicJoin,
});
export const awardResources = defineOperation({
    name: 'awardResources', dependencies: [captureTerritory], effect: monotonicJoin,
});
export const unlockFactory = defineOperation({
    name: 'unlockFactory', dependencies: [awardResources], effect: monotonicJoin,
});

// None can be passed to submitStable: both TypeScript and the runtime reject
// that promotion. Implement their tentative effects in Application.apply and
// Application.reconcile instead; an LVar join alone is not stable authorization.
