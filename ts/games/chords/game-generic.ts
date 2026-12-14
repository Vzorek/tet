import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";

// Device type "generic", for the root: it has no buttons, and shows the plays of the game.
defineAdapter<typeof game>(game => ({
  on: {},
  render(_event, api) {
    api.text(`plays=${game.state.global.plays.get()}`);
  },
}));
