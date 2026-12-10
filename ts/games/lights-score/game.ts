import { definePackage, deviceClass, local, global, observe, all, seconds } from "../authoring.js";

// A synthetic fixture, not a port of any game: one writer per field under a full root
// (tet/docs/commitment-engine.md). A bust counts for the team only with the house's lights on, as the player last heard
// them published. That read is a fact: a bust made after the lights went off, before the player heard so, counts at
// the root too, which never judges an event.
export const house = deviceClass({
  name: "house", singleton: true,
  state: { lights: global.number({ min: 0, max: 1 }, 1) },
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
// The root may not send this down into a player's history: under remoteReconciliation "never" nothing but the
// device's own events writes its state.
player.on("reset", player.state.ecto.set(0));

export default definePackage({
  root: "full",
  classes: [house, player],
  adapters: { house: { generic: "./house-generic.ts" }, player: { generic: "./player-generic.ts" } },
});
