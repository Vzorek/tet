import { defineAdapter } from "../authoring.js";
import type { box } from "./game.js";

defineAdapter<typeof box>(game => ({
  input(event) {
    return event === "serve" ? game.events.serve() : undefined;
  },
  render() {
    return String(game.state.served.get());
  },
}));
