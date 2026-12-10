import { defineAdapter } from "../authoring.js";
import type { artefact } from "./game.js";

// Device type "generic": the Logic board's buttons by name. The render is the panel: green above its `green` setup
// value, else red.
defineAdapter<typeof artefact>(game => ({
  on: {
    left: () => game.events.slower(),
    right: () => game.events.faster(),
    up: () => game.events.harder(),
    down: () => game.events.softer(),
    enter: () => game.events.empty(),
  },
  render() {
    const charge = game.state.charge.get();
    return `${charge > game.params.green.get() ? "green" : "red"} charge=${charge} chargeRate=${game.state.chargeRate.get()} ` +
      `drainRate=${game.state.drainRate.get()}`;
  },
}));
