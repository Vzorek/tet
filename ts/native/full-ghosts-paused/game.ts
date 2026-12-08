import { definePackage, DeviceClass, object, local, global, environment, event, observe, all, sequence, seconds } from "../authoring.js";

// The full-ghosts game, pausable: the root may pause it, and while paused writes a player's state only through the
// organizer's pause corrections (tet/docs/neighborhood-interactions.md#pause-corrections). Otherwise as full-ghosts:
// GhostBuster's bust under a full root (tet/docs/neighborhood-interactions.md#local-effects-are-final): a bust counts
// for the team only with the house's lights on. The player's device decides the bust with the lights it last heard
// published; its ectoplasm is final. The root judges the global part again at commit against the house's committed
// lights: if they were already off, it drops the score and runs the merge action, which counts a late bust. The house
// starts haunted, an environment Flag the devices merge; a correction may lower it.
export const house = new DeviceClass("house", {
  state: object({ lights: global.number({ min: 0, max: 1 }, 1), haunted: environment.Flag(true) }),
}, { singleton: true });

house.registerEvent("off", house.state.lights.atLeast(1), house.state.lights.set(0));
house.registerEvent("on", house.state.lights.atMost(0), house.state.lights.set(1));

export const player = new DeviceClass("player", {
  state: object({
    ecto: local.number({ min: 0, max: 100 }, 0),
    score: global.number({ min: 0, max: 1000 }, 0),
    late: global.number({ min: 0, max: 1000 }, 0),
  }),
});

const seen = event.capture({ lights: observe.global(house.state.lights) });
player.registerEvent("bust", seen, all(seen.lights.atLeast(1), seen.lights.heardWithin(seconds(60))),
  sequence(player.state.ecto.add(1), player.state.score.add(1)),
  player.state.late.add(1));
// The root may not send this down into a player's history, not even while paused.
player.registerEvent("reset", player.state.ecto.set(0));

export default definePackage({
  root: "full",
  allowPause: true,
  pausedEvents: "discard",
  classes: [house, player],
  adapters: { house: { generic: "../full-ghosts/house-generic.ts" }, player: { generic: "../full-ghosts/player-generic.ts" } },
});
