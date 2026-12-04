import { definePackage, DeviceClass, object, neighborhood, global, environment, setup } from "../authoring.js";

// The root declares the shared fields; the session draws the alarm count's start value once.
const root = new DeviceClass("root", {
  state: object({
    alarms: environment.GCounter(setup.random.u32(1, 1000)),
    siren: environment.Flag(),
  }),
}, { singleton: true });

export const player = new DeviceClass("player", {
  state: object({
    beacon: neighborhood.number({ min: 0, max: 1000 }, 0),
    score: global.number(0),
    trophies: global.GCounter(),
  }),
});

// Guarded scalar events whose merge equals the action, so the package stays partial.
const ping = player.state.beacon.add(1);
player.registerEvent("ping", player.state.beacon.atLeast(0), ping, ping);
const score = player.state.score.add(1);
player.registerEvent("score", player.state.score.atLeast(0), score, score);
player.registerEvent("trophy", player.state.trophies.add(1));
player.registerEvent("alarm", root.state.alarms.add(1));
player.registerEvent("siren", root.state.siren.raise());

export default definePackage({ classes: [root, player], adapters: { player: { generic: "./player-generic.ts" } } });
