import { defineAdapter } from "../authoring.js";
import type { charger } from "./game.js";

// A semaphore (devices/semaphore) placed as a charger: nothing to press; it says what it is.
defineAdapter<typeof charger, "semaphore">(() => ({
  on: {},
  render() {
    return "charger";
  },
}));
