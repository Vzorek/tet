import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic": a bust button; the render shows the final ectoplasm and the global score.
defineAdapter<typeof player>(game => ({
  on: {
    bust: () => game.events.bust(),
    reset: () => game.events.reset(),
    call: () => game.events.call(),
  },
  render(paused) {
    return `${paused ? "paused " : ""}ecto=${game.state.ecto.get()} score=${game.state.score.get()}`;
  },
}));
