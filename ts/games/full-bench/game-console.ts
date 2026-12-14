import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";

// The root's bench console (devices/s3-root).
defineAdapter<typeof game>(game => ({
  on: { tap: () => game.events.revive() },
  render: (_event, api) => api.text(JSON.stringify({ paused: game.paused.get(), hp: game.state.global.hp.get(), pot: game.state.global.pot.get() })),
}));
