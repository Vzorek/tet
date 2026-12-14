import { defineAdapter } from "../authoring.js";
import type { charger } from "./game.js";

// Device type "generic": a button per event.
defineAdapter<typeof charger>(game => ({
  on: {
    close: () => game.events.close(),
    open: () => game.events.open(),
    boost: () => game.events.boost(),
    guard: () => game.events.guard(),
  },
  render(_event, api) {
    api.text(`open=${game.state.open.get()} level=${game.state.level.get()} warden=${game.state.warden.get()}`);
  },
}));
