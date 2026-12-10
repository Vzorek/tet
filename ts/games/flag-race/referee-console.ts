import { defineAdapter } from "../authoring.js";
import type { referee } from "./game.js";

// The root's console: the organizer's `tap` awards red, `light` awards blue. The output is JSON for bench scripts.
defineAdapter<typeof referee>(game => ({
  on: {
    tap: () => game.events.award(0),
    light: () => game.events.award(1),
  },
  render(paused) {
    return JSON.stringify({ paused, open: game.state.open.get(), awards: game.state.awards.get() });
  },
}));
