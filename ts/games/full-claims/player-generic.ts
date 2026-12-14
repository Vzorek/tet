import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic": the claim button claims; the render shows the timeline events heard and the last round.
defineAdapter<typeof player>(game => ({
  on: { claim: () => game.events.claim() },
  render(_event, api) {
    const paused = game.paused.get();
    api.text(`${paused ? "paused " : ""}heard=${game.state.local.heard.get()} last=${game.state.local.last.get()}`);
  },
}));
