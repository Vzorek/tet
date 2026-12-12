import { definePackage, deviceClass, observe, event, number, Latest, defineGame } from "../authoring.js";

// A synthetic fixture, not a port of any game: one writer per field under a full root
// (docs/full-root.md). A bust counts for the team only with the lights on, as the player's
// device shows them. That read is a fact: a bust made after the lights went off, before the player heard so, counts at
// the root too, which never judges an event. A call asks the root, which counts it when the record arrives.
export const game = defineGame({ state: {
  local: { calls: number({ min: 0, max: 3 }, 0) },
  global: { lights: Latest({ min: 0, max: 1 }, 1) },
} });
const call = game.request("call", { n: event.u32(0, 9) });
game.on(call, game.state.local.calls.add(1)).precondition(game.state.local.calls.atMost(2));

game.on("off", game.state.global.lights.set(0)).precondition(game.state.global.lights.atLeast(1));
game.on("on", game.state.global.lights.set(1)).precondition(game.state.global.lights.atMost(0));

export const player = deviceClass({
  name: "player",
  state: {
    local: { ecto: number({ min: 0, max: 100 }, 0) },
    global: { score: number({ min: 0, max: 1000 }, 0) },
  },
});

const lights = observe.global(game.state.global.lights);
player.on("bust", [player.state.local.ecto.add(1), player.state.global.score.add(1)])
  .precondition(lights.atLeast(1));
// The root may not send this down into a player's history: under corrections "pausedCorrectionsOnly" nothing but the
// device's own events writes its state.
player.on("reset", player.state.local.ecto.set(0));
player.on("call", call.send({ n: 1 }));

export default definePackage({
  root: "full",
  classes: [player],
  adapters: { game: { generic: "./game-generic.ts" }, player: { generic: "./player-generic.ts" } },
});
