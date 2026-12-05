import { defineAdapter } from "../authoring.js";
import type { base } from "./game.js";

// Device type "generic", for the root: the organizer's "warn" button pushes a storm; it shows the storms pushed.
defineAdapter<typeof base>(game => ({
  input(event) {
    return event === "warn" ? game.events.warn() : undefined;
  },
  render() {
    return `storms=${game.state.storms.get()}`;
  },
}));
