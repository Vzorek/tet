import { defineAdapter } from "../authoring.js";
import type { game as root } from "./game.js";

// Device type "generic": the organizer's storm and fog buttons; shows whether a storm is on in zone 0.
defineAdapter<typeof root>(game => ({
  on: { storm: () => game.events.storm(), longStorm: () => game.events.longStorm(), fog: () => game.events.fog() },
  render(_event, api) { api.text(`storm=${game.lasting.storm.active({ zone: 0 }) ? 1 : 0}`); },
}));
