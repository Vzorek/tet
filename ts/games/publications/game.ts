import { definePackage, deviceClass, setup, all, Flag, number, Sum, defineGame } from "../authoring.js";

// The values of the game; the session draws the alarm count's start value once.
export const game = defineGame({
  state: { global: {
    alarms: Sum(setup.random.u32(1, 1000)),
    siren: Flag(),
  } },
});

export const player = deviceClass({
  name: "player",
  state: {
    neighborhood: { beacon: number({ min: 0, max: 1000 }, 0) },
    global: {
      score: number(0),
      trophies: Sum(),
    },
  },
});

// Publications of Bayou histories, which only corrections "liveCorrections" keeps: each guarded event's merge action
// equals its action.
const ping = player.state.neighborhood.beacon.add(1);
player.on("ping", ping).precondition(player.state.neighborhood.beacon.atLeast(0), ping);
const score = player.state.global.score.add(1);
player.on("score", score).precondition(player.state.global.score.atLeast(0), score);
const trophy = player.state.global.trophies.add(1);
player.on("trophy", trophy).precondition(player.state.global.trophies.atLeast(0), trophy);
// Players read each other's beacon, so the build has them advertise and keep a neighbor table, as under a partial root
// (docs/full-root.md). The beacon is not published.
player.on("echo", score)
  .precondition(all(player.far.max(player.state.neighborhood.beacon).atLeast(1), player.state.global.score.atLeast(0)), score);
player.on("alarm", game.state.global.alarms.add(1));
player.on("siren", game.state.global.siren.raise());

export default definePackage({ classes: [player], corrections: "liveCorrections", adapters: { player: { generic: "./player-generic.ts" } } });
