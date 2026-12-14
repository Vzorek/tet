import { defineAdapter } from "../authoring.js";
import type { truck } from "./game.js";

// Runs on a box during a visit. The visit itself is the box's: its unload, its load and the inspection.
defineAdapter<typeof truck>(game => ({
  on: { buy: () => game.events.buy() },
  render(_event, api) {
    api.text(`cargo ${game.state.neighborhood.cargo.get()} delivered ${game.state.local.delivered.get()}`);
  },
}));
