import { defineAdapter } from "../authoring.js";
import type { boss } from "./game.js";

// Device type "generic": the organizer's, which shows the boss and revives it.
defineAdapter<typeof boss>(game => ({
  input: event => event === "revive" ? game.events.revive() : undefined,
  render: () => `boss=${game.global.hp.get()}`,
}));
