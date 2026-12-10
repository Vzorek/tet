import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";
import { gauge } from "./display.js";

// Device type "generic": named button events in, one text line out.
defineAdapter<typeof player>(game => ({
  on: {
    award: () => game.events.award(),
    discover: () => game.events.discover(),
  },
  render(paused) {
    const team = game.params.team.get() === 0 ? "red" : "blue";
    return `${paused ? "paused " : ""}${team} ${gauge(game.state.health.get(), 100)} ${game.state.score.get()}`;
  },
}));
