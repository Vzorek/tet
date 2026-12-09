import { defineAdapter } from "../authoring.js";
import type { truck } from "./game.js";

/*
 * A truck card on a router's reader (device type "generic"). The card's onEnter decides the whole visit, so a tap makes
 * no event of its own. Its render is the card's colour and load, or "crashed".
 */
defineAdapter<typeof truck>(game => ({
  input() {
    return undefined;
  },
  render() {
    return `card ${game.state.colour.get()} ${game.state.crashed.get() ? "crashed" : game.state.load.get()}`;
  },
}));
