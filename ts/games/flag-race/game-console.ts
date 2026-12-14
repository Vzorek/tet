import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";

// The root's console: the organizer's `tap` awards red, `light` awards blue. The output is JSON for bench scripts.
defineAdapter<typeof game>(game => ({
  on: {
    tap: () => game.events.award(0),
    light: () => game.events.award(1),
  },
  render(_event, api) {
    const paused = game.paused.get();
    api.text(JSON.stringify({ paused, open: game.state.local.open.get(), awards: game.state.local.awards.get() }));
  },
}));
