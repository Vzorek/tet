import { defineAdapter } from "../authoring.js";
import type { ghost } from "./game.js";

// Device type "generic": a ghost has no buttons; its ticks do everything.
defineAdapter<typeof ghost>(game => ({
  on: {},
  render(_event, api) {
    api.text(`health=${game.state.local.health.get()} soul=${game.state.local.soul.get()}`);
  },
}));
