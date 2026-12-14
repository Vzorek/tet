import { defineAdapter } from "../authoring.js";
import type { surveillance, game } from "./game.js";

// Device type "generic": the disable button; shows the alarm.
defineAdapter<[typeof surveillance, typeof game]>(game => ({
  on: { disable: () => game.events.disable() },
  render: (_event, api) => api.text(`alarm=${game.state.global.alarm.get()}`),
}));
