import { defineAdapter } from "../authoring.js";
import type { pulse } from "./game.js";

defineAdapter<typeof pulse>(game => ({
  on: {},
  render(_event, api) { api.text(`pulses=${game.state.local.pulses.get()}`); },
}));
