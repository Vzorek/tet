import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic": a button for each event; the render shows the player's state and the global score.
defineAdapter<typeof player>(game => ({
  on: {
    bust: () => game.events.bust(),
    reset: () => game.events.reset(),
    grab: () => game.events.grab(),
    step: () => game.events.step(),
    ready: () => game.events.ready(),
  },
  render(_event, api) {
    const paused = game.paused.get();
    api.text(`${paused ? "paused " : ""}ecto=${game.state.local.ecto.get()} carrying=${game.state.local.carrying.get()} ` +
      `steps=${game.state.local.steps.get()} score=${game.state.global.score.get()} ready=${game.state.global.ready.get()}`);
  },
}));
