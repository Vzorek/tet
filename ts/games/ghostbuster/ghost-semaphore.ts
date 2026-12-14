import { defineAdapter, definePoll } from "../authoring.js";
import type { ghost } from "./game.js";

// A semaphore (devices/semaphore) carried by a ghost player: it is angry while either button is held, as on the
// original. Its LEDs are all the original's ghost blue, at half its intensity, whatever the ghost does (README.md,
// "On semaphores").
defineAdapter<typeof ghost, "semaphore">(() => ({
  on: {},
  render: (_event, api) => api.leds.fill(0x000080),
}));

definePoll<typeof ghost>((_now, hardware) => ({ button: hardware.read("sw1") > 0 || hardware.read("sw2") > 0 }));
