import { definePackage, DeviceClass, object, local, neighborhood, global, environment, setup } from "../authoring.js";

const root = new DeviceClass("root", {
  info: object({ season: global.number(setup.fromBundle("season")) }),
  state: object({
    storm: global.number({ min: 0, max: 100 }, 0),
    discoveries: environment.GCounter(),
  }),
}, { singleton: true });

export const player = new DeviceClass("player", {
  info: object({
    team: neighborhood.number({ min: 0, max: 1 }, setup.fromBundle("team", { values: { red: 0, blue: 1 } })),
    strength: local.number({ min: 1, max: 10 }, setup.random.u32(1, 10)),
  }),
  state: object({
    health: local.number({ min: 0, max: 100 }, 100),
    score: global.number(0),
  }),
});

const award = player.state.score.add(player.info.strength);
player.registerEvent("award", player.state.health.atLeast(1), award, award);
player.registerEvent("discover", root.state.discoveries.add(1));

const storm = root.state.storm.set(100);
root.registerEvent("storm", root.state.storm.atLeast(0), storm, storm);

export default definePackage({
  root: "full",
  // bayou_js_tests runs it on Bayou histories until stage 5 of tet/docs/commitment-engine.md moves it.
  remoteReconciliation: "always",
  classes: [root, player],
  // Device type "generic"; the device adapter and its helper module bundle into one script.
  adapters: { player: { generic: "./player-generic.ts" } },
});
