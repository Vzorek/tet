import type { AdapterGame } from "../authoring.js";
import type { sink, game as routing } from "./game.js";
import { ready, timeUp, type Router } from "./router-view.js";

/** The sink as its adapters show it: up to three inputs, each against what a run needs. */
export function sinkView(game: AdapterGame<[typeof sink, typeof routing]>): Router {
  const { params, state: { local, neighborhood, global } } = game;
  const busy = local.busy.get();
  const inputs = [
    { colour: neighborhood.in1.get(), stock: local.stock1.get(), amount: params.in1Amount.get() },
    { colour: neighborhood.in2.get(), stock: local.stock2.get(), amount: params.in2Amount.get() },
    { colour: neighborhood.in3.get(), stock: local.stock3.get(), amount: params.in3Amount.get() },
  ];
  return {
    role: "sink",
    letter: params.letter.get(),
    inputs,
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
