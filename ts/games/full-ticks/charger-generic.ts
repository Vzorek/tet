import { defineAdapter } from "../authoring.js";
import type { charger } from "./game.js";

// Device type "generic": nothing to press; it only advertises that it is open.
defineAdapter<typeof charger>(game => ({
  on: {},
  render() {
    return `open=${game.state.open.get()}`;
  },
}));
