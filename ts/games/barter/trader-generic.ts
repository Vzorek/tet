import { defineAdapter } from "../authoring.js";
import type { trader } from "./game.js";

// Device type "generic": a button per event.
defineAdapter<typeof trader>(game => ({
  input(event) {
    switch (event) {
      case "earn": return game.events.earn();
      case "spend": return game.events.spend();
      case "leak": return game.events.leak();
      case "seal": return game.events.seal();
      case "tap": return game.events.tap();
      case "untap": return game.events.untap();
      case "swap": return game.events.swap();
      case "sell": return game.events.sell();
      case "tip": return game.events.tip();
      default: return undefined;
    }
  },
  render() {
    return `coins=${game.state.coins.get()} gold=${game.state.gold.get()} goods=${game.state.goods.get()} ` +
      `gems=${game.state.gems.get()}`;
  },
}));
