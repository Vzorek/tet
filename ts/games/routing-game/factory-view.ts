import type { AdapterGame } from "../authoring.js";
import type { factory } from "./game.js";
import { ready, timeUp, type Router } from "./router-view.js";

/** A factory as its adapters show it: up to two inputs and an output. */
export function factoryView(game: AdapterGame<typeof factory>): Router {
  const { params, state } = game;
  const busy = state.busy.get();
  const inputs = [
    { colour: state.in1.get(), stock: state.stock1.get(), amount: params.in1Amount.get() },
    { colour: state.in2.get(), stock: state.stock2.get(), amount: params.in2Amount.get() },
  ];
  return {
    role: "factory",
    letter: params.letter.get(),
    inputs,
    output: { colour: state.out.get(), stock: state.stockOut.get(), amount: params.outAmount.get() },
    capacity: params.capacity.get(),
    duration: params.duration.get(),
    busy: busy > 0,
    // Read only by a render: the adapter's events read no LVar, no due time and no clock.
    get completed() { return state.completed.get(); },
    crashes: state.crashes.get(),
    get won() { return game.global.won.get() > 0; },
    ready: ready(busy, inputs),
    get due() { return game.scheduled("finish").get(); },
    get left() { return game.left.get(); },
    get over() { return timeUp(game); },
  };
}
