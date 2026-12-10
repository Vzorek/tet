import { defineAdapter } from "../authoring.js";
import type { stall } from "./game.js";

// Device type "generic": a button per event.
defineAdapter<typeof stall>(game => ({
  on: {
    make: () => game.events.make(),
    use: () => game.events.use(),
  },
  render() {
    return `coins=${game.state.coins.get()} gold=${game.state.gold.get()} goods=${game.state.goods.get()} ` +
      `gems=${game.state.gems.get()}`;
  },
}));
