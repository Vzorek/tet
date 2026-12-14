import { defineAdapter } from "../../../ts/games/authoring.js";
import type { truck } from "./game.js";

// Runs on a box during a visit; `host` is that box's id. Inputs are in capture-name order.
defineAdapter<typeof truck>(game => ({
  on: {
    load: (_now, host) => host === undefined ? undefined : game.events.load(2, host),
    unload: (_now, host) => host === undefined ? undefined : game.events.unload(2, host),
    visit: () => game.events.visit(),
    buy: () => game.events.buy(),
    haggle: () => game.events.haggle(),
    inspect: () => game.events.inspect(),
  },
  render(_event, api) {
    api.text(`cargo ${game.state.neighborhood.cargo.get()} delivered ${game.state.local.delivered.get()}`);
  },
}));
