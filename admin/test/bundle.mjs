// A game bundle written and read (docs/setups.md#bundles): `writeBundle` and `readBundle` in admin/web/setups.js, which Studio, the
// admin page and `tet` share.
// Usage: node admin/test/bundle.mjs
import assert from 'node:assert/strict';
import { bundleVersion, isBundle, readBundle, writeBundle } from '../web/setups.js';

const game = Uint8Array.from({ length: 40000 }, (_, i) => (i * 7) & 255);
game[0] = 0x47; // A package begins with its kind, `G`.
const setup = { number: 3, name: 'Woods', game: 'flag-race', values: 'rounds=3', devices: 'name=A player', cards: '' };

// The game alone, as Studio's Export bundle can write it.
const alone = readBundle(writeBundle({ game }));
assert.deepEqual([alone.version, alone.game, alone.setups], [bundleVersion, game, []]);

// With setups, as Studio writes them, and one as Prepare changed it, with its map icons.
const prepared = { ...setup, number: 4, prepared: { name: 'Woods', values: 'rounds=5', devices: 'name=A player', cards: '' }, icons: '020000000001 star #d32f2f' };
const text = writeBundle({ game, setups: [setup, prepared] });
assert.equal(JSON.parse(text).format, 'tet-bundle');
assert.ok(isBundle(new TextEncoder().encode(text)) && !isBundle(game));
assert.deepEqual(readBundle(text).setups, [setup, prepared]);

// A setup without what it need not have gets it empty.
const sparse = JSON.parse(text);
sparse.setups = [{ number: 1, name: 'Bare', game: 'flag-race' }];
assert.deepEqual(readBundle(JSON.stringify(sparse)).setups, [{ number: 1, name: 'Bare', game: 'flag-race', values: '', devices: '', cards: '' }]);

// What is no bundle of this version, or a broken one, says why, with the key of the page's text.
const refused = (source, code) => assert.throws(() => readBundle(source), error => error.code === code);
refused('{"rounds":3}', 'notBundle');
refused(String.fromCharCode(...game.subarray(0, 100)), 'notBundle');
refused(JSON.stringify({ ...JSON.parse(text), version: bundleVersion + 1 }), 'newerBundle');
refused(JSON.stringify({ ...JSON.parse(text), game: '' }), 'bundleGame');
refused(JSON.stringify({ ...JSON.parse(text), game: btoa('x'.repeat(65537)) }), 'bundleGame');
refused(JSON.stringify({ ...JSON.parse(text), setups: [setup, setup] }), 'bundleSetup');
refused(JSON.stringify({ ...JSON.parse(text), setups: [{ ...setup, number: 0 }] }), 'bundleSetup');
refused(JSON.stringify({ ...JSON.parse(text), setups: [{ ...setup, icons: 3 }] }), 'bundleSetup');
assert.throws(() => writeBundle({ game: new Uint8Array() }));
console.log('Bundles written and read: passed');
