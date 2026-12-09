import { definePackage, DeviceClass, object, neighborhood, environment, setup, event, observe, all } from "../authoring.js";

// `publications` ported to a game with a partial root (tet/docs/partial-root-games.md, step 9). Games with a partial root have no global scope, so the
// player class's global `score` becomes a neighborhood field and its global `trophies` an LVar on the root class; the
// root's environment `alarms` (its start value drawn by the session) and `siren` stay LVars.
const root = new DeviceClass("root", {
  state: object({
    alarms: environment.GCounter(setup.random.u32(1, 1000)),
    siren: environment.Flag(),
    trophies: environment.GCounter(),
  }),
}, { singleton: true });

export const player = new DeviceClass("player", {
  state: object({
    beacon: neighborhood.number({ min: 0, max: 1000 }, 0),
    score: neighborhood.number({ min: 0, max: 1000 }, 0),
  }),
});

player.registerEvent("ping", player.state.beacon.atMost(999), player.state.beacon.add(1));
player.registerEvent("score", player.state.score.atMost(999), player.state.score.add(1));
// Players read each other's beacon and score, so the build has them advertise both and keep a neighbor table
// (tet/docs/neighborhood-interactions.md#who-advertises-and-who-listens): a field nobody reads is advertised nowhere.
const near = event.capture({ beacon: observe.neighborhood.max(player.state.beacon),
  score: observe.neighborhood.max(player.state.score) });
player.registerEvent("echo", near, all(near.beacon.atLeast(1), player.state.score.atMost(999)), player.state.score.add(1));
player.registerEvent("trophy", root.state.trophies.add(1));
player.registerEvent("alarm", root.state.alarms.add(1));
player.registerEvent("siren", root.state.siren.raise());

export default definePackage({ classes: [root, player], root: "partial",
  adapters: { player: { generic: "./player-generic.ts" } } });
