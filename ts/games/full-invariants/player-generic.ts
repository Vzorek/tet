import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic": a button per event; the render shows the player's state.
defineAdapter<typeof player>(game => ({
  on: {
    bust: () => game.events.bust(),
    take: () => game.events.take(),
    drop: () => game.events.drop(),
  },
  render(paused) {
    return `${paused ? "paused " : ""}ecto=${game.state.ecto.get()} token=${game.state.token.get()} ` +
      `score=${game.state.score.get()}`;
  },
}));
