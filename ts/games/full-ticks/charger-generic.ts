import { defineAdapter } from "../authoring.js";
import type { charger } from "./game.js";

// Device type "generic": nothing to press; it only advertises that it is open.
defineAdapter<typeof charger>(game => ({
  on: {},
  render(_event, api) {
    api.text(`open=${game.state.neighborhood.open.get()}`);
  },
}));
