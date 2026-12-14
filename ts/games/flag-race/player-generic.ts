import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic": a button per event. The render shows whether the race is over, who won and the bonuses.
defineAdapter<typeof player>(game => ({
  on: {
    pick: () => game.events.pick(),
    score: () => game.events.score(),
    claim: () => game.events.claim(),
  },
  render(_event, api) {
    const paused = game.paused.get();
    api.text(`${paused ? "paused " : ""}finished=${game.state.local.finished.get()} winner=${game.state.local.winner.get()} ` +
      `bonuses=${game.state.local.bonuses.get()} last=${game.state.local.last.get()}`);
  },
}));
