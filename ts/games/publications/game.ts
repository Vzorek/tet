import { definePackage, DeviceClass, object, neighborhood, global, environment, setup, event, observe, all } from "../authoring.js";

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

// Publications of Bayou histories, which only remoteReconciliation "always" keeps: each guarded event's merge action
// equals its action.
const ping = player.state.beacon.add(1);
player.registerEvent("ping", player.state.beacon.atLeast(0), ping, ping);
const score = player.state.score.add(1);
player.registerEvent("score", player.state.score.atLeast(0), score, score);
player.registerEvent("trophy", player.state.trophies.add(1));
// Players read each other's beacon, so the build has them advertise and keep a neighbor table, as under a partial root
// (tet/docs/neighborhood-interactions.md#both-kinds-of-root). The beacon is not published.
const near = event.capture({ beacon: observe.neighborhood.max(player.state.beacon) });
player.registerEvent("echo", near, all(near.beacon.atLeast(1), player.state.score.atLeast(0)), score, score);
player.registerEvent("alarm", root.state.alarms.add(1));
player.registerEvent("siren", root.state.siren.raise());

export default definePackage({ classes: [root, player], remoteReconciliation: "always", adapters: { player: { generic: "./player-generic.ts" } } });
