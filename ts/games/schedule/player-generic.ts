import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic": buttons press, start and stop. Scheduled events need no device adapter.
defineAdapter<typeof player>(game => ({
  on: {
    press: () => game.events.press(),
    start: () => game.events.start(),
    stop: () => game.events.stop(),
  },
  render(paused) {
    return `${paused ? "paused " : ""}t=${game.time.get()} presses=${game.state.presses.get()} ` +
      `rings=${game.state.rings.get()} ticks=${game.state.ticks.get()} left=${game.state.left.get()}`;
  },
}));
