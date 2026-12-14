import { defineAdapter } from "../authoring.js";
import type { stall } from "./game.js";

// Device type "generic": a button per event.
defineAdapter<typeof stall>(game => ({
  on: {
    make: () => game.events.make(),
    use: () => game.events.use(),
    zdear: () => game.events.zdear(),
    zzlook: () => game.events.zzlook(),
    zzfill: () => game.events.zzfill(),
  },
  render(_event, api) {
    api.text(`coins=${game.state.local.coins.get()} gold=${game.state.local.gold.get()} goods=${game.state.local.goods.get()} ` +
      `gems=${game.state.local.gems.get()}`);
  },
}));
