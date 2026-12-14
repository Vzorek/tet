import { defineAdapter, definePoll } from "../authoring.js";
import type { pack } from "./game.js";

// Device type "generic": the hardware's "button" reading is the beam button; the ticks do the rest. The original
// shows the charge as a bar, in red at rest and in (75, 100, 50) while beaming.
defineAdapter<typeof pack>(game => ({
  on: {},
  render(_event, api) {
    api.text(`charge=${game.state.local.charge.get()} beam=${game.state.neighborhood.beam.get()}`);
  },
}));

definePoll<typeof pack>((_now, hardware) => ({ button: hardware.read("button") > 0 }));
