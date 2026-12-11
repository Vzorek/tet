import { definePackage, deviceClass, setup, event, all, Flag, GCounter, number } from "../authoring.js";

// `publications` ported to a game with a partial root (docs/rules.md, step 9). Games with a partial root have no global scope, so the
// player class's global `score` becomes a neighborhood field and its global `trophies` an LVar on the root class; the
// root's environment `alarms` (its start value drawn by the session) and `siren` stay LVars.
const root = deviceClass({
  name: "root", singleton: true,
  state: { environment: {
    alarms: GCounter(setup.random.u32(1, 1000)),
    siren: Flag(),
    trophies: GCounter(),
  } },
});

export const player = deviceClass({
  name: "player",
  state: { neighborhood: {
    beacon: number({ min: 0, max: 1000 }, 0),
    score: number({ min: 0, max: 1000 }, 0),
  } },
});

player.on("ping", player.state.neighborhood.beacon.add(1)).precondition(player.state.neighborhood.beacon.atMost(999));
player.on("score", player.state.neighborhood.score.add(1)).precondition(player.state.neighborhood.score.atMost(999));
// Players read each other's beacon and score, so the build has them advertise both and keep a neighbor table
// (docs/rules.md): a field nobody reads is advertised nowhere.
const near = player.input("echo", { beacon: player.far.max(player.state.neighborhood.beacon), score: player.far.max(player.state.neighborhood.score) });
player.on(near, player.state.neighborhood.score.add(1)).precondition(all(near.beacon.atLeast(1), player.state.neighborhood.score.atMost(999)));
player.on("trophy", root.state.environment.trophies.add(1));
player.on("alarm", root.state.environment.alarms.add(1));
player.on("siren", root.state.environment.siren.raise());

export default definePackage({ classes: [root, player], root: "partial",
  adapters: { player: { generic: "./player-generic.ts" } } });
