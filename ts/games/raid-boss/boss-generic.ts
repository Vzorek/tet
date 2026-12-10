import { defineAdapter } from "../authoring.js";
import type { boss } from "./game.js";

// Device type "generic": the organizer's, which shows the boss and revives it.
defineAdapter<typeof boss>(game => ({
  on: { revive: () => game.events.revive() },
  render: () => `boss=${game.global.hp.get()}`,
}));
