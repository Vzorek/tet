import { definePackage, DeviceClass, object, local, global, event, observe, all, sequence, seconds } from "../authoring.js";

// A synthetic fixture, not a port of any game: one writer per field under a full root
// (tet/docs/commitment-engine.md). A bust counts for the team only with the house's lights on, as the player last heard
// them published. That read is a fact: a bust made after the lights went off, before the player heard so, counts at
// the root too, which never judges an event.
export const house = new DeviceClass("house", {
  state: object({ lights: global.number({ min: 0, max: 1 }, 1) }),
}, { singleton: true });

house.registerEvent("off", house.state.lights.atLeast(1), house.state.lights.set(0));
house.registerEvent("on", house.state.lights.atMost(0), house.state.lights.set(1));

export const player = new DeviceClass("player", {
  state: object({
    ecto: local.number({ min: 0, max: 100 }, 0),
    score: global.number({ min: 0, max: 1000 }, 0),
  }),
});

const seen = event.capture({ lights: observe.global(house.state.lights) });
player.registerEvent("bust", seen, all(seen.lights.atLeast(1), seen.lights.heardWithin(seconds(60))),
  sequence(player.state.ecto.add(1), player.state.score.add(1)));
// The root may not send this down into a player's history: under remoteReconciliation "never" nothing but the
// device's own events writes its state.
player.registerEvent("reset", player.state.ecto.set(0));

export default definePackage({
  root: "full",
  classes: [house, player],
  adapters: { house: { generic: "./house-generic.ts" }, player: { generic: "./player-generic.ts" } },
});
