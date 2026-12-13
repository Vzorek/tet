// A game's own setups, and the workspace's setups of the same numbers: what Prepare changed in one is a patch on the game's,
// kept until the game's own changes (docs/app.md#setups-changed-in-prepare). Used by the page (app.js) and by the simulated
// game (studio/simulator/game.js), so both follow the game alike.
//
// And game bundles (docs/setups.md#bundles): one file with a game's package and, if it likes, setups of it, with what the admin page
// prepared in them. Written by Studio, by the admin page and by `tet bundle`; read by the admin page and by `tet deploy`. They are
// here, in a file that every host of the page serves already, and that has no imports, so that Node can use it too.
//
// And the revision that a build needs for the root to play it (docs/app.md#build-and-run), used by the page, by Studio and by
// `tet deploy`.

/// What a setup is made of besides its number, as the workspace keeps it.
export const setupFields = ['name', 'game', 'info', 'assignments', 'cards'];

/// A setup as `tet build` writes it to `.tet/setups/` (docs/setups.md), in the workspace's fields.
export function fromBuilt(setup) {
  return { number: setup.number, name: setup.name ?? '', game: setup.game ?? '', info: setup.values ?? '', assignments: setup.devices ?? '', cards: setup.cards ?? '' };
}

/// The other way: a setup of the workspace as `tet build` writes it.
export function toBuilt(setup) {
  return { number: setup.number, name: setup.name ?? '', game: setup.game ?? '', values: setup.info ?? '', devices: setup.assignments ?? '', cards: setup.cards ?? '' };
}

/// Whether two setups say the same.
export function same(one, other) {
  return setupFields.every(key => String(one?.[key] ?? '').trim() === String(other?.[key] ?? '').trim());
}

/// What the workspace's setup `kept` becomes when the game's own goes from `was` (null the first time) to `now`: `save`, the fields to save
/// over it, or null to leave it; `reset`, whether that drops a patch made in Prepare. Without `kept`, the game's is saved as it is.
export function follow(kept, was, now) {
  if (!kept) return { save: now, reset: false };
  if (!was || same(was, now) || same(kept, now)) return { save: null, reset: false };
  return { save: now, reset: !same(kept, was) };
}

/// What the file says it is, and the version of its container. The package inside has a format version of its own.
export const bundleFormat = 'tet-bundle';
export const bundleVersion = 1;
/// The largest package a root takes (docs/storage.md#package).
const packageLimit = 65536;
const text = ['name', 'game', 'values', 'devices', 'cards'];

/// An error with the key of the admin page's text for it (`notBundle`, `newerBundle`, `bundleGame` or `bundleSetup`).
function fail(code, message, values = {}) { return Object.assign(new Error(message), { code, values }); }

function base64(bytes) {
  let out = '';
  for (let i = 0; i < bytes.length; i += 0x8000) out += String.fromCharCode(...bytes.subarray(i, i + 0x8000));
  return btoa(out);
}

function bytesOf(value) {
  const raw = atob(value);
  return Uint8Array.from(raw, c => c.charCodeAt(0));
}

/// A setup as the bundle holds it: the fields of `tet build`'s setup file, `prepared`, the same fields as the admin page changed
/// them, and `icons`, its map icons. Throws on anything else.
function setupOf(setup, at) {
  const where = `Setup ${at + 1} of the bundle`;
  if (!setup || typeof setup !== 'object') throw fail('bundleSetup', `${where} is not a setup.`);
  if (!Number.isInteger(setup.number) || setup.number < 1 || setup.number > 65535) throw fail('bundleSetup', `${where} has no number from 1 to 65535.`);
  for (const key of text) if (setup[key] !== undefined && typeof setup[key] !== 'string') throw fail('bundleSetup', `${where}: ${key} is not text.`);
  if (!setup.name || !setup.game) throw fail('bundleSetup', `${where} has no name or no game.`);
  const out = Object.fromEntries([['number', setup.number], ...text.map(key => [key, setup[key] ?? ''])]);
  if (setup.prepared !== undefined) {
    if (!setup.prepared || typeof setup.prepared !== 'object') throw fail('bundleSetup', `${where}: prepared is not a setup.`);
    out.prepared = {};
    for (const key of ['name', 'values', 'devices', 'cards']) {
      if (typeof (setup.prepared[key] ?? '') !== 'string') throw fail('bundleSetup', `${where}: prepared ${key} is not text.`);
      out.prepared[key] = setup.prepared[key] ?? '';
    }
  }
  if (setup.icons !== undefined) {
    if (typeof setup.icons !== 'string') throw fail('bundleSetup', `${where}: icons are not text.`);
    out.icons = setup.icons;
  }
  return out;
}

/// The bundle of `game`, a package's bytes, and `setups` (each as `setupOf` takes it), as the text of its file.
export function writeBundle({ game, setups = [] }) {
  if (!(game instanceof Uint8Array) || !game.length || game.length > packageLimit) throw new Error('A game is at most 64 KiB and not empty.');
  const own = setups.map(setupOf);
  if (new Set(own.map(s => s.number)).size !== own.length) throw new Error('Two setups of the bundle have one number.');
  return JSON.stringify({ format: bundleFormat, version: bundleVersion, game: base64(game), setups: own }, null, 1) + '\n';
}

/// Whether a file's bytes are a bundle rather than a package: a package begins with its kind, `G`.
export function isBundle(bytes) {
  for (const byte of bytes) if (![9, 10, 13, 32].includes(byte)) return byte === 0x7b;
  return false;
}

/// The game and the setups of a bundle's text: `{ version, game, setups }`, `game` the package's bytes. Throws, saying why, on anything
/// that is not a bundle of this version or an older one.
export function readBundle(source) {
  let made;
  try { made = JSON.parse(source); } catch { made = null; }
  if (made?.format !== bundleFormat || !Number.isInteger(made.version)) throw fail('notBundle', 'This is not a Tet bundle.');
  if (made.version > bundleVersion) throw fail('newerBundle', `This bundle is of version ${made.version}, newer than this Tet's ${bundleVersion}: update Tet.`, { n: made.version });
  let game;
  try { game = bytesOf(String(made.game ?? '')); } catch { game = new Uint8Array(); }
  if (!game.length || game.length > packageLimit) throw fail('bundleGame', 'The game of this bundle is missing or larger than 64 KiB.');
  const setups = (Array.isArray(made.setups) ? made.setups : []).map(setupOf);
  if (new Set(setups.map(s => s.number)).size !== setups.length) throw fail('bundleSetup', 'Two setups of the bundle have one number.');
  return { version: made.version, game, setups };
}

/// The revision that a build `{ id, name, revision }` needs for a root that holds `games` (its catalog) to play it, or null if it plays
/// as it is. The root plays the newest revision of a game, and of two builds of one revision the one of the larger id: a build of a
/// revision that another build of the game on the root has already, or that a newer one exceeds, takes one above the newest there.
export function revisionFor(games, build) {
  const newest = Math.max(0, ...games.filter(game => game.name === build.name && game.id !== build.id).map(game => Number(game.revision)));
  return newest < build.revision ? null : newest + 1;
}

/// The text of a `game.build.json` with `revision` in place of its own, and the rest as it was.
export function withRevision(text, revision) {
  const field = /("revision"\s*:\s*)\d+/;
  return field.test(text) ? text.replace(field, '$1' + revision) : JSON.stringify({ ...JSON.parse(text), revision }, null, 2) + '\n';
}
