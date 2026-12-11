import { definePackage, deviceClass, setup, GCounter, number } from "../authoring.js";

const root = deviceClass({
  name: "root", singleton: true,
  params: { season: setup.number() },
  state: {
    global: { storm: number({ min: 0, max: 100 }, 0) },
    environment: { discoveries: GCounter() },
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
player.on("discover", root.state.environment.discoveries.add(1));

const storm = root.state.global.storm.set(100);
root.on("storm", storm).precondition(root.state.global.storm.atLeast(0), storm);

export default definePackage({
  root: "full",
  // bayou_js_tests runs it on Bayou histories (docs/full-root.md).
  remoteReconciliation: "always",
  classes: [root, player],
  // Device type "generic"; the device adapter and its helper module bundle into one script.
  adapters: { player: { generic: "./player-generic.ts" } },
});
