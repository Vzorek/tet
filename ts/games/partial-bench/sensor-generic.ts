import { defineAdapter } from "../authoring.js";
import type { sensor } from "./game.js";

// Device type "generic" only, so a console board cannot play this class.
defineAdapter<typeof sensor>(game => ({
  on: { ping: () => game.events.ping() },
  render(_event, api) {
    api.text(`${game.state.local.pings.get()}`);
  },
}));
