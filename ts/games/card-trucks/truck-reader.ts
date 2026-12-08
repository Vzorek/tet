import { defineAdapter } from "../authoring.js";
import type { truck } from "./game.js";

// Runs on a box during a visit; `host` is that box's id. Inputs are in capture-name order.
defineAdapter<typeof truck>(game => ({
  input(event, now, host) {
    if (host === undefined) return undefined;
    if (event === "load") return game.events.load(2, host);
    if (event === "unload") return game.events.unload(2, host);
    if (event === "visit") return game.events.visit();
    if (event === "buy") return game.events.buy();
    return event === "inspect" ? game.events.inspect() : undefined;
  },
  render() {
    return `cargo ${game.state.cargo.get()} delivered ${game.state.delivered.get()}`;
  },
}));
