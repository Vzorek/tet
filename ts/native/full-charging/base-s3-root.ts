import { defineAdapter } from "../authoring.js";
import type { base } from "./game.js";

// Device type "s3-root", the root's console (tet/devices/README.md): a tap is the organizer's "warn", which pushes
// a storm; it shows whether the game is paused and the storms pushed.
defineAdapter<typeof base>(game => ({
  input(event) {
    return event === "tap" ? game.events.warn() : undefined;
  },
  render(paused) {
    return JSON.stringify({ paused, storms: game.state.storms.get() });
  },
}));
