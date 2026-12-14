import { defineAdapter } from "../authoring.js";
import type { game as root } from "./game.js";

// Device type "generic": the organizer's storm switch.
defineAdapter<typeof root>(game => ({
  on: {
    storm: () => game.events.storm(),
    calm: () => game.events.calm(),
  },
  render(_event, api) { api.text(`calls=${game.state.local.calls.get()}`); },
}));
