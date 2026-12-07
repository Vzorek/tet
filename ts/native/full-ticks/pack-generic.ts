import { defineAdapter, definePoll } from "../authoring.js";
import type { pack } from "./game.js";

// Device type "generic": the ticks are the runtime's; the hardware's "button" reading is the trigger.
defineAdapter<typeof pack>(game => ({
  input() {
    return undefined;
  },
  render() {
    return `charge=${game.state.charge.get()} shots=${game.state.shots.get()}`;
  },
}));

definePoll<typeof pack>((_now, hardware) => ({ trigger: hardware.read("button") > 0 }));
