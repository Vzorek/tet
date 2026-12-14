import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";

// Device type "generic", for the root: the organizer's "call" button calls a round; it shows the rounds called.
defineAdapter<typeof game>(game => ({
  on: { call: () => game.events.call() },
  render(_event, api) {
    api.text(`rounds=${game.state.local.rounds.get()}`);
  },
}));
