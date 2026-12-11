import { defineAdapter } from "../authoring.js";
import type { stall } from "./game.js";

// The bench console (tet/devices/semaphore): `tap` hits.
defineAdapter<typeof stall>(game => ({
  on: { tap: () => game.events.hit() },
  render: paused => JSON.stringify({ paused, hp: game.global.hp.get(), pot: game.global.pot.get(),
    hits: game.state.hits.get(), coins: game.state.coins.get() }),
}));
