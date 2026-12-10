import { defineAdapter } from "../authoring.js";
import type { base } from "./game.js";

// Device type "s3-root", the root's console (tet/devices/README.md): a tap is the organizer's "warn", which pushes
// a storm; it shows whether the game is paused and the storms pushed.
defineAdapter<typeof base>(game => ({
  on: { tap: () => game.events.warn() },
  render(paused) {
    return JSON.stringify({ paused, storms: game.state.storms.get() });
  },
}));
