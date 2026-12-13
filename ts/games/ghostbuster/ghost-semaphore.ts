import { defineAdapter, definePoll } from "../authoring.js";
import type { ghost } from "./game.js";

// A semaphore (devices/semaphore) carried by a ghost player: it is angry while SW1 is held; SW2 does nothing. It prints
// the ghost's screen of the rules.
defineAdapter<typeof ghost, "semaphore">(game => ({
  on: {},
  render() {
    return `angry=${game.state.angry.get()}`;
  },
}));

definePoll<typeof ghost>((_now, hardware) => ({ button: hardware.read("sw1") > 0 }));
