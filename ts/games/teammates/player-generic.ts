import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic": a button per event.
defineAdapter<typeof player>(game => ({
  on: {
    give: () => game.events.give(),
  },
  render(_event, api) {
    api.text(`gold=${game.state.gold.get()} given=${game.state.given.get()} got=${game.state.got.get()}`);
  },
}));
