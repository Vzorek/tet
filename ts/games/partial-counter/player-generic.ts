import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic": one button records a discovery. The Sum lives in the ledger, so nothing renders.
defineAdapter<typeof player>(game => ({
  on: { discover: () => game.events.discover() },
  render() {
    return "";
  },
}));
