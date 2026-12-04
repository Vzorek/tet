import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Host "generic" hardware: the claim button claims; the render shows the notices heard and the last round.
defineAdapter<typeof player>(game => ({
  input(event) {
    return event === "claim" ? game.events.claim() : undefined;
  },
  render(paused) {
    return `${paused ? "paused " : ""}heard=${game.state.heard.get()} last=${game.state.last.get()}`;
  },
}));
