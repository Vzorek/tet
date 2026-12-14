import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic": a button per event; the render shows the player's state.
defineAdapter<typeof player>(game => ({
  on: {
    bust: () => game.events.bust(),
    take: () => game.events.take(),
    drop: () => game.events.drop(),
  },
  render(_event, api) {
    const paused = game.paused.get();
    api.text(`${paused ? "paused " : ""}ecto=${game.state.local.ecto.get()} token=${game.state.local.token.get()} ` +
      `score=${game.state.global.score.get()}`);
  },
}));
