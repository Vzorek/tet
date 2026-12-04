import { defineAdapter } from "../authoring.js";
import type { referee } from "./game.js";

// The root's host hardware: the operator's "call" button calls a round; it shows the rounds called.
defineAdapter<typeof referee>(game => ({
  input(event) {
    return event === "call" ? game.events.call() : undefined;
  },
  render() {
    return `rounds=${game.state.rounds.get()}`;
  },
}));
