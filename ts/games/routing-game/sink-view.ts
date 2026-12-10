import type { AdapterGame } from "../authoring.js";
import type { sink } from "./game.js";
import { ready, type Router } from "./router-view.js";

/** The sink as its adapters show it: up to three inputs, each against what a run needs. */
export function sinkView(game: AdapterGame<typeof sink>): Router {
  const { info, state } = game;
  const busy = state.busy.get();
  const inputs = [
    { colour: state.in1.get(), stock: state.stock1.get(), amount: info.in1Amount.get() },
    { colour: state.in2.get(), stock: state.stock2.get(), amount: info.in2Amount.get() },
    { colour: state.in3.get(), stock: state.stock3.get(), amount: info.in3Amount.get() },
  ];
  return {
    role: "sink",
    letter: state.id.get(),
    inputs,
    duration: info.duration.get(),
    busy: busy > 0,
    // Read only by a render: the adapter's input reads no LVar and no due time.
    get completed() { return state.completed.get(); },
    crashes: state.crashes.get(),
    get won() { return (game.environment.won?.get() ?? 0) > 0; },
    ready: ready(busy, inputs),
    get due() { return game.scheduled("finish").get(); },
  };
}
