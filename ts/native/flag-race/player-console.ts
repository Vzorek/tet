import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// The bench console (tet/devices/semaphore) has two buttons: `light` picks up the flag and, once carrying it, claims the win;
// `tap` scores. The output is JSON for bench scripts.
defineAdapter<typeof player>(game => ({
  input(event) {
    if (event === "tap") return game.events.score();
    if (event === "light") return game.state.carrying.get() ? game.events.claim() : game.events.pick();
    return undefined;
  },
  render(paused) {
    return JSON.stringify({ paused, carrying: game.state.carrying.get(), finished: game.state.finished.get(),
      winner: game.state.winner.get(), bonuses: game.state.bonuses.get(), last: game.state.last.get() });
  },
}));
