import { defineAdapter } from "../authoring.js";
import { fill, show } from "./semaphore-screen.js";
import type { charger } from "./game.js";

// A semaphore (devices/semaphore) placed as a charger: nothing to press; its LEDs are green, the original's charger.
defineAdapter<typeof charger, "semaphore">(() => ({
  on: {},
  render() {
    return show(fill("#00ff00"));
  },
}));
