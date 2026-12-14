import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";

// Device type "s3-root", the root's console (devices/README.md): a tap is the organizer's "warn", which pushes
// a storm; it shows whether the game is paused and the storms pushed.
defineAdapter<typeof game>(game => ({
  on: { tap: () => game.events.warn() },
  render(_event, api) {
    const paused = game.paused.get();
    api.text(JSON.stringify({ paused, storms: game.state.local.storms.get() }));
  },
}));
