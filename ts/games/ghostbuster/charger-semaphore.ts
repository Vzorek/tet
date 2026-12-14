import { defineAdapter } from "../authoring.js";
import type { charger } from "./game.js";

// A semaphore (devices/semaphore) placed as a charger: nothing to press; its LEDs are green, the original's charger.
defineAdapter<typeof charger, "semaphore">(() => ({
  on: {},
  render(_event, api) {
    api.leds.fill(0x00ff00);
  },
}));
