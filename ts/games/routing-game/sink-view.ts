import type { AdapterGame } from "../authoring.js";
import type { sink } from "./game.js";
import { ready, timeUp, type Router } from "./router-view.js";

/** The sink as its adapters show it: up to three inputs, each against what a run needs. */
export function sinkView(game: AdapterGame<typeof sink>): Router {
  const { params, state } = game;
  const busy = state.busy.get();
  const inputs = [
    { colour: state.in1.get(), stock: state.stock1.get(), amount: params.in1Amount.get() },
    { colour: state.in2.get(), stock: state.stock2.get(), amount: params.in2Amount.get() },
    { colour: state.in3.get(), stock: state.stock3.get(), amount: params.in3Amount.get() },
  ];
  return {
    role: "sink",
    letter: params.letter.get(),
    inputs,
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
