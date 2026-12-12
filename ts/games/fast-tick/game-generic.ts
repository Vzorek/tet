import { defineAdapter } from "../authoring.js";
import type { game as root } from "./game.js";

defineAdapter<typeof root>(game => ({
  on: {},
  render() { return `beats=${game.state.beats.get()}`; },
}));
