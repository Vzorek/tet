import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic": one button records a discovery. Nothing renders.
defineAdapter<typeof player>(game => ({
  on: { discover: () => game.events.discover() },
  render(_event, api) {
    api.text("");
  },
}));
