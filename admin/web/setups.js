// A game's own setups, and the workspace's setups of the same numbers: what Prepare changed in one is a patch on the game's,
// kept until the game's own changes (docs/app.md#setups-changed-in-prepare). Used by the page (app.js) and by the simulated
// game (studio/simulator/game.js), so both follow the game alike.

/// What a setup is made of besides its number, as the workspace keeps it.
export const setupFields = ['name', 'game', 'info', 'assignments', 'cards'];

/// A setup as `tet build` writes it to `.tet/setups/` (docs/setups.md), in the workspace's fields.
export function fromBuilt(setup) {
  return { number: setup.number, name: setup.name ?? '', game: setup.game ?? '', info: setup.values ?? '', assignments: setup.devices ?? '', cards: setup.cards ?? '' };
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
