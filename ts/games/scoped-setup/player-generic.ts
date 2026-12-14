import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";
import { gauge } from "./display.js";

// Device type "generic": named button events in, one text line out.
defineAdapter<typeof player>(game => ({
  on: {
    award: () => game.events.award(),
    discover: () => game.events.discover(),
  },
  render(_event, api) {
    const paused = game.paused.get();
    const team = game.params.team.get() === 0 ? "red" : "blue";
    api.text(`${paused ? "paused " : ""}${team} ${gauge(game.state.local.health.get(), 100)} ${game.state.global.score.get()}`);
  },
}));
