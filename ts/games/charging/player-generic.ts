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
    api.text(`charge=${game.state.local.charge.get()} docked=${game.state.local.docked.get()} undocked=${game.state.local.undocked.get()} ` +
      `station=${game.state.local.station.get()} best=${game.state.local.best.get()} drawn=${game.state.local.drawn.get()} ` +
      `ward=${game.state.local.ward.get()}`);
  },
}));
