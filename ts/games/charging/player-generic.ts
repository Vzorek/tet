import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic": a button per event; arriving and departing are the runtime's, not a button's.
defineAdapter<typeof player>(game => ({
  on: {
    draw: () => game.events.draw(),
    home: () => game.events.home(),
    survey: () => game.events.survey(),
    watch: () => game.events.watch(),
  },
  render(_event, api) {
    api.text(`charge=${game.state.charge.get()} docked=${game.state.docked.get()} undocked=${game.state.undocked.get()} ` +
      `station=${game.state.station.get()} best=${game.state.best.get()} drawn=${game.state.drawn.get()} ` +
      `ward=${game.state.ward.get()}`);
  },
}));
