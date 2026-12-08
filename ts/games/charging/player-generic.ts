import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic": a button per event; arriving and departing are the runtime's, not a button's.
defineAdapter<typeof player>(game => ({
  input(event) {
    switch (event) {
      case "draw": return game.events.draw();
      case "home": return game.events.home();
      case "survey": return game.events.survey();
      case "watch": return game.events.watch();
      default: return undefined;
    }
  },
  render() {
    return `charge=${game.state.charge.get()} docked=${game.state.docked.get()} undocked=${game.state.undocked.get()} ` +
      `station=${game.state.station.get()} best=${game.state.best.get()} drawn=${game.state.drawn.get()} ` +
      `ward=${game.state.ward.get()}`;
  },
}));
