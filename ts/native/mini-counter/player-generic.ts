import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Host "generic" hardware: one button records a discovery. The GCounter lives in the ledger, so nothing renders.
defineAdapter<typeof player>(game => ({
  input(event) {
    return event === "discover" ? game.events.discover() : undefined;
  },
  render() {
    return "";
  },
}));
