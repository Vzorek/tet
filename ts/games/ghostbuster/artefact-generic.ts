import { defineAdapter } from "../authoring.js";
import type { artefact } from "./game.js";

// Device type "generic": the Logic board's buttons by name. The render is the panel: green from the goal on,
// else red.
defineAdapter<typeof artefact>(game => ({
  on: {
    left: () => game.events.slower(),
    right: () => game.events.faster(),
    up: () => game.events.harder(),
    down: () => game.events.softer(),
    enter: () => game.events.empty(),
  },
  render(_event, api) {
    const charge = game.state.local.charge.get();
    api.text(`${charge * 100 >= game.params.goal.get() * game.params.capacity.get() ? "green" : "red"} charge=${charge} chargeRate=${game.state.local.chargeRate.get()} ` +
      `beams=${game.state.local.beams.get()} drainRate=${game.state.local.drainRate.get()}`);
  },
}));
