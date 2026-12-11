import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";

// Device type "generic", for the root: the organizer's "warn" button pushes a storm; it shows the storms pushed.
defineAdapter<typeof game>(game => ({
  on: { warn: () => game.events.warn() },
  render() {
    return `storms=${game.state.storms.get()}`;
  },
}));
