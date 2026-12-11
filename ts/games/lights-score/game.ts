import { definePackage, deviceClass, observe, all, seconds, number } from "../authoring.js";

// A synthetic fixture, not a port of any game: one writer per field under a full root
// (docs/full-root.md). A bust counts for the team only with the house's lights on, as the player last heard
// them published. That read is a fact: a bust made after the lights went off, before the player heard so, counts at
// the root too, which never judges an event.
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
// The root may not send this down into a player's history: under remoteReconciliation "never" nothing but the
// device's own events writes its state.
player.on("reset", player.state.local.ecto.set(0));

export default definePackage({
  root: "full",
  classes: [house, player],
  adapters: { house: { generic: "./house-generic.ts" }, player: { generic: "./player-generic.ts" } },
});
