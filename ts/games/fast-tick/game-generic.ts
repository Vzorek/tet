import { defineAdapter } from "../authoring.js";
import type { game as root } from "./game.js";

defineAdapter<typeof root>(game => ({
  on: {},
  render(_event, api) { api.text(`beats=${game.state.local.beats.get()}`); },
}));
