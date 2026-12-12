import { defineAdapter } from "../authoring.js";
import type { pulse } from "./game.js";

defineAdapter<typeof pulse>(game => ({
  on: {},
  render() { return `pulses=${game.state.pulses.get()}`; },
}));
