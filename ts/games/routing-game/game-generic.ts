import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";

// Device type "generic", for the root: nothing to press and nothing of its own to show.
defineAdapter<typeof game>(game => ({
  on: {},
  render(_event, api) {
    const paused = game.paused.get();
    api.text(paused ? "paused" : "running");
  },
}));
