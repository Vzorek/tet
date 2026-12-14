import { defineAdapter } from "../authoring.js";
import type { tent } from "./game.js";

defineAdapter<typeof tent>(game => ({
  on: { pay: () => game.events.pay() },
  render(_event, api) { api.text(`paid=${game.state.local.paid.get()}`); },
}));
