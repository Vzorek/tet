import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic": each named button records its event.
defineAdapter<typeof player>(game => ({
  on: {
    ping: () => game.events.ping(),
    score: () => game.events.score(),
    echo: () => game.events.echo(),
    trophy: () => game.events.trophy(),
    alarm: () => game.events.alarm(),
    siren: () => game.events.siren(),
  },
  render(_event, api) {
    api.text(`${game.state.neighborhood.beacon.get()} ${game.state.neighborhood.score.get()}`);
  },
}));
