import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";

// The root's console: no organizer buttons; it shows how many requests the root applied.
defineAdapter<typeof game>(game => ({
  on: {},
  render(_event, api) {
    const paused = game.paused.get();
    api.text(JSON.stringify({ paused, rings: game.state.local.rings.get() }));
  },
}));
