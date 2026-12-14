import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic": buttons press, start and stop. Scheduled events need no device adapter.
defineAdapter<typeof player>(game => ({
  on: {
    press: () => game.events.press(),
    start: () => game.events.start(),
    stop: () => game.events.stop(),
  },
  render(_event, api) {
    const paused = game.paused.get();
    api.text(`${paused ? "paused " : ""}t=${game.time.get()} presses=${game.state.global.presses.get()} ` +
      `rings=${game.state.global.rings.get()} ticks=${game.state.global.ticks.get()} left=${game.state.global.left.get()}`);
  },
}));
