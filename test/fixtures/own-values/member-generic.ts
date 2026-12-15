import { defineAdapter } from "../../../ts/games/authoring.js";
import type { member } from "./game.js";

// Device type "generic": a button for each event.
defineAdapter<typeof member>(game => ({
  on: {
    rise: () => game.events.rise(),
    train: () => game.events.train(),
    first: () => game.events.first(),
    strike: () => game.events.strike(),
  },
  render: (_event, api) => api.text(`up=${game.state.global.up.get()} power=${game.state.local.power.get()}`),
}));
