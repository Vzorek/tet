import { definePackage, deviceClass, neighborhood, environment, setup, event, all } from "../authoring.js";

// `publications` ported to a game with a partial root (tet/docs/partial-root-games.md, step 9). Games with a partial root have no global scope, so the
// player class's global `score` becomes a neighborhood field and its global `trophies` an LVar on the root class; the
// root's environment `alarms` (its start value drawn by the session) and `siren` stay LVars.
const root = deviceClass({
  name: "root", singleton: true,
  state: {
    alarms: environment.GCounter(setup.random.u32(1, 1000)),
    siren: environment.Flag(),
    trophies: environment.GCounter(),
  },
});

export const player = deviceClass({
  name: "player",
  state: {
    beacon: neighborhood.number({ min: 0, max: 1000 }, 0),
    score: neighborhood.number({ min: 0, max: 1000 }, 0),
  },
});

player.on("ping", player.state.beacon.add(1)).precondition(player.state.beacon.atMost(999));
player.on("score", player.state.score.add(1)).precondition(player.state.score.atMost(999));
// Players read each other's beacon and score, so the build has them advertise both and keep a neighbor table
// (tet/docs/neighborhood-interactions.md#who-advertises-and-who-listens): a field nobody reads is advertised nowhere.
const near = player.input("echo", { beacon: player.far.max(player.state.beacon), score: player.far.max(player.state.score) });
player.on(near, player.state.score.add(1)).precondition(all(near.beacon.atLeast(1), player.state.score.atMost(999)));
player.on("trophy", root.state.trophies.add(1));
player.on("alarm", root.state.alarms.add(1));
player.on("siren", root.state.siren.raise());

export default definePackage({ classes: [root, player], root: "partial",
  adapters: { player: { generic: "./player-generic.ts" } } });
