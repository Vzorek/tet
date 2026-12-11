import { definePackage, deviceClass, observe, number, Latest, defineGame } from "../authoring.js";

// The lights-score fixture, pausable: the root may pause it, and while paused writes a player's state only through the
// organizer's pause corrections (docs/full-root.md). Otherwise as lights-score,
// a synthetic fixture (docs/full-root.md): a bust counts for the team only with the house's lights on, as
// the player last heard them published, and the root never judges it again.
export const game = defineGame({ state: { global: { lights: Latest({ min: 0, max: 1 }, 1) } } });

game.on("off", game.state.global.lights.set(0)).precondition(game.state.global.lights.atLeast(1));
game.on("on", game.state.global.lights.set(1)).precondition(game.state.global.lights.atMost(0));

export const player = deviceClass({
  name: "player",
  state: {
    local: { ecto: number({ min: 0, max: 100 }, 0) },
    global: { score: number({ min: 0, max: 1000 }, 0) },
  },
});

const lights = observe.global(game.state.global.lights);
player.on("bust", [player.state.local.ecto.add(1), player.state.global.score.add(1)])
  .precondition(lights.atLeast(1));
// The root may not send this down into a player's history, not even while paused.
player.on("reset", player.state.local.ecto.set(0));

export default definePackage({
  root: "full",
  allowPause: true,
  pausedEvents: "discard",
  classes: [player],
  adapters: { game: { generic: "../lights-score/game-generic.ts" }, player: { generic: "../lights-score/player-generic.ts" } },
});
