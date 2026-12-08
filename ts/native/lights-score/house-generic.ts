import { defineAdapter } from "../authoring.js";
import type { house } from "./game.js";

// Device type "generic": a switch for the lights.
defineAdapter<typeof house>(game => ({
  input(event) {
    switch (event) {
      case "off": return game.events.off();
      case "on": return game.events.on();
      default: return undefined;
    }
  },
  render() {
    return `lights=${game.state.lights.get()}`;
  },
}));
