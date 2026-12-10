import { defineAdapter } from "../authoring.js";
import type { referee } from "./game.js";

// Device type "generic", for the root: the organizer awards red or blue; it shows whether the race is open and the awards given.
defineAdapter<typeof referee>(game => ({
  on: {
    "award-red": () => game.events.award(0),
    "award-blue": () => game.events.award(1),
  },
  render() {
    return `open=${game.state.open.get()} awards=${game.state.awards.get()}`;
  },
}));
