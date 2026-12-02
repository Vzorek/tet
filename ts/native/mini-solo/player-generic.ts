import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Host "generic" hardware: one button per event; renders the coin count.
defineAdapter<typeof player>(game => ({
  input(event) {
    if (event === "earn") return game.events.earn();
    if (event === "spend") return game.events.spend();
    return event === "discover" ? game.events.discover() : undefined;
  },
  render() {
    return String(game.state.coins.get());
  },
}));
