import { defineAdapter } from "../authoring.js";
import type { referee } from "./game.js";

// The root's console: the organizer's `tap` awards red, `light` awards blue. The output is JSON for bench scripts.
defineAdapter<typeof referee>(game => ({
  input(event) {
    if (event === "tap") return game.events.award(0);
    if (event === "light") return game.events.award(1);
    return undefined;
  },
  render(paused) {
    return JSON.stringify({ paused, open: game.state.open.get(), awards: game.state.awards.get() });
  },
}));
