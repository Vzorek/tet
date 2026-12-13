import { defineAdapter, definePoll } from "../authoring.js";
import type { ghost } from "./game.js";
import { fill, show } from "./semaphore-screen.js";

// A semaphore (devices/semaphore) carried by a ghost player: it is angry while SW1 is held; SW2 does nothing. Its LEDs
// are blue, the original's ghost, and every other one dark while it is calm (README.md, "On semaphores").
defineAdapter<typeof ghost, "semaphore">(game => ({
  on: {},
  render() {
    const leds = fill("#0000ff");
    if (!game.state.angry.get()) for (let i = 1; i < leds.length; i += 2) leds[i] = "#000000";
    return show(leds);
  },
}));

definePoll<typeof ghost>((_now, hardware) => ({ button: hardware.read("sw1") > 0 }));
