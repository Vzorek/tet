import { defineAdapter, definePoll } from "../authoring.js";
import type { ghost } from "./game.js";
import { fill, show } from "./semaphore-screen.js";

// A semaphore (devices/semaphore) carried by a ghost player: it is angry while either button is held, as on the
// original. Its LEDs are all the original's ghost blue, at half its intensity, whatever the ghost does (README.md,
// "On semaphores").
defineAdapter<typeof ghost, "semaphore">(() => ({
  on: {},
  render: () => show(fill("#000080")),
}));

definePoll<typeof ghost>((_now, hardware) => ({ button: hardware.read("sw1") > 0 || hardware.read("sw2") > 0 }));
