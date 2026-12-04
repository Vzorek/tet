import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Host "generic" hardware: a button per event. The render shows whether the race is over, who won and the bonuses.
defineAdapter<typeof player>(game => ({
  input(event) {
    switch (event) {
      case "pick": return game.events.pick();
      case "score": return game.events.score();
      case "claim": return game.events.claim();
      default: return undefined;
    }
  },
  render(paused) {
    return `${paused ? "paused " : ""}finished=${game.state.finished.get()} winner=${game.state.winner.get()} ` +
      `bonuses=${game.state.bonuses.get()} last=${game.state.last.get()}`;
  },
}));
