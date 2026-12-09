import { defineAdapter } from "../authoring.js";
import { screen } from "../../../devices/rg_box/screen.js";
import type { router } from "./game.js";

/*
 * Device type "rg_box", for a router on the routing-system box (tet/docs/rg-box.md): its touch screen shows the router's
 * letter, role, stock and process, and the native status bar its letter and the process's remaining seconds. `tick` is
 * the generic adapter's one-second `handle_tick`; the Start button (`primary`) is a manual attempt of the same `start`,
 * whose guard still decides. The router finishes the process itself, when its scheduled `finish` is due, so there is no
 * Finish button. Details (`secondary`) opens a recipe popup that Close (`back`) closes; neither makes an event. The
 * screen has no `card` plan: a truck card's tap is one visit, which its onEnter decides.
 */
defineAdapter<typeof router>(game => {
  const colours = ["-", "gray", "blue", "purple", "pink", "red", "orange", "yellow", "green", "brown"];
  const letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
  const info = game.info;
  const state = game.state;
  let details = false;
  // The game time this device saw the process running from: presentation only, for the countdown. It is no rule's
  // input; the rules keep their own due time for `finish`.
  let startedAt: number | undefined;

  // As in `rg::get_active`: no inputs make a Source, no outputs a Destination.
  function role(): string {
    if (state.in1.get() === 0 && state.in2.get() === 0 && state.in3.get() === 0) return "source";
    return state.out.get() > 0 ? "factory" : "destination";
  }

  function ready(): boolean {
    return state.busy.get() === 0 &&
      info.in1Amount.get() + info.in2Amount.get() + info.in3Amount.get() + info.outAmount.get() > 0 &&
      state.stock1.get() >= info.in1Amount.get() && state.stock2.get() >= info.in2Amount.get() &&
      state.stock3.get() >= info.in3Amount.get();
  }

  function remaining(): number | undefined {
    if (state.busy.get() === 0) {
      startedAt = undefined;
      return undefined;
    }

    if (startedAt === undefined) startedAt = game.time.get();
    return Math.max(0, Math.ceil((startedAt + info.duration.get() - game.time.get()) / 1000));
  }

  function stock(colour: number, amount: number): string {
    return colour > 0 ? colours[colour] + ": " + amount + "/" + info.capacity.get() + "\n" : "";
  }

  return {
    input(event) {
      if (event === "secondary") { details = true; return undefined; }
      if (event === "back") { details = false; return undefined; }
      // The popup is modal: its buttons replace the main panel's.
      if (details && event === "primary") return undefined;
      if (event !== "tick" && event !== "primary") return undefined;
      return ready() ? game.events.start() : undefined;
    },
    render(paused) {
      const letter = letters.charAt(state.id.get());
      const busy = state.busy.get() > 0;
      const won = state.won.get() > 0;
      let body = paused ? "Paused\n" : "";
      body += stock(state.in1.get(), state.stock1.get()) + stock(state.in2.get(), state.stock2.get()) +
        stock(state.in3.get(), state.stock3.get()) + stock(state.out.get(), state.stockOut.get());
      body += busy ? "Processing" : "Idle";
      body += "\nCompleted: " + state.completed.get();
      if (won) body += "\nWON";
      return screen({
        title: letter + " / " + role(),
        body,
        status: { label: letter, countdownSeconds: remaining() },
        popup: details ? {
          title: "Process / " + role(),
          body: "Duration: " + Math.floor(info.duration.get() / 1000) + "s\nInput: " + info.in1Amount.get() + " + " +
            info.in2Amount.get() + " + " + info.in3Amount.get() + "\nOutput: " + info.outAmount.get(),
          buttons: { back: { label: "Close", enabled: !paused } },
        } : undefined,
        // Every router shows the win, as the original's `GameWasWon` broadcast.
        sound: won ? { cue: "points", id: "won" } : undefined,
        buttons: {
          primary: { label: busy ? "Running" : "Start", enabled: !paused && ready() },
          secondary: { label: "Details", enabled: !paused },
        },
      });
    },
  };
});
