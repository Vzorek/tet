import { defineAdapter } from "../authoring.js";
import type { house } from "./game.js";

// Device type "generic": a switch for the lights.
defineAdapter<typeof house>(game => ({
  on: {
    off: () => game.events.off(),
    on: () => game.events.on(),
  },
  render() {
    return `lights=${game.state.lights.get()}`;
  },
}));
