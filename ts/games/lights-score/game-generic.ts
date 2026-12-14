import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";

// Device type "generic": a switch for the lights.
defineAdapter<typeof game>(game => ({
  on: {
    off: () => game.events.off(),
    on: () => game.events.on(),
  },
  render(_event, api) {
    api.text(`lights=${game.state.global.lights.get()}`);
  },
}));
