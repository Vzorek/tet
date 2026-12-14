import { defineAdapter } from "../authoring.js";
import type { charger } from "./game.js";

// Device type "generic": nothing to press; it says what it is.
defineAdapter<typeof charger>(() => ({
  on: {},
  render(_event, api) {
    api.text("charger");
  },
}));
