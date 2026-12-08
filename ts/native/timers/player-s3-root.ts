import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "s3-root" (tet/docs/devices.md#s3-root): a tap opens the door; it shows whether the game is paused, the
// door and the score, so the bench can see a full root's archived history survive a restart.
defineAdapter<typeof player>(game => ({
  input(event) {
    return event === "tap" ? game.events.open() : undefined;
  },
  render(paused) {
    return JSON.stringify({ paused, opened: game.state.opened.get(), score: game.state.score.get() });
  },
}));
