import { definePackage, deviceClass, setup, all, Flag, GCounter, number } from "../authoring.js";

// The root declares the shared fields; the session draws the alarm count's start value once.
const root = deviceClass({
  name: "root", singleton: true,
  state: { environment: {
    alarms: GCounter(setup.random.u32(1, 1000)),
    siren: Flag(),
  } },
});

export const player = deviceClass({
  name: "player",
  state: {
    neighborhood: { beacon: number({ min: 0, max: 1000 }, 0) },
    global: {
      score: number(0),
      trophies: GCounter(),
    },
  },
});

// Publications of Bayou histories, which only remoteReconciliation "always" keeps: each guarded event's merge action
// equals its action.
const ping = player.state.neighborhood.beacon.add(1);
player.on("ping", ping).precondition(player.state.neighborhood.beacon.atLeast(0), ping);
const score = player.state.global.score.add(1);
player.on("score", score).precondition(player.state.global.score.atLeast(0), score);
player.on("trophy", player.state.global.trophies.add(1));
// Players read each other's beacon, so the build has them advertise and keep a neighbor table, as under a partial root
// (docs/full-root.md). The beacon is not published.
player.on("echo", score)
  .precondition(all(player.far.max(player.state.neighborhood.beacon).atLeast(1), player.state.global.score.atLeast(0)), score);
player.on("alarm", root.state.environment.alarms.add(1));
player.on("siren", root.state.environment.siren.raise());

export default definePackage({ classes: [root, player], remoteReconciliation: "always", adapters: { player: { generic: "./player-generic.ts" } } });
