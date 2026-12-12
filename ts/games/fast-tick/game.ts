import { definePackage, defineGame, deviceClass, number } from "../authoring.js";

// A synthetic fixture for ticks under a second apart (docs/rules.md): a pulse counts its own ticks every 250 ms,
// and the game counts beats on the root every 500 ms. Both periods are fixed in the game; the build warns of what
// the pulse's firings cost (GAME1025).
export const game = defineGame({ state: { local: { beats: number({ min: 0, max: 100_000 }, 0) } } });
game.every(500, game.state.local.beats.add(1)).precondition(game.state.local.beats.atMost(99_999));

export const pulse = deviceClass({
  name: "pulse",
  state: { local: { pulses: number({ min: 0, max: 100_000 }, 0) } },
});
pulse.every(250, pulse.state.local.pulses.add(1)).precondition(pulse.state.local.pulses.atMost(99_999));

export default definePackage({ classes: [pulse], root: "partial",
  adapters: { game: { generic: "./game-generic.ts" }, pulse: { generic: "./pulse-generic.ts" } } });
