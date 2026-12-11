import { defineAdapter } from "../authoring.js";
import type { organizer } from "./game.js";

// Device type "generic", for the root: nothing to press; it shows how far the players are.
defineAdapter<typeof organizer>(game => ({
  on: {},
  render(paused) {
    if (paused) return "paused";
    return game.global.won.get() ? "won" : game.global.unlocked.get() ? "unlocked" : "locked";
  },
}));
