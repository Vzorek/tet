import { defineAdapter } from "../authoring.js";
import type { stall, game } from "./game.js";

// The bench console (devices/semaphore): `tap` hits.
defineAdapter<[typeof stall, typeof game]>(game => ({
  on: { tap: () => game.events.hit() },
  render: (_event, api) => api.text(JSON.stringify({ paused: game.paused.get(), hp: game.state.global.hp.get(), pot: game.state.global.pot.get(),
    hits: game.state.local.hits.get(), coins: game.state.local.coins.get() })),
}));
