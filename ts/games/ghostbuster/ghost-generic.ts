import { defineAdapter, definePoll } from "../authoring.js";
import type { ghost } from "./game.js";

// Device type "generic": the hardware's "button" reading is any of the navigator's four buttons held.
defineAdapter<typeof ghost>(game => ({
  input() {
    return undefined;
  },
  render() {
    return `angry=${game.state.angry.get()}`;
  },
}));

definePoll<typeof ghost>((_now, hardware) => ({ button: hardware.read("button") > 0 }));
