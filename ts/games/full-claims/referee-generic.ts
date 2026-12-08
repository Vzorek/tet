import { defineAdapter } from "../authoring.js";
import type { referee } from "./game.js";

// Device type "generic", for the root: the organizer's "call" button calls a round; it shows the rounds called.
defineAdapter<typeof referee>(game => ({
  input(event) {
    return event === "call" ? game.events.call() : undefined;
  },
  render() {
    return `rounds=${game.state.rounds.get()}`;
  },
}));
