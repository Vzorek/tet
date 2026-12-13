import { defineAdapter } from "../authoring.js";
import type { panel } from "./game.js";

// The bench console (devices/semaphore): `light` goes to the next event, `tap` makes it.
const events = ["hit", "nurse", "mend", "spin", "pay"] as const;
let at = 0;
// Payments the stall did not take, or did not answer: a failed trade changes no state, so the screen counts them.
let refused = 0;

defineAdapter<typeof panel>(game => ({
  on: {
    light: () => { at = (at + 1) % events.length; },
    tap: () => game.events[events[at]](),
  },
  render: (paused, _now, reason) => {
    if (reason === "tradeFailed") refused += 1;
    return JSON.stringify({ paused, at: events[at], hp: game.global.hp.get(), pot: game.global.pot.get(),
      hits: game.state.hits.get(), spins: game.state.spins.get(), coins: game.state.coins.get(),
      refused, met: game.state.met.get(), left: game.state.left.get() });
  },
}));
