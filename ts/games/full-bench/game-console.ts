import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";

// The root's bench console (devices/s3-root).
defineAdapter<typeof game>(game => ({
  on: { tap: () => game.events.revive() },
  render: paused => JSON.stringify({ paused, hp: game.global.hp.get(), pot: game.global.pot.get() }),
}));
