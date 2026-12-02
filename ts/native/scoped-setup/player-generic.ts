import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";
import { gauge } from "./display.js";

// Host "generic" hardware: named button events in, one text line out.
defineAdapter<typeof player>(game => ({
  input(event) {
    if (event === "award") return game.events.award();
    if (event === "discover") return game.events.discover();
    return undefined;
  },
  render(paused) {
    const team = game.info.team.get() === 0 ? "red" : "blue";
    return `${paused ? "paused " : ""}${team} ${gauge(game.state.health.get(), 100)} ${game.state.score.get()}`;
  },
}));
