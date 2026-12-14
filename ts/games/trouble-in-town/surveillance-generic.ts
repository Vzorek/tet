import { defineAdapter } from "../authoring.js";
import type { surveillance } from "./game.js";

// Device type "generic": the disable button; shows the alarm.
defineAdapter<typeof surveillance>(game => ({
  on: { disable: () => game.events.disable() },
  render(_event, api) {
    api.text(`alarm=${game.global.alarm.get()}`);
  },
}));
