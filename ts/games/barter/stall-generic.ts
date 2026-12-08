import { defineAdapter } from "../authoring.js";
import type { stall } from "./game.js";

// Device type "generic": a button per event.
defineAdapter<typeof stall>(game => ({
  input(event) {
    switch (event) {
      case "make": return game.events.make();
      case "use": return game.events.use();
      default: return undefined;
    }
  },
  render() {
    return `coins=${game.state.coins.get()} gold=${game.state.gold.get()} goods=${game.state.goods.get()} ` +
      `gems=${game.state.gems.get()}`;
  },
}));
