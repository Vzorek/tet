import { defineAdapter } from "../authoring.js";
import type { charger } from "./game.js";

// Device type "generic": a button per event.
defineAdapter<typeof charger>(game => ({
  input(event) {
    switch (event) {
      case "close": return game.events.close();
      case "open": return game.events.open();
      default: return undefined;
    }
  },
  render() {
    return `open=${game.state.open.get()} stock=${game.state.stock.get()} till=${game.state.till.get()}`;
  },
}));
