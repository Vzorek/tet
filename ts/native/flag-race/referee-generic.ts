import { defineAdapter } from "../authoring.js";
import type { referee } from "./game.js";

// Device type "generic", for the root: the organizer awards red or blue; it shows whether the race is open and the awards given.
defineAdapter<typeof referee>(game => ({
  input(event) {
    if (event === "award-red") return game.events.award(0);
    if (event === "award-blue") return game.events.award(1);
    return undefined;
  },
  render() {
    return `open=${game.state.open.get()} awards=${game.state.awards.get()}`;
  },
}));
