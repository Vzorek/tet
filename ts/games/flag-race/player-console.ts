import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// The bench console (devices/semaphore) has two buttons: `light` picks up the flag and, once carrying it, claims the win;
// `tap` scores. The output is JSON for bench scripts.
defineAdapter<typeof player>(game => ({
  on: {
    tap: () => game.events.score(),
    light: () => game.state.neighborhood.carrying.get() ? game.events.claim() : game.events.pick(),
  },
  render(_event, api) {
    const paused = game.paused.get();
    api.text(JSON.stringify({ paused, carrying: game.state.neighborhood.carrying.get(), finished: game.state.local.finished.get(),
      winner: game.state.local.winner.get(), bonuses: game.state.local.bonuses.get(), last: game.state.local.last.get() }));
  },
}));
