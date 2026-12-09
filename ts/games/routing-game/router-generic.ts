import { defineAdapter } from "../authoring.js";
import type { router } from "./game.js";

/*
 * Device type "generic", for a router: input `tick` in, one text line out. No display, audio or admin screens.
 * `tick` is the original's one-second `handle_tick`: it starts the idle process when storage holds its inputs. The
 * router finishes the process itself, when its scheduled `finish` is due. Trucks are guests: their visits run
 * `truck-generic.ts`.
 */
defineAdapter<typeof router>(game => {
  const colours = ["-", "gray", "blue", "purple", "pink", "red", "orange", "yellow", "green", "brown"];
  const letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
  const info = game.info;
  const state = game.state;

  // As in `rg::get_active`: no inputs make a Source, no outputs a Destination.
  function role(): string {
    if (state.in1.get() === 0 && state.in2.get() === 0 && state.in3.get() === 0) return "source";
    return state.out.get() > 0 ? "factory" : "destination";
  }

  // `start`'s guard refuses a process whose storage lacks an input.
  function tick() {
    const runs = info.in1Amount.get() + info.in2Amount.get() + info.in3Amount.get() + info.outAmount.get() > 0;
    return state.busy.get() === 0 && runs ? game.events.start() : undefined;
  }

  function stock(colour: number, amount: number): string {
    return colour > 0 ? ` ${colours[colour]}=${amount}/${info.capacity.get()}` : "";
  }

  return {
    input(event) {
      return event === "tick" ? tick() : undefined;
    },
    render(paused) {
      let line = `${paused ? "paused " : ""}${letters.charAt(state.id.get())} ${role()}`;
      line += stock(state.in1.get(), state.stock1.get()) + stock(state.in2.get(), state.stock2.get()) +
        stock(state.in3.get(), state.stock3.get()) + stock(state.out.get(), state.stockOut.get());
      line += state.busy.get() > 0 ? " busy" : " idle";
      line += ` done=${state.completed.get()}`;
      if (state.won.get() > 0) line += " WON";
      return line;
    },
  };
});
