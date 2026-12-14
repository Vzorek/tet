import { defineAdapter } from "../authoring.js";
import type { panel } from "./game.js";

// The bench console (devices/semaphore): `light` goes to the next event, `tap` makes it.
const events = ["hit", "nurse", "mend", "spin", "pay"] as const;

defineAdapter<typeof panel>(game => ({
  // The event `tap` makes, and the payments the stall did not take, or did not answer: a failed trade changes no state,
  // so the screen counts them.
  context: { at: 0, refused: 0 },
  on: {
    light: (_now, _parameters, ctx) => { ctx.at = (ctx.at + 1) % events.length; },
    tap: (_now, _parameters, ctx) => game.events[events[ctx.at]](),
  },
  render: (event, api, ctx) => {
    if (event.kind === "tradeFailed") ctx.refused += 1;
    api.text(JSON.stringify({ paused: game.paused.get(), at: events[ctx.at], hp: game.global.hp.get(),
      pot: game.global.pot.get(), hits: game.state.hits.get(), spins: game.state.spins.get(),
      coins: game.state.coins.get(), refused: ctx.refused, met: game.state.met.get(), left: game.state.left.get() }));
  },
}));
