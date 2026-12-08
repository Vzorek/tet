import { defineAdapter } from "../authoring.js";
import type { truck } from "./game.js";

// As card-trucks' truck reader, without the trade: runs on a box during a visit; `host` is that box's id.
defineAdapter<typeof truck>(game => ({
  input(event, now, host) {
    if (host === undefined) return undefined;
    if (event === "load") return game.events.load(2, host);
    if (event === "unload") return game.events.unload(2, host);
    if (event === "visit") return game.events.visit();
    return event === "inspect" ? game.events.inspect() : undefined;
  },
  render() {
    return `cargo ${game.state.cargo.get()} delivered ${game.state.delivered.get()}`;
  },
}));
