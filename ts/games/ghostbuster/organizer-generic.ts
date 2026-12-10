import { defineAdapter } from "../authoring.js";
import type { organizer } from "./game.js";

// Device type "generic", for the root: nothing to press and nothing of its own to show.
defineAdapter<typeof organizer>(() => ({
  on: {},
  render(paused) {
    return paused ? "paused" : "running";
  },
}));
