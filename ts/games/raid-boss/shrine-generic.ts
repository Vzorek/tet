import { defineAdapter } from "../authoring.js";
import type { shrine } from "./game.js";

// Device type "generic": a heal button; the render shows the boss's hit points.
defineAdapter<typeof shrine>(game => ({
  input: event => event === "heal" ? game.events.heal() : undefined,
  render: () => `boss=${game.global.hp.get()} heals=${game.state.heals.get()}`,
}));
