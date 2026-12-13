// How a workspace's setup follows the game's own (docs/app.md#setups-changed-in-prepare): `follow` in admin/web/setups.js.
// Usage: node admin/test/setups.mjs
import assert from 'node:assert/strict';
import { follow, fromBuilt, fromBundled, same, toBundled } from '../web/setups.js';

const built = values => fromBuilt({ number: 1, name: 'Woods', game: 'flag-race', values, devices: 'name=A player', cards: '' });
const game = built('rounds=3'), patched = { ...game, info: 'rounds=5', id: 'x' };

assert.deepEqual(game, { number: 1, name: 'Woods', game: 'flag-race', info: 'rounds=3', assignments: 'name=A player', cards: '' });
assert.ok(same(game, { ...game, info: ' rounds=3 ', id: 'other' }));
// Not in the workspace yet: it comes in as the game has it.
assert.deepEqual(follow(null, null, game), { save: game, reset: false });
// The first build this page sees leaves what is there.
assert.deepEqual(follow(patched, null, game), { save: null, reset: false });
// The game's setup is the same: Prepare's patch stays.
assert.deepEqual(follow(patched, game, built('rounds=3')), { save: null, reset: false });
// The game's setup changed: it takes the patch's place, and says that the patch went.
assert.deepEqual(follow(patched, game, built('rounds=4')), { save: built('rounds=4'), reset: true });
// Without a patch it follows the game, and nothing is lost.
assert.deepEqual(follow({ ...game, id: 'x' }, game, built('rounds=4')), { save: built('rounds=4'), reset: false });
// The patch is what the game now says: nothing to do.
assert.deepEqual(follow(patched, game, built('rounds=5')), { save: null, reset: false });

// In a bundle (docs/setups.md#bundles), a setup changed in Prepare is the game's own with the change as a patch, and comes back as both.
const bundled = toBundled(patched, game);
assert.deepEqual(bundled, { number: 1, name: 'Woods', game: 'flag-race', values: 'rounds=3', devices: 'name=A player', cards: '',
  prepared: { name: 'Woods', values: 'rounds=5', devices: 'name=A player', cards: '' } });
const back = fromBundled(bundled);
assert.deepEqual(back.own, game);
assert.ok(same(back.setup, patched) && back.setup.number === 1);
// One the same as the game's has no patch, and one that is not the game's goes as it is.
assert.equal(toBundled({ ...game, id: 'x' }, game).prepared, undefined);
const own = { number: 2, name: 'Mine', game: 'flag-race', info: 'rounds=1', assignments: '', cards: '' };
assert.deepEqual(fromBundled(toBundled(own, undefined)), { own, setup: own });
console.log('Setups follow the game, and go in a bundle and back: passed');
