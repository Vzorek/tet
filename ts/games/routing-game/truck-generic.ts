import { defineAdapter } from "../authoring.js";
import type { truck } from "./game.js";

/*
 * A truck card on a router's reader (device type "generic"). The reader's inputs name the truck's events: a tap runs
 * the arrival that applies (`first`, `hop`, `stay` or `crash`), then `unload1`–`unload3`, and only if no unload applied,
 * `load`, then `settle`, whose visit's router `onEnter` takes what the unload or load handed over. Its render is the card's colour and load, or "crashed".
 */
defineAdapter<typeof truck>(game => ({
  input(event, now, host) {
    const make = game.events[event as keyof typeof game.events];
    return host !== undefined && make ? make() : undefined;
  },
  render() {
    return `card ${game.state.colour.get()} ${game.state.crashed.get() ? "crashed" : game.state.load.get()}`;
  },
}));
