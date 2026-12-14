import { defineAdapter } from "../../../ts/games/authoring.js";
import type { game } from "./game.js";

// Device type "laptop", for the root: the organizer's button pushes a shift.
defineAdapter<typeof game>(game => ({
  on: { shift: () => game.events.shift() },
  render(_event, api) {
    api.text(`shifts=${game.state.local.shifts.get()}`);
  },
}));
