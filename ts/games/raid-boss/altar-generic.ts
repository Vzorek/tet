import { defineAdapter } from "../authoring.js";
import type { altar } from "./game.js";

// Device type "generic": a hit button; the render shows the boss's hit points.
defineAdapter<typeof altar>(game => ({
  input: event => event === "hit" ? game.events.hit() : undefined,
  render: () => `boss=${game.global.hp.get()} hits=${game.state.hits.get()}`,
}));
