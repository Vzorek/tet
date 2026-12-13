import { defineAdapter } from "../authoring.js";
import type { farm } from "./game.js";

// Device type "generic": a harvest button and a call button.
defineAdapter<typeof farm>(game => ({
  on: {
    harvest: () => game.events.harvest(),
    call: () => game.events.call(),
  },
  render(paused) { return `${paused ? "paused " : ""}grain=${game.state.grain.get()} stormy=${game.state.stormy.get()}`; },
}));
