import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic": a button per event; the render shows the player's state.
defineAdapter<typeof player>(game => ({
  input(event) {
    switch (event) {
      case "bust": return game.events.bust();
      case "take": return game.events.take();
      case "drop": return game.events.drop();
      default: return undefined;
    }
  },
  render(paused) {
    return `${paused ? "paused " : ""}ecto=${game.state.ecto.get()} token=${game.state.token.get()} ` +
      `score=${game.state.score.get()}`;
  },
}));
