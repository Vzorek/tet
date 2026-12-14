import type { AdapterGame } from "../authoring.js";
import type { factory, game as routing } from "./game.js";
import { ready, timeUp, type Router } from "./router-view.js";

/** A factory as its adapters show it: up to two inputs and an output. */
export function factoryView(game: AdapterGame<[typeof factory, typeof routing]>): Router {
  const { params, state: { local, neighborhood, global } } = game;
  const busy = local.busy.get();
  const inputs = [
    { colour: neighborhood.in1.get(), stock: local.stock1.get(), amount: params.in1Amount.get() },
    { colour: neighborhood.in2.get(), stock: local.stock2.get(), amount: params.in2Amount.get() },
  ];
  return {
    role: "factory",
    letter: params.letter.get(),
    inputs,
    output: { colour: neighborhood.out.get(), stock: local.stockOut.get(), amount: params.outAmount.get() },
    capacity: params.capacity.get(),
    duration: params.duration.get(),
    busy: busy > 0,
    // Read only by a render: the adapter's events read no LVar, no due time and no clock.
    get completed() { return global.completed.get(); },
    crashes: local.crashes.get(),
    get won() { return global.won.get() > 0; },
    ready: ready(busy, inputs),
    get due() { return game.scheduled("finish").get(); },
    get left() { return game.left.get(); },
    get over() { return timeUp(game); },
  };
}
