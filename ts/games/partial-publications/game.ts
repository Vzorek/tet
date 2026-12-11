import { definePackage, deviceClass, setup, all, Flag, number, Sum, defineGame } from "../authoring.js";

// `publications` ported to a game with a partial root (docs/rules.md, step 9). Games with a partial root have no global scope, so the
// player class's global `score` becomes a neighborhood field and its global `trophies` a value of the game, as
// `alarms` (its start value drawn by the session) and `siren` are.
export const game = defineGame({
  state: { global: {
    alarms: Sum(setup.random.u32(1, 1000)),
    siren: Flag(),
    trophies: Sum(),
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
player.on("trophy", game.state.global.trophies.add(1));
player.on("alarm", game.state.global.alarms.add(1));
player.on("siren", game.state.global.siren.raise());

export default definePackage({ classes: [player], root: "partial",
  adapters: { player: { generic: "./player-generic.ts" } } });
