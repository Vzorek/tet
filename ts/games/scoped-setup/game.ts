import { definePackage, deviceClass, setup, number, Sum, defineGame } from "../authoring.js";

export const game = defineGame({
  params: { season: setup.number() },
  state: {
    local: { storm: number({ min: 0, max: 100 }, 0) },
    global: { discoveries: Sum() },
  },
});

export const player = deviceClass({
  name: "player",
  params: {
    team: setup.number({ min: 0, max: 1 }, { values: { red: 0, blue: 1 } }),
    strength: setup.random.u32(1, 10),
  },
  state: {
    local: { health: number({ min: 0, max: 100 }, 100) },
    global: { score: number(0) },
  },
});

const award = player.state.global.score.add(player.params.strength);
player.on("award", award).precondition(player.state.local.health.atLeast(1), award);
player.on("discover", game.state.global.discoveries.add(1));

const storm = game.state.local.storm.set(100);
game.on("storm", storm).precondition(game.state.local.storm.atLeast(0));

export default definePackage({
  root: "full",
  // bayou_js_tests runs it on Bayou histories (docs/full-root.md).
  remoteReconciliation: "always",
  classes: [player],
  // Device type "generic"; the device adapter and its helper module bundle into one script.
  adapters: { player: { generic: "./player-generic.ts" } },
});
