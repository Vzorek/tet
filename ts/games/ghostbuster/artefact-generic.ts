import { defineAdapter } from "../authoring.js";
import type { artefact } from "./game.js";

// Device type "generic": the Logic board's buttons by name. The render is the panel: green above its `green` setup
// value, else red.
defineAdapter<typeof artefact>(game => ({
  input(event) {
    switch (event) {
      case "left": return game.events.slower();
      case "right": return game.events.faster();
      case "up": return game.events.harder();
      case "down": return game.events.softer();
      case "enter": return game.events.empty();
      default: return undefined;
    }
  },
  render() {
    const charge = game.state.charge.get();
    return `${charge > game.info.green.get() ? "green" : "red"} charge=${charge} chargeRate=${game.state.chargeRate.get()} ` +
      `drainRate=${game.state.drainRate.get()}`;
  },
}));
