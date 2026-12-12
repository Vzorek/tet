import { definePackage, deviceClass, observe, number, Latest, Flag, Sum, seconds, defineGame } from "../authoring.js";

// The lights-score fixture under corrections "liveCorrections" (docs/full-root.md): a synthetic fixture, not a port of
// any game. As lights-score, a bust counts with the lights on as the player's device shows them. Besides: the orb, which
// one player may grab; a grab that turns out to be late is taken back by its merge, which the root sends to the player
// as a correction. Steps add to taps, a Sum of the game; a player may be ready only while no other is.
export const game = defineGame({
  state: { global: { lights: Latest({ min: 0, max: 1 }, 1), orb: Flag(), taps: Sum() } },
});

game.on("off", game.state.global.lights.set(0)).precondition(game.state.global.lights.atLeast(1));
game.on("on", game.state.global.lights.set(1)).precondition(game.state.global.lights.atMost(0));

export const player = deviceClass({
  name: "player",
  state: {
    local: {
      ecto: number({ min: 0, max: 100 }, 0),
      carrying: number({ min: 0, max: 1 }, 0),
      steps: number({ min: 0, max: 100 }, 0),
    },
    global: {
      score: number({ min: 0, max: 1000 }, 0),
      ready: number({ min: 0, max: 1 }, 0),
    },
  },
});

const lights = observe.global(game.state.global.lights);
player.on("bust", [player.state.local.ecto.add(1), player.state.global.score.add(1)])
  .precondition(lights.atLeast(1));
player.on("reset", player.state.local.ecto.set(0));
// Two players out of each other's reach may both grab the orb: the root keeps the first, and the later one puts it down.
player.on("grab", [player.state.local.carrying.set(1), game.state.global.orb.raise()])
  .precondition(game.state.global.orb.atMost(0), [player.state.local.carrying.set(0)], "auto");
player.on("step", [player.state.local.steps.add(1), game.state.global.taps.add(1)]);
player.on("ready", player.state.global.ready.set(1))
  .precondition(player.all.where(player.state.global.ready.atLeast(1)).count().atMost(0));

export default definePackage({
  root: "full",
  corrections: "liveCorrections",
  autoMergeAfter: seconds(5),
  classes: [player],
  adapters: { game: { generic: "../lights-score/game-generic.ts" }, player: { generic: "./player-generic.ts" } },
});
