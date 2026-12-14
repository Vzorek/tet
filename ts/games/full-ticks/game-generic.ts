import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";

// Device type "generic", for the root: nothing to press.
defineAdapter<typeof game>(game => ({
  on: {},
  render(_event, api) {
    api.text(`round=${game.state.local.round.get()}`);
  },
}));
