import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "s3-root" (docs/devices.md): a tap opens the door; it shows whether the game is paused, the
// door and the score, so the bench can see a full root's archived history survive a restart.
defineAdapter<typeof player>(game => ({
  on: { tap: () => game.events.open() },
  render(_event, api) {
    const paused = game.paused.get();
    api.text(JSON.stringify({ paused, opened: game.state.global.opened.get(), score: game.state.global.score.get() }));
  },
}));
