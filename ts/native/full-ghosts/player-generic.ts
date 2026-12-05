import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic": a bust button; the render shows the final ectoplasm and the global score.
defineAdapter<typeof player>(game => ({
  input(event) {
    switch (event) {
      case "bust": return game.events.bust();
      case "reset": return game.events.reset();
      default: return undefined;
    }
  },
  render(paused) {
    return `${paused ? "paused " : ""}ecto=${game.state.ecto.get()} score=${game.state.score.get()} late=${game.state.late.get()}`;
  },
}));
