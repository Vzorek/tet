import { defineAdapter } from "../authoring.js";
import type { charger } from "./game.js";

// Device type "generic": a button per event.
defineAdapter<typeof charger>(game => ({
  input(event) {
    switch (event) {
      case "close": return game.events.close();
      case "open": return game.events.open();
      case "boost": return game.events.boost();
      case "guard": return game.events.guard();
      default: return undefined;
    }
  },
  render() {
    return `open=${game.state.open.get()} level=${game.state.level.get()} warden=${game.state.warden.get()}`;
  },
}));
