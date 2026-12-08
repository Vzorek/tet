import { defineAdapter } from "../authoring.js";
import type { router } from "./game.js";

/*
 * Device type "generic", for a router: input `tick` in, one text line out. No display, audio or admin screens.
 * `tick` is the original's one-second `handle_tick`: it starts the idle process when storage holds its inputs, or
 * finishes the running one once its duration has passed by this device's game time. Trucks are guests: their visits
 * run `truck-generic.ts`.
 */
defineAdapter<typeof router>(game => {
  const colours = ["-", "gray", "blue", "purple", "pink", "red", "orange", "yellow", "green"];
  const letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
  const info = game.info;
  const state = game.state;

  // As in `rg::get_active`: no inputs make a Source, no outputs a Destination.
  function role(): string {
    if (state.in1.get() === 0 && state.in2.get() === 0) return "source";
    return state.out.get() > 0 ? "factory" : "destination";
  }

  function seconds(): number {
    return Math.floor(game.time.get() / 1000);
  }

  function tick() {
    if (state.busy.get() > 0) {
      return seconds() - state.startedAt.get() >= info.duration.get() ? game.events.finish() : undefined;
    }

    const ready = state.stock1.get() >= info.in1Amount.get() && state.stock2.get() >= info.in2Amount.get();
    const runs = info.in1Amount.get() + info.in2Amount.get() + info.outAmount.get() > 0;
    return ready && runs ? game.events.start(seconds()) : undefined;
  }

  return {
    input(event) {
      return event === "tick" ? tick() : undefined;
    },
    render(paused) {
      let line = `${paused ? "paused " : ""}${letters.charAt(state.id.get())} ${role()}`;
      if (state.in1.get() > 0) line += ` ${colours[state.in1.get()]}=${state.stock1.get()}`;
      if (state.in2.get() > 0) line += ` ${colours[state.in2.get()]}=${state.stock2.get()}`;
      if (state.out.get() > 0) line += ` ${colours[state.out.get()]}=${state.stockOut.get()}`;
      line += state.busy.get() > 0 ? ` busy@${state.startedAt.get()}` : " idle";
      line += ` done=${state.completed.get()}`;
      if (role() === "destination" && state.completed.get() > 0) line += " WON";
      return line;
    },
  };
});
