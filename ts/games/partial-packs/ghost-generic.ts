import { defineAdapter } from "../authoring.js";
import type { ghost } from "./game.js";

// Device type "generic": a ghost has no buttons; its ticks do everything.
defineAdapter<typeof ghost>(game => ({
  input() {
    return undefined;
  },
  render() {
    return `health=${game.state.health.get()} soul=${game.state.soul.get()}`;
  },
}));
