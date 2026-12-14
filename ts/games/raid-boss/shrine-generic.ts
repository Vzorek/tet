import { defineAdapter } from "../authoring.js";
import type { shrine, game } from "./game.js";

// Device type "generic": a heal button; the render shows the boss's hit points.
defineAdapter<[typeof shrine, typeof game]>(game => ({
  on: { heal: () => game.events.heal(), mend: () => game.events.mend(), nurse: () => game.events.nurse() },
  render: (_event, api) => api.text(`boss=${game.state.global.hp.get()} heals=${game.state.local.heals.get()}`),
}));
