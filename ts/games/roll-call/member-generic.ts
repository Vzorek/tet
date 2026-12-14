import { defineAdapter } from "../authoring.js";
import type { member } from "./game.js";

// Device type "generic": a button to stand up and one to sit down; the render says which it is.
defineAdapter<typeof member>(game => ({
  on: { rise: () => game.events.rise(), sit: () => game.events.sit() },
  render: (_event, api) => api.text((game.state.global.up.get() ? "up" : "down")),
}));
