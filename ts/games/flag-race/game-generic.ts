import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";

// Device type "generic", for the root: the organizer awards red or blue; it shows whether the race is open and the awards given.
defineAdapter<typeof game>(game => ({
  on: {
    "award-red": () => game.events.award(0),
    "award-blue": () => game.events.award(1),
  },
  render(_event, api) {
    api.text(`open=${game.state.local.open.get()} awards=${game.state.local.awards.get()}`);
  },
}));
