import { defineAdapter } from "../authoring.js";
import type { router } from "./game.js";

/*
 * Host "generic" hardware for a router: text inputs in, one text line out. No display, audio or admin screens.
 *
 * - `tick`: the original's one-second `handle_tick`. Starts the idle process when storage holds its inputs, or
 *   finishes the running one once its duration has passed by this board's game time.
 * - `card <seq> <colour> <load> <last>`: a truck card tapped on the reader, as read from the card: its sequence
 *   number, cargo colour (the card type), cargo carried and the letter of the last router it visited (`-` before the
 *   first visit). `card <seq> <colour> crashed` is a card that made an invalid hop this round.
 *
 * The visit follows `handle_card_visit`: an invalid hop crashes the card; a hop to another router with cargo costs
 * one unit of duty; cargo this router consumes is unloaded whole; otherwise this router's matching output is loaded
 * up to the card's capacity of six. The router's half becomes an event. GAP (proxied devices): the card's half, its
 * new contents, is what a reader would write back to the card. Here the adapter only shows it after `|` in the
 * rendered line, and shows it even when the event is refused or the write would fail: tet has no card write that is
 * atomic with the event.
 */
defineAdapter<typeof router>(game => {
  const colours = ["gray", "blue", "purple", "pink", "red", "orange", "yellow", "green"];
  const letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
  const capacity = 6;
  // The card as this reader would write it after the last tap.
  let written = "-";

  const info = game.info;
  const state = game.state;
  const consumes = [info.inGray, info.inBlue, info.inPurple, info.inPink, info.inRed, info.inOrange, info.inYellow,
    info.inGreen];
  const produces = [info.outGray, info.outBlue, info.outPurple, info.outPink, info.outRed, info.outOrange,
    info.outYellow, info.outGreen];
  const storage = [state.gray, state.blue, state.purple, state.pink, state.red, state.orange, state.yellow,
    state.green];
  const loads = [game.events.loadGray, game.events.loadBlue, game.events.loadPurple, game.events.loadPink,
    game.events.loadRed, game.events.loadOrange, game.events.loadYellow, game.events.loadGreen];
  const unloads = [game.events.unloadGray, game.events.unloadBlue, game.events.unloadPurple, game.events.unloadPink,
    game.events.unloadRed, game.events.unloadOrange, game.events.unloadYellow, game.events.unloadGreen];

  function any(values: typeof consumes): boolean {
    for (let i = 0; i < values.length; ++i) {
      if (values[i].get() > 0) return true;
    }
    return false;
  }

  // As in `rg::get_active`: no inputs make a Source, no outputs a Destination.
  function role(): string {
    if (!any(consumes)) return "source";
    return any(produces) ? "factory" : "destination";
  }

  function seconds(): number {
    return Math.floor(game.time.get() / 1000);
  }

  function tick() {
    if (state.busy.get() > 0) {
      return seconds() - state.startedAt.get() >= info.duration.get() ? game.events.finish() : undefined;
    }

    for (let i = 0; i < storage.length; ++i) {
      if (storage[i].get() < consumes[i].get()) return undefined;
    }

    return any(consumes) || any(produces) ? game.events.start(seconds()) : undefined;
  }

  function visit(words: string[]) {
    const seq = parseInt(words[1], 10);
    const colour = colours.indexOf(words[2]);
    if (!(seq >= 0 && seq <= 65535) || colour < 0) return undefined;

    if (words[3] === "crashed") {
      written = `card ${seq} ${words[2]} crashed`;
      return undefined;
    }

    const me = info.id.get();
    const last = words[4] === "-" ? -1 : letters.indexOf(words[4]);
    let carried = words[4] === "-" ? 0 : parseInt(words[3], 10);
    if (!(carried >= 0 && carried <= capacity) || (words[4] !== "-" && last < 0)) return undefined;

    const card = (load: number) => `card ${seq} ${words[2]} ${load} ${letters.charAt(me)}`;
    if (last >= 0 && last !== me && (info.links.get() & (1 << last)) === 0) {
      written = `card ${seq} ${words[2]} crashed`;
      return game.events.crash(seq);
    }

    // Duty: one unit of cargo for every hop to another router.
    if (last >= 0 && last !== me && carried > 0) carried -= 1;

    if (carried > 0 && consumes[colour].get() > 0) {
      written = card(0);
      return unloads[colour](carried, seq, last);
    }

    const stored = storage[colour].get();
    if (produces[colour].get() > 0 && stored > 0 && carried < capacity) {
      const transfer = Math.min(capacity - carried, stored);
      written = card(carried + transfer);
      return loads[colour](transfer, seq);
    }

    written = card(carried);
    return undefined;
  }

  return {
    input(event) {
      if (event === "tick") return tick();

      const words = event.split(" ");
      const crashed = words.length === 4 && words[3] === "crashed";
      return words[0] === "card" && (words.length === 5 || crashed) ? visit(words) : undefined;
    },
    render(paused) {
      let line = `${paused ? "paused " : ""}${letters.charAt(info.id.get())} ${role()}`;
      for (let i = 0; i < storage.length; ++i) {
        if (storage[i].get() > 0 || consumes[i].get() > 0 || produces[i].get() > 0)
          line += ` ${colours[i]}=${storage[i].get()}`;
      }

      line += state.busy.get() > 0 ? ` busy@${state.startedAt.get()}` : " idle";
      line += ` done=${state.completed.get()}`;
      if (role() === "destination" && state.completed.get() > 0) line += " WON";
      return `${line} | ${written}`;
    },
  };
});
