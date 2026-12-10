import { definePackage, deviceClass, local, global, environment, observe, all, seconds } from "../authoring.js";

// The lights-score fixture, pausable: the root may pause it, and while paused writes a player's state only through the
// organizer's pause corrections (tet/docs/neighborhood-interactions.md#pause-corrections). Otherwise as lights-score,
// a synthetic fixture (tet/docs/commitment-engine.md): a bust counts for the team only with the house's lights on, as
// the player last heard them published, and the root never judges it again. The house starts haunted, an environment
// Flag the devices merge; a correction may lower it.
export const house = deviceClass({
  name: "house", singleton: true,
  state: { lights: global.number({ min: 0, max: 1 }, 1), haunted: environment.Flag(true) },
});

house.on("off", house.state.lights.set(0)).precondition(house.state.lights.atLeast(1));
house.on("on", house.state.lights.set(1)).precondition(house.state.lights.atMost(0));

export const player = deviceClass({
  name: "player",
  state: {
    ecto: local.number({ min: 0, max: 100 }, 0),
    score: global.number({ min: 0, max: 1000 }, 0),
  },
});

const lights = observe.global(house.state.lights);
player.on("bust", [player.state.ecto.add(1), player.state.score.add(1)])
  .precondition(all(lights.atLeast(1), lights.heardWithin(seconds(60))));
// The root may not send this down into a player's history, not even while paused.
player.on("reset", player.state.ecto.set(0));

export default definePackage({
  root: "full",
  allowPause: true,
  pausedEvents: "discard",
  classes: [house, player],
  adapters: { house: { generic: "../lights-score/house-generic.ts" }, player: { generic: "../lights-score/player-generic.ts" } },
});
