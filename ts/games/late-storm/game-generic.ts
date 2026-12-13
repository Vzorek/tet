import { defineAdapter } from "../authoring.js";
import type { game as root } from "./game.js";

// Device type "generic": the organizer's storm switch.
defineAdapter<typeof root>(game => ({
  on: {
    storm: () => game.events.storm(),
    calm: () => game.events.calm(),
  },
  render() { return `calls=${game.state.calls.get()}`; },
}));
