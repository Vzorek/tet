import { definePackage, deviceClass, observe, all, seconds, number } from "../authoring.js";

// The lights-score fixture, pausable: the root may pause it, and while paused writes a player's state only through the
// organizer's pause corrections (docs/full-root.md). Otherwise as lights-score,
// a synthetic fixture (docs/full-root.md): a bust counts for the team only with the house's lights on, as
// the player last heard them published, and the root never judges it again.
export const house = deviceClass({
  name: "house", singleton: true,
  state: { global: { lights: number({ min: 0, max: 1 }, 1) } },
});

house.on("off", house.state.global.lights.set(0)).precondition(house.state.global.lights.atLeast(1));
house.on("on", house.state.global.lights.set(1)).precondition(house.state.global.lights.atMost(0));

export const player = deviceClass({
  name: "player",
  state: {
    local: { ecto: number({ min: 0, max: 100 }, 0) },
    global: { score: number({ min: 0, max: 1000 }, 0) },
  },
});

const lights = observe.global(house.state.global.lights);
player.on("bust", [player.state.local.ecto.add(1), player.state.global.score.add(1)])
  .precondition(all(lights.atLeast(1), lights.heardWithin(seconds(60))));
// The root may not send this down into a player's history, not even while paused.
player.on("reset", player.state.local.ecto.set(0));

export default definePackage({
  root: "full",
  allowPause: true,
  pausedEvents: "discard",
  classes: [house, player],
  adapters: { house: { generic: "../lights-score/house-generic.ts" }, player: { generic: "../lights-score/player-generic.ts" } },
});
