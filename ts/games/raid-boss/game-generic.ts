import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";

// Device type "generic": the organizer's, which shows the boss and revives it.
defineAdapter<typeof game>(game => ({
  on: { revive: () => game.events.revive() },
  render: (_event, api) => api.text(`boss=${game.state.global.hp.get()}`),
}));
