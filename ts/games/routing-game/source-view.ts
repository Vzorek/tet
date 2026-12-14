import type { AdapterGame } from "../authoring.js";
import type { source, game as routing } from "./game.js";
import { ready, timeUp, type Router } from "./router-view.js";

/** A source as its adapters show it: an output only. */
export function sourceView(game: AdapterGame<[typeof source, typeof routing]>): Router {
  const { params, state: { local, neighborhood, global } } = game;
  const busy = local.busy.get();
  return {
    role: "source",
    letter: params.letter.get(),
    inputs: [],
    output: { colour: neighborhood.out.get(), stock: local.stockOut.get(), amount: params.outAmount.get() },
    capacity: params.capacity.get(),
    duration: params.duration.get(),
    busy: busy > 0,
    // Read only by a render: the adapter's events read no LVar, no due time and no clock.
    get completed() { return global.completed.get(); },
    crashes: local.crashes.get(),
    get won() { return global.won.get() > 0; },
    ready: ready(busy, []),
    get due() { return game.scheduled("finish").get(); },
    get left() { return game.left.get(); },
    get over() { return timeUp(game); },
  };
}
