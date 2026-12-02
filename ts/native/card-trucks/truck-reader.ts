import { defineAdapter } from "../authoring.js";
import type { truck } from "./game.js";

// Runs on a box's reader during a tap; `host` is that box's owner id. Inputs are in capture-name order.
defineAdapter<typeof truck>(game => ({
  input(event, now, host) {
    const box = host ?? 1;
    if (event === "load") return game.events.load(2, box);
    if (event === "unload") return game.events.unload(2, box);
    if (event === "visit") return game.events.visit();
    return event === "inspect" ? game.events.inspect() : undefined;
  },
  render() {
    return `cargo ${game.state.cargo.get()} delivered ${game.state.delivered.get()}`;
  },
}));
