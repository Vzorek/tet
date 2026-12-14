import { defineAdapter } from "../authoring.js";
import type { altar } from "./game.js";

// Device type "generic": a hit button and a careful one; the render shows the boss's hit points.
defineAdapter<typeof altar>(game => ({
  on: { hit: () => game.events.hit(), spare: () => game.events.spare() },
  render: (_event, api) => api.text(`boss=${game.global.hp.get()} hits=${game.state.hits.get()}`),
}));
