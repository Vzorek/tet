import { definePackage, deviceClass, local, neighborhood, global, environment, setup } from "../authoring.js";

const root = deviceClass({
  name: "root", singleton: true,
  params: { season: setup.number() },
  state: {
    storm: global.number({ min: 0, max: 100 }, 0),
    discoveries: environment.GCounter(),
  },
});

export const player = deviceClass({
  name: "player",
  params: {
    team: setup.number({ min: 0, max: 1 }, { values: { red: 0, blue: 1 } }),
    strength: setup.random.u32(1, 10),
  },
  state: {
    health: local.number({ min: 0, max: 100 }, 100),
    score: global.number(0),
  },
});

const award = player.state.score.add(player.params.strength);
player.on("award", award).precondition(player.state.health.atLeast(1), award);
player.on("discover", root.state.discoveries.add(1));

const storm = root.state.storm.set(100);
root.on("storm", storm).precondition(root.state.storm.atLeast(0), storm);

export default definePackage({
  root: "full",
  // bayou_js_tests runs it on Bayou histories until stage 5 of tet/docs/commitment-engine.md moves it.
  remoteReconciliation: "always",
  classes: [root, player],
  // Device type "generic"; the device adapter and its helper module bundle into one script.
  adapters: { player: { generic: "./player-generic.ts" } },
});
