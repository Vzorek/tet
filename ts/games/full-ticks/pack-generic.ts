import { defineAdapter, definePoll } from "../authoring.js";
import type { pack } from "./game.js";

// Device type "generic": the ticks are the runtime's; the hardware's "button" reading is the trigger.
defineAdapter<typeof pack>(game => ({
  on: {},
  render(_event, api) {
    api.text(`charge=${game.state.local.charge.get()} shots=${game.state.local.shots.get()} station=${game.state.local.station.get()} ` +
      `left=${game.state.local.left.get()}`);
  },
}));

definePoll<typeof pack>((_now, hardware) => ({ trigger: hardware.read("button") > 0 }));
