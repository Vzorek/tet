import { defineAdapter } from "../authoring.js";
import type { office } from "./game.js";

// Device type "laptop", for the root: the organizer's button pushes a shift.
defineAdapter<typeof office>(game => ({
  input(event) {
    return event === "shift" ? game.events.shift() : undefined;
  },
  render() {
    return `shifts=${game.state.shifts.get()}`;
  },
}));
