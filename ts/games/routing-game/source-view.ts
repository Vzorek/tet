import type { AdapterGame } from "../authoring.js";
import type { source } from "./game.js";
import { ready, timeUp, type Router } from "./router-view.js";

/** A source as its adapters show it: an output only. */
export function sourceView(game: AdapterGame<typeof source>): Router {
  const { params, state } = game;
  const busy = state.busy.get();
  return {
    role: "source",
    letter: params.letter.get(),
    inputs: [],
    output: { colour: state.out.get(), stock: state.stockOut.get(), amount: params.outAmount.get() },
    capacity: params.capacity.get(),
    duration: params.duration.get(),
    busy: busy > 0,
    // Read only by a render: the adapter's events read no LVar, no due time and no clock.
    get completed() { return state.completed.get(); },
    crashes: state.crashes.get(),
    get won() { return game.global.won.get() > 0; },
    ready: ready(busy, []),
    get due() { return game.scheduled("finish").get(); },
    get left() { return game.left.get(); },
    get over() { return timeUp(game); },
  };
}
