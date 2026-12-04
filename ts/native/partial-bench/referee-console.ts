import { defineAdapter } from "../authoring.js";
import type { referee } from "./game.js";

// The root's console: no organizer buttons; it shows how many requests the root applied.
defineAdapter<typeof referee>(game => ({
  input() {
    return undefined;
  },
  render(paused) {
    return JSON.stringify({ paused, rings: game.state.rings.get() });
  },
}));
