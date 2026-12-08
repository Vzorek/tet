import { defineAdapter } from "../authoring.js";
import type { truck } from "./game.js";

/*
 * A truck card on a router's reader (device type "generic"). The reader's inputs name the truck's events: a tap tries
 * `first`, `hop1`, `hop2` and then `crash` until one applies, then `unload1` and `unload2`, then `load`
 * while it applies. Its render is the card's colour and load, or "crashed".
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
