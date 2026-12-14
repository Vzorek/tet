import { defineAdapter } from "../authoring.js";
import type { altar, game } from "./game.js";

// Device type "generic": a hit button and a careful one; the render shows the boss's hit points.
defineAdapter<[typeof altar, typeof game]>(game => ({
  on: { hit: () => game.events.hit(), spare: () => game.events.spare() },
  render: (_event, api) => api.text(`boss=${game.state.global.hp.get()} hits=${game.state.local.hits.get()}`),
}));
