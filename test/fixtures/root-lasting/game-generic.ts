import { defineAdapter } from "../../../ts/games/authoring.js";
import type { game as root } from "./storm.js";

// Device type "generic": the organizer's buttons.
defineAdapter<typeof root>(game => ({
  on: { storm: () => game.events.storm(), call: () => game.events.call() },
  render(_event, api) { api.text(`storms=${game.state.local.storms.get()}`); },
}));
