import { definePackage, deviceClass, neighborhood, global, environment, setup, all } from "../authoring.js";

// The root declares the shared fields; the session draws the alarm count's start value once.
const root = deviceClass({
  name: "root", singleton: true,
  state: {
    alarms: environment.GCounter(setup.random.u32(1, 1000)),
    siren: environment.Flag(),
  },
});

export const player = deviceClass({
  name: "player",
  state: {
    beacon: neighborhood.number({ min: 0, max: 1000 }, 0),
    score: global.number(0),
    trophies: global.GCounter(),
  },
});

// Publications of Bayou histories, which only remoteReconciliation "always" keeps: each guarded event's merge action
// equals its action.
const ping = player.state.beacon.add(1);
player.on("ping", ping).precondition(player.state.beacon.atLeast(0), ping);
const score = player.state.score.add(1);
player.on("score", score).precondition(player.state.score.atLeast(0), score);
player.on("trophy", player.state.trophies.add(1));
// Players read each other's beacon, so the build has them advertise and keep a neighbor table, as under a partial root
// (tet/docs/neighborhood-interactions.md#both-kinds-of-root). The beacon is not published.
player.on("echo", score)
  .precondition(all(player.far.max(player.state.beacon).atLeast(1), player.state.score.atLeast(0)), score);
player.on("alarm", root.state.alarms.add(1));
player.on("siren", root.state.siren.raise());

export default definePackage({ classes: [root, player], remoteReconciliation: "always", adapters: { player: { generic: "./player-generic.ts" } } });
