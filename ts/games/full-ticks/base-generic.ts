import { defineAdapter } from "../authoring.js";
import type { base } from "./game.js";

// Device type "generic", for the root: nothing to press.
defineAdapter<typeof base>(game => ({
  on: {},
  render() {
    return `round=${game.state.round.get()}`;
  },
}));
