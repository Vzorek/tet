import { defineAdapter } from "../authoring.js";
import type { desk } from "./game.js";

// The root's bench console (tet/devices/s3-root).
defineAdapter<typeof desk>(game => ({
  on: { tap: () => game.events.revive() },
  render: paused => JSON.stringify({ paused, hp: game.global.hp.get(), pot: game.global.pot.get() }),
}));
