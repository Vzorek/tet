import { defineAdapter } from "../authoring.js";
import type { charger } from "./game.js";

// Device type "generic": a button per event.
defineAdapter<typeof charger>(game => ({
  on: {
    close: () => game.events.close(),
    open: () => game.events.open(),
  },
  render(_event, api) {
    api.text(`open=${game.state.neighborhood.open.get()} stock=${game.state.local.stock.get()} till=${game.state.local.till.get()}`);
  },
}));
